#include "app/paris_intro_view.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace nf::app {
namespace {

constexpr std::uint32_t kParisHudAtlas = 0x03ffff80;
constexpr std::uint32_t kParisScopeMask = 0x03ffff81;

Texture load_scope_atlas(driving::DrivingLevel& level) {
    const auto bytes = level.read_file("data\\gfx\\data\\hudNTSC.gal");
    const Bytes all(bytes);
    // The first SHPS library in MIS01's GAL contains zcir and the other scope cells.
    for (std::size_t i = 0; i + 16 <= all.size(); i += 16) {
        if (std::string_view(reinterpret_cast<const char*>(all.data() + i), 4) != "SHPS") continue;
        const auto size = load<std::uint32_t>(all, i + 4);
        if (size < 16 || size > all.size() - i) continue;
        const auto ssh = parse_ssh(all.subspan(i, size));
        if (!ssh.find("zcir")) continue;
        for (const auto& image : ssh.images)
            if (image.name == "MAIN" && image.width == 256 && image.height == 256)
                return {0, 256, 256, 1, 1, image.rgba};
    }
    throw FormatError("MIS01 scope atlas is missing");
}

Texture scope_mask() {
    constexpr int size = 256;
    Texture texture{0, size, size, 1, 1, {}};
    texture.rgba.reserve(size * size);
    for (int y = 0; y < size; ++y)
        for (int x = 0; x < size; ++x) {
            const float r = std::hypot(float(x) + 0.5f - size * 0.5f, float(y) + 0.5f - size * 0.5f);
            const float alpha = std::clamp((r - size * 0.42f) / (size * 0.08f), 0.0f, 1.0f);
            texture.rgba.push_back(std::uint32_t(alpha * 155.0f) << 24);
        }
    return texture;
}

} // namespace

ParisIntroView::ParisIntroView(AppContext& ctx, driving::DrivingLevel& level,
                               driving::SceneRenderer& renderer) {
    ctx.assets.sprites.add(kParisHudAtlas, load_scope_atlas(level));
    ctx.assets.sprites.add(kParisScopeMask, scope_mask());
    rifle_ambient_ = level.character_ambient();
    rifle_ground_ = level.character_ground();
    for (std::size_t i = 0; i < rifle_lights_.size(); ++i)
        rifle_lights_[i] = {level.character_light_directions()[i], level.character_light_colours()[i] * 0.68f};

    const auto bytes = level.read_file("data\\car\\model\\helicopter.crp");
    const CarpFile carp(bytes);
    const auto parts = driving::build_vehicle_parts(carp, carp.load_elf(), true, true);
    helicopter_shapes_ = parse_ssh(level.read_file("data\\car\\model\\helicopter.ssh"));
    // Part 2 is the rotor blur. The open boarding configuration leaves the side door behind.
    constexpr int omitted[] = {1, 3};
    helicopter_ = renderer.upload(driving::build_bound_vehicle_body(carp, parts, 9, omitted), {&helicopter_shapes_});

    // The DRIVING rifle is embedded in its proprietary actor mesh. Use the same
    // game's first-person Tactical Sniper and idle clip from the ACTION armory.
    try {
        rifle_ = WeaponTable::from_elf(ctx.action_elf).weapon(30);
        rifle_bank_ = open_character_bank(ctx.files, "07000005.bin");
        const SkinDef* skin = rifle_bank_->skin(rifle_.model_gfx);
        if (!skin) {
            rifle_bank_ = open_character_bank(ctx.files, "07000024.bin");
            skin = rifle_bank_->skin(rifle_.model_gfx);
        }
        if (skin) {
            rifle_animation_ = std::make_unique<CharacterInstance>(*rifle_bank_, *skin);
            rifle_animation_->play(rifle_.anim_idle);
            rifle_renderer_ = std::make_unique<CharacterRenderer>(*rifle_bank_);
            rifle_view_ = std::make_unique<WeaponView>(*rifle_bank_, *rifle_renderer_);
        }
        if (const auto* commando = ctx.mp_data.find_character(9)) {
            gunman_bank_ = open_character_bank(ctx.files, "07000024.bin");
            if (const auto* gunman_skin = gunman_bank_->skin(commando->skin.skin_hash)) {
                gunman_ = std::make_unique<CharacterInstance>(*gunman_bank_, *gunman_skin);
                const auto stances = read_anim_sets(ctx.action_elf);
                const auto stance = std::ranges::find(stances, "Rifle", &AnimSet::name);
                if (stance != stances.end() && !stance->ladder.empty()) {
                    gunman_->play(stance->ladder.front());
                    gunman_->set_frame(12.0f);
                }
                gunman_renderer_ = std::make_unique<CharacterRenderer>(*gunman_bank_);
            }
        }
    } catch (const std::exception& e) {
        std::fprintf(stderr, "Paris sniper viewmodel: %s\n", e.what());
    }
}

void ParisIntroView::draw_helicopter(driving::SceneRenderer& renderer, const driving::ParisIntro& intro,
                                     const Mat4& vp) {
    if (!intro.aiming()) renderer.draw(helicopter_, vp, intro.helicopter());
}

void ParisIntroView::draw_gunman(const driving::ParisIntro& intro, const Mat4& vp) {
    const auto& gunman_pose = intro.gunman_pose();
    if (!gunman_pose || !gunman_) return;
    const auto& c = intro.camera();
    const Vec3 right = normalised(cross(c.target - c.eye, c.up));
    gunman_renderer_->draw_projected(vp, right, c.up, gunman_->skin(), gunman_->palette(), *gunman_pose,
                                     0, {}, {.tint = {0.6f, 0.65f, 0.62f}});
}

void ParisIntroView::draw_rifle(const driving::ParisIntro& intro, float aspect) {
    if (!intro.show_rifle() || !rifle_view_) return;
    const auto& shot = intro.camera();
    const Vec3 aim = shot.target - shot.eye;
    const Camera camera{shot.eye, std::atan2(-aim[0], -aim[2]),
                        std::atan2(aim[1], std::hypot(aim[0], aim[2])), shot.fovy};
    const float recoil = intro.shot_seconds() * 0.10f;
    ViewModel view;
    view.visible = true;
    view.weapon = rifle_.id;
    view.skin = &rifle_animation_->skin();
    view.anim = rifle_animation_.get();
    view.offset = rifle_.gun_offset + Vec3{0.07f, 0.02f + recoil * 0.10f, 0.15f - recoil};
    view.muzzle_flash = intro.shot_seconds() > 0.72f ? 1.0f : 0.0f;
    view.flash_color = {1.0f, 0.77f, 0.36f};
    const CharacterLighting light{.tint = rifle_ambient_, .directional = rifle_lights_, .ground_tint = rifle_ground_};
    glClear(GL_DEPTH_BUFFER_BIT);
    rifle_view_->draw(camera, aspect, view, rifle_, light, nullptr, false);
}

void ParisIntroView::draw_hud(ui::Renderer& ui, ui::TextRenderer& text, const driving::ParisIntro& intro) const {
    constexpr float x = 320.0f, y = ui::kScreenH * 0.5f;
    const float left = x - ui.canvas_width() * 0.5f;
    if (intro.aiming()) {
        constexpr float ry = 142.0f, rx = ry / ui::kScreenXScale;
        constexpr ui::Color shade{0, 0, 0, 78}, lines{122, 124, 123, 82};
        ui.fill({left, 0, x - rx - left, ui::kScreenH}, shade);
        ui.fill({x + rx, 0, x - rx - left, ui::kScreenH}, shade);
        ui.fill({x - rx, 0, 2 * rx, y - ry}, shade);
        ui.fill({x - rx, y + ry, 2 * rx, y - ry}, shade);
        ui.draw(kParisScopeMask, {x - rx, y - ry, rx * 2, ry * 2}, {128, 128, 128, 128});
        for (int px : {-1, 1})
            for (int py : {-1, 1})
                ui.draw(kParisHudAtlas, {px < 0 ? x - rx : x, py < 0 ? y - ry : y, rx, ry},
                        {px < 0 ? 152.0f : 0.0f, py < 0 ? 152.0f : 0.0f, px * 152.0f, py * 152.0f},
                        {108, 110, 109, 85});
        ui.fill({left, y - 0.6f, x - rx - left, 1.2f}, lines);
        ui.fill({x + rx, y - 0.6f, x - rx - left, 1.2f}, lines);
        ui.fill({x - 0.6f, 0, 1.2f, y - ry}, lines);
        ui.fill({x - 0.6f, y + ry, 1.2f, y - ry}, lines);
        ui.draw(kParisHudAtlas, {x - 29, y - 28, 58, 56}, {161, 226, 29, 29}, {121, 124, 123, 120});
        for (int i = 0; i < 9; ++i) {
            const float a = (float(i) - 4.0f) * 0.148f;
            const float sx = x - (rx - 14) * std::cos(a);
            const float sy = y + (ry - 12) * std::sin(a);
            ui.fill({sx - 2.7f, sy - 7.5f, 5.4f, 15.0f}, {128, 128, 128, std::uint8_t(8 - i < intro.ammo() ? 120 : 44)});
        }
        ui::TextStyle state{.font = 2, .color = 0x846B43FF, .drop_shadow = true};
        if (intro.auto_aim()) {
            if (intro.fire_prompt()) ui.fill({left + 34, 44, 6, 6}, {128, 6, 4, 128});
            text.draw(left + 46, 55, "Auto-aim on", state);
        }
    } else if (!intro.show_rifle()) {
        ui.fill({left, 0, ui.canvas_width(), 60}, {0, 0, 0, 128});
        ui.fill({left, ui::kScreenH - 60, ui.canvas_width(), 60}, {0, 0, 0, 128});
    }
    ui::TextStyle centered{.font = 2, .color = 0x896C42FF, .drop_shadow = true, .align = ui::Align::Center};
    if (intro.fire_prompt()) text.draw(x, 114, "Press ~R to fire", centered);
    if (const std::string_view hint = intro.instruction(); !hint.empty()) text.draw(x, 374, hint, centered);
}

} // namespace nf::app

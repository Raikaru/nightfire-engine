// Single-player ACTION session: build, tick, draw, pause and end-mission.
#include "app/session_sp.hpp"

#include "app/campaign_results.hpp"
#include "app/movie.hpp"
#include "app/glass_shards.hpp"
#include "app/sp_debug.hpp"
#include "game/sp_state_ids.hpp"
#include "game/drone_sm.hpp"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <map>
#include <span>
#include <sstream>
#include <utility>

#include "assets/bin_archive.hpp"
#include "assets/character.hpp"
#include "assets/cutscene.hpp"
#include "assets/level.hpp"
#include "assets/menu_validate.hpp"
#include "assets/mission_data.hpp"
#include "assets/strings.hpp"
#include "audio/audio.hpp"
#include "audio/music_director.hpp"
#include "game/arena_view.hpp"   // kViewFovY (Camera_CalcViewAngles 1.0471976)
#include "game/drone_render.hpp"
#include "game/drone_system.hpp"
#include "game/local_pad.hpp"
#include "game/mission.hpp"
#include "game/nav.hpp"
#include "game/nfgame_effects.hpp"
#include "game/nfgame_weapon_view.hpp"
#include "game/plr_stats.hpp"
#include "game/sp_common.hpp"
#include "game/sp_placement.hpp"
#include "game/sp_tables.hpp"
#include "game/weapons.hpp"
#include "game/world.hpp"
#include "render/character_renderer.hpp"
#include "render/gl.hpp"
#include "render/post_fx.hpp"
#include "render/level_renderer.hpp"
#include "render/weather_renderer.hpp"
#include "ui/prompts.hpp"
#include "ui/art_sheet.hpp"
#include "ui/menu_audio.hpp"

namespace nf::app {

// Own the outgoing section's score until the new world takes over the audio
// device. MusicDirector and AudioSystem borrow the objects declared before them.
struct SectionLoad {
    Uint64 started = SDL_GetTicksNS();
    Uint64 next_audio_tick = started;
    std::unique_ptr<SoundArchive> archive;
    std::unique_ptr<audio::AudioSystem> audio;
    std::unique_ptr<audio::MusicDirector> music;

    void tick_audio() {
        const auto now = SDL_GetTicksNS();
        if (!audio || now < next_audio_tick) return;
        next_audio_tick = now + SDL_NS_PER_SECOND / 60;
        music->update();
        audio->update();
    }
};

namespace {

constexpr float kTau = 6.2831853071795864769f;
constexpr Uint64 kSectionLoadTime = 5 * SDL_NS_PER_SECOND;
constexpr Uint64 kSectionFadeTime = 450 * SDL_NS_PER_MS;

struct SectionLoadingCopy {
    std::string_view title;
    std::string_view objective;
    std::string_view hint;
    std::uint32_t artwork = 0;
};

// ACTION's ResetMap_LevelCode2Img table. Choose one of each destination's
// authored hints, with the section-specific hint first when one exists.
struct SectionLoadingLabels {
    std::uint8_t level_suffix, art, objective;
    std::uint16_t hint;
};
constexpr SectionLoadingLabels kSectionLoadingLabels[] = {
    {0x02, 0xd2, 0x08, 0x0d1}, {0x03, 0xd2, 0x0a, 0x0cd}, {0x04, 0xd2, 0x0d, 0x0d0},
    {0x06, 0xd0, 0x01, 0x0c1}, {0x07, 0xd0, 0x02, 0x0c2}, {0x08, 0xd0, 0x03, 0x0c4},
    {0x0a, 0xd5, 0x19, 0x0d7}, {0x0b, 0xd5, 0x1d, 0x0e5}, {0x0d, 0xd3, 0x2f, 0x0ea},
    {0x12, 0xd6, 0x37, 0x0fa}, {0x4a, 0xd6, 0x39, 0x0fb}, {0x13, 0xd6, 0x3a, 0x111},
    {0x15, 0xd1, 0x4d, 0x0ff}, {0x16, 0xd1, 0x4f, 0x100},
};

SectionLoadingCopy section_loading_copy(const AppContext& ctx, std::uint32_t destination) {
    const auto rows = load_mission_data(ctx.action_elf);
    const auto target = std::ranges::find(rows, destination, &MissionEntry::level);
    SectionLoadingCopy copy;
    if (target == rows.end()) return copy;
    const auto titles = load_sp_level_order(ctx.action_elf);
    if (const auto title = std::ranges::find(titles, target->base, &SpLevelRow::level); title != titles.end())
        copy.title = ctx.assets.strings.label(title->name);
    if (const auto entry = std::ranges::find(kSectionLoadingLabels, destination & 0xffu,
                                               &SectionLoadingLabels::level_suffix);
        entry != std::end(kSectionLoadingLabels)) {
        copy.artwork = 0x03000000u | entry->art;
        copy.objective = ctx.assets.strings.label(0x04000000u | entry->objective);
        copy.hint = ctx.assets.strings.label(0x01000000u | entry->hint);
    }
    if (copy.hint.starts_with("HINT")) copy.hint.remove_prefix(4);
    if (const auto head = copy.hint.find_first_not_of(" \r\n\t"); head != std::string_view::npos)
        copy.hint.remove_prefix(head);
    return copy;
}

std::string wrap_loading_text(std::string_view source, const ui::TextRenderer& text, const ui::TextStyle& style) {
    constexpr float width = 570.0f;
    std::istringstream words{std::string(source)};
    std::string full, line, word;
    while (words >> word) {
        const std::string candidate = line.empty() ? word : line + ' ' + word;
        if (!line.empty() && text.measure(candidate, style).width > width) {
            full += line + '\n';
            line = word;
        } else {
            line = candidate;
        }
    }
    return full + line;
}

bool section_load_quit() {
    SDL_Event event;
    while (SDL_PollEvent(&event)) {
        if (event.type != SDL_EVENT_QUIT && event.type != SDL_EVENT_WINDOW_CLOSE_REQUESTED) continue;
        event = {};
        event.type = SDL_EVENT_QUIT;
        SDL_PushEvent(&event);
        return true;
    }
    return false;
}

// Mission_Update sends these final maps to a pre-rendered outro before P_NFRESULTS.
std::uint32_t mission_outro(std::uint32_t level) {
    switch (level) {
    case 0x07000004: case 0x07000008: case 0x0700000b: case 0x0700000d:
    case 0x0700000f: case 0x07000013: case 0x0700001b:
        return level + 0x00300000;
    case 0x07000016:
        return 0x07300017;
    default:
        return 0;
    }
}

struct Checkpoint {
    std::string_view key, name, bin;
    std::optional<Vec3> position;
    float yaw;
    int give;
    std::vector<std::pair<int, int>> channels;
    std::vector<std::uint32_t> scenes{};
    float pitch = 0;
};

const Checkpoint kExchangeCheckpoints[] = {
    {"truck", "Truck approach", "07000005.bin", Vec3{54, 29.3f, 93.7f}, -1.57f, -1, {}},
    {"library", "Library after Drake's speech", "07000007.bin", std::nullopt, 0, -1,
        {{71, 1}, {72, 1}, {73, 1}, {21, 1}, {39, 1}, {169, 1}}, {0x06000073, 0x06000072}},
    {"safe", "Safe-room approach", "07000008.bin", Vec3{153.6f, 43.033f, -120.72f}, 1.57f, 78, {{137, 1}}},
    {"gondola", "Gondola departure", "07000008.bin", Vec3{112, 27.8f, -125.8f}, 3.14f, 44, {{74, 1}}},
};

const Checkpoint kDoubleCrossCheckpoints[] = {
    {"mayhew-escort", "Escort Mayhew", "07000001.bin", std::nullopt, 0, -1, {}, {0x06000087}},
    {"mayhew-computer", "Mayhew's computer", "07000002.bin",
        Vec3{-48.86f, 6.44f, -21.64f}, kTau * .5f, -1, {}, {0x06000084}, -.25f},
    {"geishas", "Geisha rescue", "07000002.bin",
        Vec3{-29.30f, 6.39f, -20.28f}, kTau * .25f, 18, {}, {0x06000084}},
    {"pond", "South garden pond", "07000002.bin",
        Vec3{-56.90f, 5.45f, 20.10f}, -.74f, -1, {}, {0x06000084}},
    {"dragon-safe", "Dragon Safe", "07000003.bin",
        Vec3{5.35f, 5.89f, -42.55f}, kTau * .25f, -1, {{77, 1}}},
    {"servants", "Servants' quarters", "07000003.bin", std::nullopt, 0, 18, {{77, 1}}},
    {"assassin", "Assassin fight", "07000004.bin",
        Vec3{-6.0f, 5.36f, 36.6f}, 2.67f, 18, {}, {0x06000083, 0x06000082}},
};

const Checkpoint kPhoenixFireCheckpoints[] = {
    {"phoenix-stairwell", "Upper stairwell", "07000011.bin", Vec3{15.71f, 47.83f, -5.38f}, 1.57f, -1,
        {{18, 1}, {56, 1}}, {0x060008c0}},
    {"phoenix-stair-exit", "Lower stairwell exit", "07000011.bin", Vec3{15.51f, 16.13f, -3.03f}, -2.54f, -1,
        {{18, 1}, {56, 1}}, {0x060008c0}},
    {"phoenix-offices", "Lower office floor", "07000012.bin", std::nullopt, 0, -1, {}},
    {"phoenix-shaft", "Elevator shaft", "0700004a.bin", std::nullopt, 0, -1, {{77, 1}}},
    {"phoenix-lobby", "Lobby arrival", "07000013.bin", std::nullopt, 0, -1, {}},
};

const Checkpoint kCountdownCheckpoints[] = {
    {"countdown-rook", "Rook encounter", "07000014.bin", Vec3{20.10f, 1.04f, -23.45f}, 1.57f, 26,
        {{71, 1}, {72, 1}, {74, 1}, {133, 1}, {135, 1}, {136, 1}}},
};

// Night Shift. On 0700000b channel 75 is the section's entry channel (the objectives wait for it),
// 76 and 77 are the first two objectives, and 6 feeds 78 ("files") through the map's own OR, which
// with 76 arms the roof door. Finishing 060004fa sets what that scene sets at its end (87, 89, 117).
const Checkpoint kNightShiftCheckpoints[] = {
    {"night-office", "Office floor", "0700000a.bin", std::nullopt, 0, -1, {}},
    {"night-executive", "Executive floor start", "0700000b.bin", std::nullopt, 0, -1, {{75, 1}}},
    {"night-roof-door", "Roof door, files retrieved", "0700000b.bin", Vec3{-11.5f, 47.88f, 6.9f}, 0, -1,
        {{75, 1}, {76, 1}, {77, 1}, {6, 1}}},
    {"night-roof", "Rooftop after the cutscene", "0700000b.bin", Vec3{-0.42f, 58.14f, 27.08f}, 0, -1,
        {{75, 1}, {76, 1}, {77, 1}, {6, 1}}, {0x060004fa}},
};

std::span<const Checkpoint> mission_checkpoints(std::uint32_t mission_base) {
    switch (mission_base) {
    case 0x07000009: return kNightShiftCheckpoints;
    case 0x07000001: return kDoubleCrossCheckpoints;
    case 0x07000005: return kExchangeCheckpoints;
    case 0x07000011: return kPhoenixFireCheckpoints;
    case 0x07000014: return kCountdownCheckpoints;
    default: return {};
    }
}

const Checkpoint* find_checkpoint(std::string_view key) {
    for (const auto base : {0x07000001u, 0x07000005u, 0x07000009u, 0x07000011u, 0x07000014u}) {
        for (const auto& checkpoint : mission_checkpoints(base))
            if (checkpoint.key == key) return &checkpoint;
    }
    return nullptr;
}

Camera interpolate_camera(const Vec3& previous_eye, float previous_yaw, float previous_pitch,
                          const Player& current, float alpha) {
    const Vec3 eye = previous_eye + (current.shaken_eye() - previous_eye) * alpha;
    const float yaw = previous_yaw + std::remainder(current.view_yaw() - previous_yaw, kTau) * alpha;
    const float pitch = previous_pitch + (current.view_pitch() - previous_pitch) * alpha;
    return camera_for_eye_yaw_pitch(eye, yaw, pitch);
}
// P_ENDMISSION lives in the level-bin menu script (frontend_level.cpp); P_NFRESULTS in the frontend script.
constexpr std::uint32_t kPageEndMission = 0x40000042;
constexpr std::uint32_t kPageLockKeypad = 0x40000021;

// Menu pad from the keyboard plus the first gamepad's buttons (the shared menu bindings).
PadState menu_pad(SDL_Gamepad* gamepad) { return input_bindings().sample(InputContext::Menu, gamepad); }

}  // namespace

std::optional<SpLaunch> checkpoint_launch(std::string_view key, int difficulty) {
    const auto* checkpoint = find_checkpoint(key);
    if (!checkpoint) return std::nullopt;
    SpLaunch launch{std::string(checkpoint->bin), difficulty, checkpoint->channels, checkpoint->give};
    launch.checkpoint = key;
    return launch;
}

struct SpSession::Impl {
    Impl(AppContext& c, Window& w, ui::Renderer& u, ui::TextRenderer& t, const SpLaunch& l, AppConfig& cfg,
         audio::AudioSystem* menus)
        : ctx(c), window(w), ui(u), text(t), launch(l), config(cfg), timing(float(cfg.logic_hz)), user_config(cfg),
          menu_audio(menus) {}

    AppContext& ctx;
    Window& window;
    ui::Renderer& ui;
    ui::TextRenderer& text;
    SpLaunch launch;
    AppConfig config;
    FrameTiming timing;
    AppConfig& user_config;   // controller style / Y-inversion edited in the pause menu persist here
    audio::AudioSystem* menu_audio;
    bool occlusion_on = false;  // the audio system has the occlusion query (user_config.sound_occlusion)
    const CutscenePlayer* skip_prompt_scene = nullptr;
    float skip_prompt_time = 0;
    bool previous_action = false, swallow_action = false;

    // Declared in dependency order (Level outlives World, bank outlives renderers).
    std::vector<std::uint8_t> bin_bytes;  // raw level .bin (cutscenes, menu script)
    std::unique_ptr<Level> level;
    std::uint32_t level_id = 0;
    std::unique_ptr<World> world;
    std::unique_ptr<CharacterBank> bank;
    WeaponSystem* weapons = nullptr;  // owned by World
    drone::DroneSystem* drones = nullptr;
    sp::SpSystem* spsys = nullptr;
    MissionSystem* mission_sys = nullptr;  // owned by World (absent when the level has no MissionData entry)
    std::uint32_t mission_base = 0;
    std::uint64_t play_frames = 0;
    std::unique_ptr<NavNetwork> nav;
    SpriteLibrary fx_sprites;  // level chunk sprites for WeaponEffects (must outlive `effects`)
    std::unique_ptr<WeaponEffects> effects;
    std::unique_ptr<Hud> hud;
    std::unique_ptr<LevelRenderer> renderer;
    std::unique_ptr<PostFx> postfx;   // enhanced lighting (AppConfig::enhanced_lighting), else null
    std::unique_ptr<WeatherRenderer> weather;
    std::unique_ptr<CharacterRenderer> chars;
    std::unique_ptr<WeaponView> weapon_view;
    std::map<std::pair<std::uint32_t, std::uint32_t>, std::unique_ptr<CharacterInstance>> script_characters;
    std::unique_ptr<drone::DroneRenderer> drone_renderer;
    SpDebugOverlay debug_overlay;
    GlassShards glass_shards;
    long debug_tick = 0;
    ViewModel previous_viewmodel{};
    MenuFile level_menu;
    bool has_level_menu = false;

    std::unique_ptr<SoundArchive> archive;
    std::unique_ptr<audio::AudioSystem> audio;
    std::unique_ptr<audio::MusicDirector> music;
    struct ScriptSound {
        audio::SfxHandle handle = 0;
        std::int32_t tag = 0;
    };
    std::map<std::pair<std::size_t, std::uint16_t>, ScriptSound> script_sounds;
    audio::SfxHandle watch_laser_sound = 0;
    audio::SfxHandle mounted_laser_sound = 0;
    std::int32_t next_script_sound_tag = 1;
    float step_distance = 0.0f;
    SDL_Gamepad* gamepad = nullptr;
    LocalPad pad{true, nullptr};

    int death_frames = 0;  // ticks since the end began (Done, death or fail signal)
    bool end_shown = false;
    bool mission_won = false;  // the state machine reported Succeeded before Done
    PlrStats plr_;              // mission counters feeding the results score
    bool bond_popup = false;
    PlrScoreTables score_tables_;
    bool score_tables_ok_ = false;
    bool give_given = false, give_done = false;  // --give ID debug equip progress
    std::uint64_t prev_deaths_ = 0;    // SpSystem::stats.deaths edge = kills
    std::uint64_t prev_mframes_ = 0;   // mission frames edge = elapsed time

    bool build() {
        std::string bin = launch.bin;
        bin_bytes = read_level_bin(ctx.files, bin);
        if (bin_bytes.empty()) {
            std::fprintf(stderr, "nightfire: no such level .bin: %s\n", launch.bin.c_str());
            return false;
        }
        level = std::make_unique<Level>(bin_bytes);  // copy: entries below still need the raw .bin
        if (!level->map()) {
            std::fprintf(stderr, "nightfire: %s has no Map entry\n", launch.bin.c_str());
            return false;
        }
        level_id = level_id_from_name(launch.bin);
        const std::vector<SpawnPoint> spawns = find_spawn_points(*level);
        if (spawns.empty()) {
            std::fprintf(stderr, "nightfire: %s has no player start markers\n", launch.bin.c_str());
            return false;
        }
        std::string tuning_text;
        PlayerParams params;
        if (const GameFile* tuning = ctx.files.find("TuningVars.txt")) {
            const auto raw = ctx.files.read(*tuning);
            tuning_text.assign(reinterpret_cast<const char*>(raw.data()), raw.size());
            params = player_params_from_tuning(tuning_text, level_tuning_section(level_id));
        }
        params.health.damage.mode = GameMode::SinglePlayer;
        const DamageTuning weapon_tuning = params.health.damage;  // WeaponSystem also uses its copy for auto-aim.
        params.health.damage.difficulty = launch.difficulty;
        if (level_id == 0x07000014) params.crouch_body_height = .608f;

        world = std::make_unique<World>(*level, InputTables::from_elf(ctx.action_elf), params);
        auto start = std::find_if(spawns.begin(), spawns.end(), [&](const SpawnPoint& marker) {
            return launch.entry_channel != 0 && marker.entry_channel == launch.entry_channel;
        });
        world->spawn_player(0, start == spawns.end() ? spawns.front() : *start);
        // The profile's controller style and Y-axis inversion (PlayerSetting+0xE / +0).
        world->settings(0).controller_style = std::clamp(config.controller_style, 0, 7);
        world->settings(0).invert_look = config.invert_y;

        bank = open_character_bank(ctx.files, launch.bin);
        if (const SkinDef* bond = bank->skin(0x05000007))
            world->player(0)->set_rope_animator(make_rope_animator(*bank, *bond));
        auto weapons_owned =
            std::make_unique<WeaponSystem>(WeaponTable::from_elf(ctx.action_elf), weapon_tuning);
        weapons_owned->set_autoaim(AutoaimTuning::load(tuning_text, ""));
        weapons_owned->set_bank(bank.get());
        weapons = weapons_owned.get();
        world->add_system(std::move(weapons_owned));

        // NPCs: nav + drones + the single-player layer (mirrors DroneCli::setup --sp).
        drone::DroneConfig dcfg;
        dcfg.elf = &ctx.action_elf;
        dcfg.level_id = level_id;
        dcfg.difficulty = launch.difficulty;
        dcfg.tuning = drone::DroneTuning::load(tuning_text, level_id);
        nav = std::make_unique<NavNetwork>(*level, world->collision(), NavLimits::for_level(level_id));
        auto sys = std::make_unique<drone::DroneSystem>(*world, *bank, dcfg);
        drones = sys.get();
        drones->set_nav(nav->empty() ? nullptr : nav.get());
        drones->set_weapons(weapons);
        weapons->set_drone_system(drones);   // idle-fidget threat gate (any_visible_threat)
        drones->callbacks().player_alive = [this](int slot) { return weapons->alive(slot); };
        // Logged so a report of a guard seeing Bond where he should not can be traced to a place.
        drones->callbacks().on_first_seen = [this](drone::Drone& d) {
            const Player* bond = world->player(0);
            const Vec3 at = bond ? bond->pos : Vec3{};
            std::printf("drone %d at %.1f,%.1f,%.1f: first sight of the player at %.1f,%.1f,%.1f (%.1f away, tick %u)\n",
                        d.id, d.pos[0], d.pos[1], d.pos[2], at[0], at[1], at[2], length(d.pos - at), d.now());
            std::fflush(stdout);
        };
        sp::SpConfig spcfg;
        spcfg.level_id = level_id;
        spcfg.difficulty = launch.difficulty;
        auto sp = std::make_unique<sp::SpSystem>(*drones, sp::parse_sp_level(*level, level_id),
                                                 sp::SpTables::load(ctx.action_elf), spcfg);
        spsys = sp.get();
        world->add_system(std::move(sp));
        world->add_system(std::move(sys));
        const std::size_t placed = spsys->spawn_placed();

        // Mission flow (Scripting): objectives, movers, cutscenes and success/failure.
        const auto mission_rows = load_mission_data(ctx.action_elf);
        for (const MissionEntry& entry : mission_rows) {
            if (entry.level != level_id) continue;
            auto mission = std::make_unique<MissionSystem>(*level, level_id, entry, *weapons, spsys,
                                                           launch.carried_channels ? &*launch.carried_channels : nullptr);
            // Sections whose opening objective waits on one of this section's objectives.
            std::map<std::uint32_t, std::uint16_t> handoffs;
            for (const MissionEntry& other : mission_rows) {
                if (other.base != entry.base || other.level == entry.level || other.objectives.empty()) continue;
                const auto wanted = other.objectives.front().channel2;
                if (wanted != 0 && wanted != 255 &&
                    std::any_of(entry.objectives.begin(), entry.objectives.end(),
                                [&](const MissionObjective& o) { return o.channel == wanted; }))
                    handoffs[other.level] = wanted;
            }
            mission->set_section_handoffs(std::move(handoffs));
            for (const auto& [hash, data] : bank->cutscenes()) {
                try {
                    mission->add_scripts({{hash, parse_cutscene_bin(data)}});
                } catch (const std::exception& ex) {
                    std::fprintf(stderr, "nightfire: %s: cutscene %08x skipped: %s\n", launch.bin.c_str(), hash,
                                 ex.what());
                }
            }
            mission_base = entry.base;
            mission_sys = mission.get();
            mission_sys->set_character_bank(bank.get());
            world->player(0)->set_use_handler([mission = mission_sys, player = world->player(0)](const Player::ActivationProbe& probe) {
                return mission->activate_at(probe.center, probe.radius, player->pos);
            });
            world->add_system(std::move(mission));
            weapons->attach(*world);
            SpawnLoadout loadout;
            loadout.start_weapon = 0;
            loadout.sleeve = 1;
            weapons->spawn_player(0, loadout);
            // Player_InitWeapon resets weapons and armour for the party disguise.
            // The stock party entry equips fists and keeps the pistol in inventory.
            if (launch.inventory.valid && level_id != 0x07000007)
                mission_sys->ram_load(*world, 0, launch.inventory);
            else
                mission_sys->apply_loadout(0);
            if (launch.entry_channel != 0) mission_sys->set_channel(launch.entry_channel, 1);
            for (const auto& [ch, val] : launch.channels) {
                mission_sys->set_channel(std::uint16_t(ch), std::uint8_t(val));
                std::printf("mission: debug preset channel %d = %d\n", ch, val);
            }
            if (const auto* checkpoint = find_checkpoint(launch.checkpoint)) {
                for (const auto scene : checkpoint->scenes)
                    mission_sys->finish_checkpoint_scene(*world, scene, timing);
                if (checkpoint->position)
                    world->player(0)->place_at_rest(*checkpoint->position, checkpoint->yaw, checkpoint->pitch, 1);
                std::printf("mission checkpoint: %s at %.2f,%.2f,%.2f\n", launch.checkpoint.c_str(),
                            world->player(0)->pos[0], world->player(0)->pos[1], world->player(0)->pos[2]);
            }
            if (launch.give >= 0)  // --give ID: applied in tick_world once the slot state exists
                std::printf("mission: debug give weapon %d (armed, applies when idle)\n", launch.give);
            break;
        }

        if (level->map()) fx_sprites.add(level->map()->chunk);
        effects = std::make_unique<WeaponEffects>(weapons->table(), *bank, &fx_sprites);
        effects->set_map_lights(bank->lights());
        effects->set_level(level.get());
        glass_shards.set_collision([this](const Vec3& from, const Vec3& to) -> std::optional<GlassShards::Hit> {
            auto hit = world->collision().ray(from, to, pick::kIgnoreGhost);
            if (const auto* moving = world->objects().moving_meshes()) {
                const auto other = moving->ray(from, to, pick::kIgnoreGhost);
                if (other && (!hit || other->dist < hit->dist)) hit = other;
            }
            if (!hit) return std::nullopt;
            return GlassShards::Hit{hit->point, hit->normal};
        });
        effects->set_debris_collision([this](const Vec3& from, const Vec3& to) -> std::optional<WeaponEffects::DebrisHit> {
            auto hit = world->collision().ray(from, to, pick::kIgnoreGhost);
            if (const auto* moving = world->objects().moving_meshes()) {
                const auto other = moving->ray(from, to, pick::kIgnoreGhost);
                if (other && (!hit || other->dist < hit->dist)) hit = other;
            }
            if (!hit) return std::nullopt;
            return WeaponEffects::DebrisHit{hit->point, hit->normal};
        });
        for (const BinEntry& e : parse_bin_archive(Bytes(bin_bytes))) {
            if (e.type != EntryType::Script || (e.hash != 0x06000052 && e.hash != 0x060007C4)) continue;
            try {
                effects->set_explosion_script(std::uint32_t(e.hash), e.data);
            } catch (const std::exception& ex) {
                std::fprintf(stderr, "nightfire: %s: effect script %08x skipped: %s\n", launch.bin.c_str(),
                             e.hash, ex.what());
            }
        }

        add_level_sprites(ctx.assets.sprites, Bytes(bin_bytes));
        HudConfig hcfg;
        hcfg.frame_rate = timing.FRAME_RATE;
        hud = std::make_unique<Hud>(ctx.assets, ctx.hud_data, hcfg);

        gl::set_texture_filtering(user_config.use_texture_filtering());
        gl::set_texture_mod_dir(user_config.texture_mods ? std::filesystem::path(ctx.gamedir) / "texture-overrides" : std::filesystem::path());
        renderer = std::make_unique<LevelRenderer>(*level);
        renderer->set_level(level_id);
        if (user_config.use_enhanced_lighting()) postfx = std::make_unique<PostFx>(window.msaa_samples());
        {
            std::vector<WorldLight> radiators;
            for (const MapLight& l : bank->lights())
                radiators.push_back({l.position, l.radius, {l.color[0], l.color[1], l.color[2]}});
            renderer->set_radiators(std::move(radiators));
            // Walls stop muzzle flashes and explosions (see LevelRenderer::light_mask).
            if (postfx)
                renderer->set_light_occlusion([this](const Vec3& from, const Vec3& to) {
                    return world->collision().line_of_sight(from, to, pick::kIgnoreGhost);
                });
        }
        weather = std::make_unique<WeatherRenderer>(*level);
        weather->set_level(level_id);
        chars = std::make_unique<CharacterRenderer>(*bank);
        weapon_view = std::make_unique<WeaponView>(*bank, *chars);
        drone_renderer = std::make_unique<drone::DroneRenderer>(*bank);

        level_menu = load_menu_from_bin(Bytes(bin_bytes));
        has_level_menu = true;
        // Audio: level bank, volumes from the persisted settings, music script.
        archive = std::make_unique<SoundArchive>(std::filesystem::path(ctx.gamedir));
        audio = std::make_unique<audio::AudioSystem>(*archive);
        audio->enter_level(level_id);
        // The executive laser countdown can outlive its source map and PA bank.
        if (level_id == 0x0700000b)
            if (const auto bank = SoundArchive::level_bank_hash(0x0700000a))
                audio->load_fallback_bank_hash(*bank);
        std::vector<MapSound> map_sounds;
        for (const auto& chunk : level->chunks()) {
            for (const auto& block : chunk.chunk.blocks) {
                if (block.id != std::uint8_t(BlockId::MapSounds)) continue;
                auto sounds = parse_map_sounds(block.data);
                map_sounds.insert(map_sounds.end(), sounds.begin(), sounds.end());
            }
        }
        audio->load_map_sounds(std::move(map_sounds));
        audio->set_sfx_volume(config.sfx_volume);
        audio->set_music_volume(config.music_volume);
        audio->set_subtitle_callback([this](const audio::SubtitleEvent& subtitle) {
            // Snd2Lbl's high bit forces display. It is not part of the string-table key.
            hud->add_message(HudMessage{HudMsgType::Subtitle, subtitle.label & 0x7FFFFFFFu, {},
                                         int(std::ceil(subtitle.duration_sec * FrameTiming::kReferenceHz))});
        });
        music = std::make_unique<audio::MusicDirector>(*audio, ctx.music);
        music->start_level(level_id);

        // NPC -> app hooks: text, music, speech/SFX and mission fail.
        spsys->on_text = [this](std::uint32_t label) { hud->add_message(HudMessage{HudMsgType::Info, label, {}, 180}); };
        spsys->on_music_event = [this](int event, int arg) { music->event(std::uint32_t(event), arg); };
        spsys->on_combat_music = [this] { music->event(2, 5); };
        spsys->on_sfx = [this](drone::Drone& drone, int sfx_id) {
            return audio->play_sfx(std::uint32_t(sfx_id), {.position = drone.pos});
        };
        spsys->sfx_finished = [this](int handle) { return !audio->is_playing(handle); };
        drones->callbacks().on_footstep = [this](drone::Drone& drone) { play_footstep(drone.pos); };
        drones->callbacks().on_anim_sound = [this](drone::Drone& drone, int sfx_id) {
            audio->play_sfx(std::uint32_t(sfx_id), {.position = drone.pos});
        };
        // Scoring tables + per-mission counter reset (results score source).
        try {
            score_tables_ = load_plr_score_tables(ctx.action_elf);
            score_tables_ok_ = true;
        } catch (const std::exception& e) {
            std::fprintf(stderr, "nightfire: score tables unavailable: %s\n", e.what());
        }
        plr_ = launch.stats;
        play_frames = launch.play_frames;
        plr_.carry_bond_count(launch.bond_count);
        const Player& p = *world->player(0);
        std::printf("%s: %zu placements, %zu npcs, spawn at %.2f,%.2f,%.2f\n", launch.bin.c_str(),
                    level->placements().size(), placed, p.pos[0], p.pos[1], p.pos[2]);
        return true;
    }

    // How blocked the path of a sound to the listener is, 0 (clear) to 1 (not in the original; see
    // AudioSystem::set_occlusion_query). Four rays leave the listener: to the source, to a point above
    // it and to one either side, each stopped short of the source so the thing making the sound
    // (a door, a machine in a wall) does not block itself. A source in plain sight is clear. Otherwise
    // a blocked ray counts by how many pieces of the level it crosses, a closed door being one, and
    // the rays are averaged, so a sound round the edge of a doorway is only partly muffled.
    float sound_occlusion(const Vec3& from, const Vec3& source) const {
        const Vec3 d = source - from;
        const float dist = length(d);
        if (dist < 1.5f) return 0.0f;
        const Vec3 dir = d * (1.0f / dist);
        Vec3 side = cross(Vec3{0, 1, 0}, dir);
        const float side_len = length(side);
        side = side_len > 0.01f ? side * (1.0f / side_len) : Vec3{1, 0, 0};
        const Vec3 targets[] = {source, source + Vec3{0, 1.0f, 0}, source + side * 1.2f, source - side * 1.2f};
        const CollisionWorld* moving = world->objects().moving_meshes();
        float total = 0.0f;
        for (const Vec3& target : targets) {
            const Vec3 to = target - normalised(target - from) * 0.75f;
            std::size_t walls = world->collision().ray_hits(from, to, pick::kIgnoreGhost).size();
            if (moving && moving->ray(from, to, pick::kIgnoreGhost)) ++walls;
            if (walls == 0 && &target == &targets[0]) return 0.0f;  // in plain sight
            total += walls == 0 ? 0.0f : walls == 1 ? 0.5f : walls == 2 ? 0.85f : 1.0f;
        }
        // Something in the way inside one room (a crate, a parapet, a pillar) only takes the edge off.
        const int room = world->rooms().find(from, world->collision());
        const bool same_room = room != RoomMap::kNone && room == world->rooms().find(source, world->collision());
        return std::min(total / float(std::size(targets)), same_room ? 0.3f : 1.0f);
    }

    void update_listener() {
        const Player& p = *world->player(0);
        if (std::exchange(occlusion_on, user_config.sound_occlusion) != user_config.sound_occlusion)
            audio->set_occlusion_query(occlusion_on ? audio::AudioSystem::OcclusionQuery(
                [this](const Vec3& from, const Vec3& source) { return sound_occlusion(from, source); }) : nullptr);
        audio::Listener listener;
        if (auto camera = mission_sys ? mission_sys->script_camera() : std::nullopt) {
            listener.position = camera->eye;
            listener.dir = camera->forward;
            listener.norm = normalised(cross(Vec3{0, 1, 0}, camera->forward));
        } else {
            const float c = std::cos(p.view_pitch());
            listener.position = p.eye();
            listener.dir = {std::sin(p.yaw) * c, std::sin(p.view_pitch()), std::cos(p.yaw) * c};
            listener.norm = {std::cos(p.yaw), 0.0f, -std::sin(p.yaw)};
        }
        audio->set_listener(listener);
        const bool under_water = listener.position[1] < p.water_level();
        // Sound_UpdateListeners (0x1dd4b8): the listener's cel gives the room value (its reverb
        // amount) and whether it is enclosed (the cel's flag, or a room value of 20 or more). Enclosed
        // halves every effect marked as an outdoor one, which is what quietens the rain indoors.
        int room = 0;
        bool indoors = false;
        if (const LightZone* cel = bank->find_cel(listener.position)) {
            room = cel->reverb;
            indoors = cel->enclosed || room >= 20;
        }
        audio->set_environment(under_water ? audio::AudioSystem::kUnderwaterRoom : room, indoors);
    }

    void play_footstep(const Vec3& pos) {
        const Vec3 to = pos - Vec3{0, 2.0f, 0};
        auto surface = world->collision().ray(pos, to, pick::kIgnoreGhost);
        if (const auto* moving = world->objects().moving_meshes()) {
            if (auto hit = moving->ray(pos, to, pick::kIgnoreGhost);
                hit && (!surface || hit->dist < surface->dist)) surface = hit;
        }
        if (!surface || surface->normal[1] <= 0.0f) return;
        const auto id = weapons->table().surface(surface->material & 0x3F).footstep_sound;
        if (id != 0 && id != 0xFFFF) audio->play_sfx(id, {.position = surface->point});
    }

    void audio_frame(const Vec3& previous_pos) {
        update_listener();
        constexpr std::uint32_t watch_laser_sfx = 18; // SFX_GADGET_WATCH_LASER_SHOOT
        const auto& beams = weapons->events().beams;
        const auto update_laser_sound = [&](bool mounted, std::uint32_t sound, audio::SfxHandle& handle) {
            const auto active = std::find_if(beams.begin(), beams.end(), [mounted](const auto& beam) {
                return beam.mounted == mounted;
            });
            if (active == beams.end()) {
                if (handle != 0) audio->stop_sfx(std::exchange(handle, 0));
            } else if (!audio->is_playing(handle)) {
                audio::PlayOptions options;
                if (mounted) options.position = active->from;
                handle = audio->play_sfx(sound, options);
            }
        };
        update_laser_sound(false, watch_laser_sfx, watch_laser_sound);
        update_laser_sound(true, 1307, mounted_laser_sound);
        for (const SoundEvent& e : weapons->events().sounds) {
            if (e.id == int(watch_laser_sfx)) continue; // owned by beam activity, not its animation cue
            // Sound_Alertness (0x1ddc48) hears every sound that has an alertness and does not loop, at
            // the sound's own position and radii. A player's own gun sound comes from his weapon's
            // animation script and plays at the gun: that one carries the shot's noise (65 for the
            // PP7, 0 for its silenced effect); the copy other players hear has none.
            const Player* owner = !e.positional && e.listener >= 0 ? world->player(e.listener) : nullptr;
            if (e.positional || owner) {
                if (const auto* def = archive->sfx_defaults(std::uint32_t(e.id));
                    def && def->alertness > 0.0f && !def->looping)
                    drones->emit_noise(owner ? owner->pos : e.position, def->alertness, def->inner_radius,
                                       def->outer_radius, e.exclude);
            }
            if (e.exclude == 0 || (e.listener >= 0 && e.listener != 0)) continue;
            audio::PlayOptions o;
            // A player's own weapon sounds come from his weapon's animation script, which plays them
            // at the gun (AnimProcessScriptCmds 0x1c2104, Sound_Play3D). Many are 3D effects: with no
            // position they were placed at the map's origin and faded out with distance from it.
            if (e.positional) o.position = e.position;
            else if (owner) o.position = owner->pos;
            audio->play_sfx(std::uint32_t(e.id), o);
        }
        weapons->events().sounds.clear();
        for (const SoundEvent& e : effects->take_blast_sounds()) {
            audio::PlayOptions o;
            if (e.positional) o.position = e.position;
            audio->play_sfx(std::uint32_t(e.id), o);
        }
        const Player& p = *world->player(0);
        if (p.enabled() && p.alive() && p.substate == SubState::Walk && p.ground_history != 0 && p.jump_state == 0) {
            const float moved = std::hypot(p.pos[0] - previous_pos[0], p.pos[2] - previous_pos[2]);
            step_distance += std::min(moved, std::hypot(p.velocity[0], p.velocity[2]));
            if (step_distance >= 1.65f) {
                step_distance -= 1.65f;
                play_footstep(p.pos);
            }
        } else {
            step_distance = 0.0f;
        }
        const int updates = static_cast<int>(timing.FRAME_RATE_MUL);
        for (int i = 0; i < updates; ++i) {
            music->update();
            audio->update();
        }
        if (!audio->device_open()) {
            std::array<std::int16_t, 3200> pcm{};
            audio->render(pcm.data(), std::min(pcm.size() / 2,
                std::size_t(audio->output_rate() / timing.FRAME_RATE_INT)));
        }
    }

    // --give ID debug equip: slot state is spawned lazily on the first tick and select
    // only adopts from Idle, so give once the state exists, then select once idle.
    void maybe_give() {
        if (launch.give < 0 || give_done) return;
        if (weapons->state(0) == nullptr) return;
        if (!give_given) {
            if (!weapons->owns(0, launch.give) && !weapons->give_weapon(0, launch.give, 999)) return;
            give_given = true;
        }
        if (weapons->anim_state(0) != WeaponAnim::Idle) return;
        weapons->select_weapon(0, launch.give);
        give_done = true;
        std::printf("mission: debug give weapon %d equipped\n", launch.give);
    }

    std::uint16_t action_button() {
        const auto button = ui::action_button(kActUse, world->settings(0).controller_style);
        return button != 0 ? button : std::uint16_t(kPadCross);
    }

    // Debug: lethal damage to the NPC nearest the crosshair, or to every NPC within 40 m.
    void debug_kill(bool everyone) {
        if (!drones || !world->player(0)) return;
        const Player& player = *world->player(0);
        const Vec3 eye = player.eye(), aim = player.view_direction();
        int best = -1;
        float best_angle = 0.2f;   // radians off the crosshair
        std::vector<int> victims;
        for (const auto& d : drones->drones()) {
            if (!d->alive() || d->hidden) continue;
            const Vec3 to = d->pos - eye;
            const float distance = length(to);
            if (distance < 1e-3f) continue;
            if (everyone) {
                if (distance < 40.0f) victims.push_back(d->id);
                continue;
            }
            const float angle = std::acos(std::clamp(dot(to, aim) / distance, -1.0f, 1.0f));
            if (distance < 80.0f && angle < best_angle) {
                best_angle = angle;
                best = d->id;
            }
        }
        if (best >= 0) victims.push_back(best);
        for (const int id : victims) {
            drone::DroneHit hit;
            hit.damage = 100000.0f;
            hit.attacker = 0;
            hit.direction = aim;
            for (const auto& d : drones->drones())
                if (d->id == id) hit.point = d->pos;
            drones->hurt_drone(id, hit);
        }
    }

    // World points for the F9 overlay.
    std::vector<DebugMarker> collect_debug_markers() const {
        using Shape = DebugMarker::Shape;
        std::vector<DebugMarker> out;
        char text[96];
        // Lights baked into the map (block 0x26): they light characters and add surface detail.
        for (const MapLight& l : bank->lights()) {
            const float peak = std::max({l.color[0], l.color[1], l.color[2], 1e-3f});
            const Vec3 tint{l.color[0] / peak, l.color[1] / peak, l.color[2] / peak};
            std::snprintf(text, sizeof(text), "LIGHT r%.1f  %.2f %.2f %.2f", l.radius, l.color[0], l.color[1], l.color[2]);
            const Vec3 color{marker::kMapLight[0] * (0.4f + 0.6f * tint[0]), marker::kMapLight[1] * (0.4f + 0.6f * tint[1]),
                             marker::kMapLight[2] + (1.0f - marker::kMapLight[2]) * tint[2] * 0.6f};
            out.push_back({l.position, 0.2f, color, Shape::Cross, 0, text});
        }
        // Lights alive this frame: muzzle flashes, explosions, script lights. Drawn at their reach.
        for (const WorldLight& l : effects->world_lights()) {
            std::snprintf(text, sizeof(text), "LIVE LIGHT r%.1f", l.radius);
            out.push_back({l.position, l.radius, marker::kLiveLight, Shape::Sphere, 0, text});
        }
        for (const SpawnPoint& spawn : find_spawn_points(*level)) {
            if (spawn.kind != SpawnPoint::Kind::SinglePlayer) continue;
            std::snprintf(text, sizeof(text), "START %s  type %u", spawn.model.c_str(), unsigned(spawn.start_type));
            out.push_back({spawn.position, 1.0f, marker::kStart, Shape::Post, spawn.yaw, text});
        }
        if (spsys) {
            const auto& placed = spsys->level();
            for (const auto& npc : placed.npcs) {
                const bool present = placed.placed_at(npc, spsys->config().difficulty);
                std::snprintf(text, sizeof(text), "NPC #%u skin %08X%s%s", unsigned(npc.static_index), unsigned(npc.spec.skin),
                              npc.group() ? "  grp " : "", npc.group() ? std::to_string(npc.group()).c_str() : "");
                std::string label = text;
                if (npc.spec.start_channel) label += "  wait CH " + std::to_string(npc.spec.start_channel);
                if (!present) label += "  (harder only)";
                out.push_back({npc.spec.pos, 1.0f, present ? marker::kNpc : marker::kNpc * 0.5f, Shape::Post, npc.spec.yaw,
                               std::move(label)});
            }
            for (const auto& spawner : placed.spawners) {
                std::snprintf(text, sizeof(text), "SPAWNER grp %u  mode %u  max %u  on CH %u", unsigned(spawner.group),
                              unsigned(spawner.mode), unsigned(spawner.max_alive), unsigned(spawner.activate_channel));
                out.push_back({spawner.pos, 1.0f, marker::kSpawner, Shape::Post, spawner.yaw, text});
            }
        }
        // Live NPCs: what they are doing right now.
        if (drones) {
            for (const auto& d : drones->drones()) {
                if (!d->alive() || d->hidden) continue;
                std::string_view name = sp::st::state_name(d->state());
                if (name.empty()) name = drone::state_name(d->state());
                std::snprintf(text, sizeof(text), "%.*s (%02X)  hp %.0f  wpn %d", int(name.size()), name.data(),
                              unsigned(d->state()), d->health, d->weapon);
                out.push_back({d->pos + Vec3{0, 0.95f, 0}, 0.08f, marker::kNpc, Shape::Cross, 0, text});
            }
        }
        if (mission_sys) {
            static constexpr const char* kKinds[] = {"WEAPON", "AMMO", "KEY", "ARMOUR", "OBJECTIVE", "HEALTH", "007 TOKEN"};
            for (const auto& p : mission_sys->objects().pickup_info()) {
                const char* kind = p.kind < std::size(kKinds) ? kKinds[p.kind] : "PICKUP";
                std::string label = p.dropped ? "DROPPED" : kind;
                if (p.kind <= 1 && p.arg0 > 0 && p.arg0 < WeaponTable::kWeaponCount) {
                    const auto name = ctx.assets.strings.label(weapons->table().weapon(int(p.arg0)).name_label);
                    label += name.empty() ? " #" + std::to_string(p.arg0) : " " + std::string(name);
                    label += " x" + std::to_string(p.arg1);
                }
                if (p.taken) label += " (taken)";
                out.push_back({p.position, 0.3f, p.taken ? marker::kPickup * 0.45f : marker::kPickup, Shape::Sphere, 0,
                               std::move(label)});
            }
        }
        return out;
    }

    bool tick_world(PadState pad) {
        if (mission_won) pad = compensate_sticks(PadState{});
        bool skipped = false;
        const auto* scene = mission_sys ? mission_sys->skippable_cutscene() : nullptr;
        const auto button = action_button();
        const bool action = (pad.buttons & button) != 0;
        const bool action_edge = action && !previous_action;
        if (!action) swallow_action = false;
        if (skip_prompt_scene != scene || skip_prompt_time <= 0) {
            skip_prompt_scene = nullptr;
            skip_prompt_time = 0;
        }
        if (scene && action_edge) {
            swallow_action = true;
            if (skip_prompt_scene == scene) {
                mission_sys->skip_cutscene(*world, timing);
                skipped = true;
                skip_prompt_scene = nullptr;
                skip_prompt_time = 0;
            } else {
                skip_prompt_scene = scene;
                skip_prompt_time = 180;
            }
        }
        previous_action = action;
        if (scene || swallow_action) pad.buttons &= ~button;
        if (skip_prompt_scene) skip_prompt_time -= timing.mul();
        if (mission_sys && mission_sys->objects().security_feed()) {
            auto& objects = mission_sys->objects();
            if (scene || !world->player(0)->alive()) objects.close_security_feed();
            else if (action_edge) {
                objects.advance_security_feed();
                swallow_action = true;
            }
            pad = compensate_sticks(PadState{});
        }
        PadInputs pads{};
        pads[0] = pad;
        // Publish movers before player collision. Player_Activate handles Action during the world tick.
        update_listener();
        const auto previous_weapon_events = std::exchange(weapons->events(), {});
        if (mission_sys) mission_sys->pre_tick(*world, {}, timing, &previous_weapon_events);
        if (drone_renderer && drones) drone_renderer->capture_previous(*drones);
        if (weapons) previous_viewmodel = weapons->viewmodel(0);
        const Vec3 previous_pos = world->player(0)->pos;
        if (user_config.sp_debug_kill_tick >= 0 && debug_tick++ == user_config.sp_debug_kill_tick) debug_kill(true);
        world->tick(pads, timing);
        if (mission_sys) {
            const auto collected = mission_sys->objects().take_bond_pickups();
            for (unsigned i = 0; i < collected; ++i) plr_.log_bond();
            bond_popup |= collected != 0;
            if (mission_sys->state() == MissionSystem::State::Playing) {
                // Trigger_Calc awards Bond Moves from the authored switch channels.
                for (unsigned ch = PlrStats::kFirstBondMoveChannel; ch <= PlrStats::kLastBondMoveChannel; ++ch)
                    if (mission_sys->channel(std::uint16_t(ch))) bond_popup |= plr_.log_bond_move(ch);
            }
        }
        if (weather)
            weather->update(world->player(0)->eye(), timing.FRAME_RATE_MUL, timing.REC_FRAME_RATE,
                            [this](int ch) { return spsys->channels.on(ch); });
        if (!mission_won) {
            ++play_frames;
            feed_stats();
        }
        poll_mission();
        // Enhanced bullet impacts (not in the original) follow the setting as it changes.
        {
            const Texture* art = nullptr;
            if (user_config.impact_effects)
                if (const ui::ArtSprite* sheet = ui::art_sprite("impacts", "atlas")) art = ctx.assets.sprites.find(sheet->hash);
            effects->set_impact_art(art);
        }
        effects->consume(weapons->events());
        effects->tick(timing.FRAME_RATE_MUL, weapons->projectiles());
        if (mission_sys) {
            for (const std::size_t pane : mission_sys->objects().take_shattered())
                glass_shards.shatter(*level, level->placements()[pane], world->player(0)->eye());
            for (const auto& piece : mission_sys->objects().take_break_debris())
                effects->surface_debris(piece.point, piece.normal, piece.surface);
        }
        glass_shards.tick(float(timing.REC_FRAME_RATE));
        if (drones) effects->track_drone_shots(*drones);
        audio_frame(previous_pos);
        maybe_give();
        // End of mission: the state machine settles on Done (success shows results, failure the
        // end-mission page); without a mission entry the legacy death/fail signals end it.
        if (mission_sys) {
            if (mission_sys->state() == MissionSystem::State::Succeeded) mission_won = true;
            if (mission_sys->state() == MissionSystem::State::Done) ++death_frames;
        } else if (!world->player(0)->alive() || spsys->mission_fail_reason != 0) {
            ++death_frames;
        }
        update_hud();
        return skipped;
    }

    void update_hud() {
        HudState hs;
        weapons->fill_hud(0, hs);
        const auto& player = *world->player(0);
        const bool dead = !player.alive();
        if (hud->enabled(HudPane::Blood) != dead) hud->enable(HudPane::Blood, dead);
        if (dead) hs.crosshair_enabled = false;
        const bool hanging = player.substate == SubState::Wire;
        hud->enable(HudPane::Air, player.substate == SubState::Swim || hanging);
        hs.air_visible = hanging || (player.water.meter_flags & 0x10) != 0;
        hs.air = player.water.air;
        hs.wire = player.wire_grip_used();
        hs.context_icon = player.icon_context();
        hs.controller_style = world->settings(0).controller_style;
        hs.bond_moment = std::exchange(bond_popup, false);
        if (mission_sys) {
            hs.mission_fail_label = mission_sys->fail_label();
            hs.night_mode = std::uint16_t(mission_sys->vision_mode());
            hs.night_frames = mission_sys->vision_charge();
            if (level_id == 0x0700001b) {
                hs.space_lamps = mission_sys->space_lamps();
                for (std::size_t ch = 0; ch < hs.space_switches.size(); ++ch)
                    hs.space_switches[ch] = mission_sys->channel(std::uint16_t(ch));
            }
        }
        hud->enable(HudPane::Space, level_id == 0x0700001b);
        hud->enable(HudPane::NightSight, hs.night_mode == 1);
        hud->enable(HudPane::XRay, hs.night_mode == 2);
        if (const auto* missile = player.alive() && player.enabled() ? weapons->guided_projectile(0) : nullptr) {
            hs.redeemer_flying = true;
            hs.redeemer_charge = missile->travelled / weapons->table().weapon(missile->weapon).range;
            hs.crosshair_enabled = false;
        }
        hud->enable(HudPane::Redeemer, hs.redeemer_flying);
        const bool third_person = !(mission_sys && mission_sys->script_camera()) &&
                                  (player.substate == SubState::Creep || player.on_wire());
        if (third_person) hs.cam_mode = 1;
        const bool hide_ammo = third_person || player.substate == SubState::Gun;
        if (hud->enabled(HudPane::Ammo) == hide_ammo) hud->enable(HudPane::Ammo, !hide_ammo);
        hud->update(hs);
    }

    // PlrStat counter feed (Log* mirrors): trigger pulls from the muzzle edge, hits and
    // scenery from the local player's impacts, kills from drone deaths, elapsed from frames.
    // Detections, disabled/surrender detail and health have no observable source
    // yet and stay 0 (documented in plr_stats.hpp).
    void feed_stats() {
        for (int slot : weapons->events().player_shots)
            if (slot == 0) plr_.log_shot_fired();
        for (const ImpactEvent& e : weapons->events().impacts) {
            if (e.shooter != 0) continue;
            const auto& weapon = weapons->table().weapon(e.weapon);
            if ((weapon.flags2 & wf2::kLaserBeam) != 0 || (weapon.flags3 & wf3::kGrapple) != 0 ||
                weapon.base == 1) continue;
            if (e.on_body || (mission_sys && mission_sys->hit_copter_hull(e))) plr_.log_shot_hit_enemy();
        }
        const std::uint64_t deaths = spsys->stats.deaths;
        while (prev_deaths_ < deaths) {
            plr_.log_kill();
            ++prev_deaths_;
        }
        plr_.set_elapsed_100ths(std::uint32_t(play_frames * 100u / unsigned(timing.FRAME_RATE_INT)));
    }
    CharacterInstance* sample_actor(const CutscenePlayer::ActorPose& pose) {
        auto& actor = script_characters[{pose.skin, pose.script}];
        if (!actor) {
            const SkinDef* skin = bank->skin(pose.skin);
            if (!skin) return nullptr;
            auto model = std::make_unique<CharacterInstance>(*bank, *skin);
            if (!model->play_cutscene(pose.script)) return nullptr;
            actor = std::move(model);
        }
        actor->extract_root_motion(pose.transform != identity());
        actor->set_frame(pose.frame);
        return actor.get();
    }

    CharacterLighting character_lighting(const Vec3& position) const {
        auto light = effects->lighting_at(position, 3.0f);
        if (const auto ambient = bank->ambient_at(position))
            light.tint = {float((*ambient)[0]) / 255.0f, float((*ambient)[1]) / 255.0f,
                          float((*ambient)[2]) / 255.0f};
        return light;
    }

    void play_mission_sound(const MissionSystem::Sound& s) {
        audio::PlayOptions options;
        if (s.positional) {
            options.position = s.pos;
            if (s.actor.skin != 0) {
                if (auto* actor = sample_actor(s.actor)) {
                    const Mat4 root = actor->bone_world(0);
                    options.position = transform_point(s.actor.transform, {root[12], root[13], root[14]});
                }
            }
        }
        if (s.script_instance == 0) {
            audio->play_sfx(s.id, options);
            return;
        }
        using Action = CutscenePlayer::SoundAction;
        const auto key = std::pair{s.script_instance, s.stream};
        const auto* def = archive->sfx_defaults(s.id);
        const bool looping = def && def->looping;
        if (s.action == Action::End) {
            if (auto it = script_sounds.find(key); it != script_sounds.end()) {
                if (looping) audio->stop_sfx(it->second.handle);
                script_sounds.erase(it);
            }
            return;
        }
        if (s.action == Action::Start) {
            options.tag = next_script_sound_tag++;
            script_sounds[key] = {audio->play_sfx(s.id, options), options.tag};
            return;
        }
        if (auto it = script_sounds.find(key); it != script_sounds.end() && options.position) {
            auto& sound = it->second;
            if (sound.handle != 0) {
                audio->set_position(*options.position, {}, sound.tag, s.id);
            } else if (looping) {
                options.tag = sound.tag;
                sound.handle = audio->play_sfx(s.id, options);
            }
        }
    }

    void poll_mission() {
        if (!mission_sys) return;
        if (const auto code = mission_sys->objects().take_keypad_hint()) {
            std::string hint(ctx.assets.strings.label(0x02000014));
            if (const auto format = hint.find("%c%c%c%c"); format != std::string::npos) hint.replace(format, 8, *code);
            else hint = "Keycode " + *code;
            hud->add_message({HudMsgType::Info, 0xFFFFFFFF, std::move(hint), 180});
        }
        if (auto smoke = mission_sys->take_copter_smoke()) effects->emit_aircraft_smoke(*smoke);
        for (const auto& spawn : mission_sys->take_spawns()) spsys->spawn_scripted(spawn.pos, spawn.args);
        for (const MissionSystem::Sound& s : mission_sys->take_sounds()) play_mission_sound(s);
        for (const MissionSystem::Text& t : mission_sys->take_texts()) {
            HudMsgType type = HudMsgType::Info;
            if (t.type == 2) type = HudMsgType::Objective;
            else if (t.type == 3) type = HudMsgType::Mission;
            else if (t.type == 4) type = HudMsgType::Subtitle;
            else if (t.type == SpObjects::kPickupTextType) {
                const auto& strings = ctx.assets.strings;
                std::string message(strings.label(t.label));
                if (const auto name = message.find("%s"); name != std::string::npos)
                    message.replace(name, 2, strings.label(t.arg_label));
                if (const auto count = message.find("%d"); count != std::string::npos)
                    message.replace(count, 2, std::to_string(t.count));
                hud->add_message(HudMessage{HudMsgType::Pickup, 0xFFFFFFFF, std::move(message), t.frames});
                continue;
            }
            hud->add_message(HudMessage{type, t.label, {}, t.frames});
        }
        for (const MissionSystem::Music& m : mission_sys->take_music()) music->event(std::uint32_t(m.event), m.value);
        // Coder spawns (Bots): zeroed-DIVars default drones at the event feet (DMODE 0, Idle).
        // Log lines match DroneCli::drain_coder_spawns for cross-tool greppability.
        for (const MissionSystem::Spawn& s : mission_sys->take_spawns()) {
            std::printf("mission spawn: %.1f,%.1f,%.1f\n", s.pos[0], s.pos[1], s.pos[2]);
            if (drone::Drone* d = spsys->spawn_scripted({s.pos[0], s.pos[1], s.pos[2]}, s.args))
                std::printf("sp coder spawn: drone %d\n", d->id);
        }
    }

    void draw_frame(const Camera& cam, float interpolation) {
        int width = 0, height = 0;
        window.begin_frame(width, height);
        // The selected game viewport is full-window Hor+ unless 4:3 pillarboxing is enabled;
        // all 3D (including the viewmodel) uses this aspect.
        const GameView gv = game_view(config, width, height);
        const int gl_y = height - gv.y - gv.h;
        const float aspect = gv.aspect;
        Camera wc = cam;
        wc.fovy = kViewFovY / std::max(1.0f, weapons->zoom(0));
        const Player& player = *world->player(0);
        const auto cutscene = mission_sys && player.alive() ? mission_sys->script_camera() : std::nullopt;
        const auto feed = mission_sys && player.alive() && !cutscene ? mission_sys->objects().security_feed() : std::nullopt;
        const auto mounted_gun = mission_sys ? mission_sys->objects().mounted_gun_view() : std::nullopt;
        const auto* missile = !cutscene && !feed && player.alive() && player.enabled() ? weapons->guided_projectile(0) : nullptr;
        const bool wall_hug = !cutscene && !feed && player.substate == SubState::Creep;
        const bool hanging = !cutscene && !feed && player.on_wire();
        if (cutscene) {
            const Vec3& f = cutscene->forward;
            wc = camera_for_eye_yaw_pitch(cutscene->eye, std::atan2(f[0], f[2]),
                                          std::asin(std::clamp(f[1], -1.0f, 1.0f)));
            wc.fovy = cutscene->fov;
            if (level_id == 0x0700004a) wc.right_override = cutscene->right;
        } else if (mounted_gun) {
            wc = camera_for_eye_yaw_pitch(mounted_gun->eye, mounted_gun->yaw, mounted_gun->pitch);
            wc.fovy = kViewFovY * .5f;
        } else if (missile) {
            const Vec3& f = missile->dir;
            const auto eye = missile->previous_pos + (missile->pos - missile->previous_pos) * interpolation;
            wc = camera_for_eye_yaw_pitch(eye, std::atan2(f[0], f[2]), std::asin(std::clamp(f[1], -1.0f, 1.0f)));
            wc.fovy = kViewFovY;
        } else if (feed) {
            const auto& f = feed->forward;
            wc = camera_for_eye_yaw_pitch(feed->eye, std::atan2(f[0], f[2]),
                                          std::asin(std::clamp(f[1], -1.0f, 1.0f)));
            wc.fovy = kViewFovY;
        } else if (wall_hug) {
            const Vec3 target = player.pos + Vec3{0, 0.25f, 0};
            const Vec3 facing{std::sin(player.yaw), 0, std::cos(player.yaw)};
            Vec3 eye = target + facing * 5.6f + Vec3{facing[2] * 2.2f, -3.25f, -facing[0] * 2.2f};
            if (const auto hit = world->collision().ray(target, eye, pick::kIgnoreGhost))
                eye = target + (hit->point - target) * 0.9f;
            const Vec3 direction = target - eye;
            wc = camera_for_eye_yaw_pitch(eye, std::atan2(direction[0], direction[2]),
                                          std::atan2(direction[1], std::hypot(direction[0], direction[2])));
            wc.fovy = kViewFovY;
        }
        glDisable(GL_SCISSOR_TEST);
        glViewport(0, 0, width, height);
        glClearColor(0, 0, 0, 1);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        renderer->options.hdr = bool(postfx);
        renderer->options.surface_detail = postfx && user_config.surface_detail;
        {
            auto lights = postfx && user_config.dynamic_lights ? effects->world_lights() : std::vector<WorldLight>{};
            // Tuning aid: NIGHTFIRE_TEST_LIGHT=<radius> holds a muzzle-flash-coloured light just ahead of the camera.
            if (const char* test = std::getenv("NIGHTFIRE_TEST_LIGHT"); test && postfx)
                lights.push_back({wc.eye + wc.forward() * 1.0f, float(std::atof(test)), {1.2f, 1.0f, 0.6f}});  // = a muzzle flash at world_lights' intensity
            renderer->set_lights(std::move(lights));
        }
        if (postfx) {
            postfx->settings.ambient_occlusion = user_config.ambient_occlusion;
            postfx->settings.fxaa = user_config.fxaa;
            gl::set_alpha_to_coverage(window.msaa_samples() > 0);
            gl::set_enhanced_pass(true);
            postfx->begin(width, height);
        }
        glEnable(GL_SCISSOR_TEST);
        glViewport(gv.x, gl_y, gv.w, gv.h);
        glScissor(gv.x, gl_y, gv.w, gv.h);
        const auto clear = renderer->clear_color();
        glClearColor(clear[0], clear[1], clear[2], 1);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        if (mission_sys) {
            const int room = (cutscene || feed || wall_hug || hanging || missile || mounted_gun) ? RoomMap::kNone : player.water.room;
            auto hidden = world->rooms().hidden_geometry(world->collision(), wc.eye,
                                                         renderer->view_projection(wc, aspect), room);
            const auto& objects = mission_sys->hides();
            hidden.insert(hidden.end(), objects.begin(), objects.end());
            renderer->set_hidden_placements(std::move(hidden));
        }
        const Mat4 world_projection = renderer->view_projection(wc, aspect);
        const Vec3 view_right = wc.right(), view_up = cross(view_right, wc.forward());
        renderer->draw(wc, aspect, false);
        // World only: low-poly characters facet under depth-derived AO, so they are drawn after it.
        if (postfx) {
            // Characters are drawn after the AO pass; two spheres each (feet, torso) shade the ground under them.
            std::vector<std::array<float, 4>> occluders;
            const Mat4 view = wc.view();
            const auto stand_in = [&](const Vec3& feet) {
                if (length(feet - wc.eye) > 40.0f || occluders.size() + 2 > PostFx::kMaxOccluders) return;
                for (const auto& [height, radius] : {std::pair{0.24f, 0.30f}, std::pair{0.95f, 0.46f}}) {
                    const Vec3 p = transform_point(view, feet + Vec3{0, height, 0});
                    occluders.push_back({p[0], p[1], p[2], radius});
                }
            };
            if (drone_renderer && drones)
                for (const auto& dp : drones->drones()) {
                    if (!dp->character || dp->hidden) continue;
                    const auto pose = drone_renderer->interpolated_pose(*dp, interpolation);
                    stand_in(pose.origin - Vec3{0, dp->stand_height, 0});
                }
            postfx->ambient_occlusion({gv.x, gl_y, gv.w, gv.h}, wc.fovy, renderer->near_plane(), renderer->far_plane(),
                                      occluders);
        }
        if (weather && weather->active()) weather->draw(wc, world_projection);
        if (drone_renderer && drones)
            drone_renderer->draw(wc, world_projection, *drones, interpolation,
                                 [this](const Vec3& root) { return character_lighting(root); });
        auto object_draws = effects->take_blast_draws(interpolation);
        const auto rockets = effects->projectile_draws(weapons->projectiles(), interpolation, missile);
        object_draws.insert(object_draws.end(), rockets.begin(), rockets.end());
        if (mission_sys) {
            for (const auto& draw : mission_sys->draws()) {
                if (!mission_sys->object_visible(draw)) continue;
                const auto& placement = level->placements()[draw.placement];
                object_draws.push_back({placement.chunk, draw.model == SIZE_MAX ? placement.model : draw.model,
                                        draw.transform, draw.tint});
            }
            for (const auto& model : mission_sys->script_models())
                object_draws.push_back({model.chunk, model.model, model.transform});
            for (const auto& pose : mission_sys->script_actors()) {
                auto* actor = sample_actor(pose);
                if (!actor) continue;
                const Mat4 root = actor->bone_world(0);
                const Vec3 position = transform_point(pose.transform, {root[12], root[13], root[14]});
                // AnimObjectDraw binds the weapon row's third-person model at its grip datum.
                std::optional<drone::weap::HeldWeapon> held;
                if (pose.weapon != 0 && pose.weapon < WeaponTable::kWeaponCount)
                    held = drone::weap::weapon_pose(*actor, *bank, weapons->table().weapon(pose.weapon));
                chars->draw_projected(world_projection, view_right, view_up, actor->skin(), actor->palette(),
                                      pose.transform, 0, actor->facial(), character_lighting(position), 0,
                                      held ? held->model_hash : 0u, held ? held->transform : Mat4{});
            }
        }
        renderer->draw_objects(wc, aspect, object_draws);
        if (wall_hug || hanging) {
            if (const auto* actor = player.rope_character()) {
                const float s = std::sin(player.yaw), c = std::cos(player.yaw);
                const Mat4 transform{c, 0, -s, 0, 0, 1, 0, 0, s, 0, c, 0,
                                     player.pos[0], player.pos[1], player.pos[2], 1};
                chars->draw_projected(world_projection, view_right, view_up, actor->skin(), actor->palette(),
                                      transform, 0, actor->facial(), character_lighting(player.pos));
            }
        }
        effects->draw(wc, aspect, *chars, weapons->projectiles(), interpolation);
        glass_shards.draw(renderer->view_projection(wc, aspect));
        glClear(GL_DEPTH_BUFFER_BIT);
        ViewModel vm = weapons->viewmodel(0);
        if (vm.visible && previous_viewmodel.visible && vm.weapon == previous_viewmodel.weapon) {
            vm.offset = previous_viewmodel.offset + (vm.offset - previous_viewmodel.offset) * interpolation;
            vm.zoom = previous_viewmodel.zoom + (vm.zoom - previous_viewmodel.zoom) * interpolation;
            vm.muzzle_flash =
                previous_viewmodel.muzzle_flash + (vm.muzzle_flash - previous_viewmodel.muzzle_flash) * interpolation;
        }
        if (!cutscene && !feed && !missile && !wall_hug && !hanging && !mounted_gun && vm.visible && vm.skin && vm.anim) {
            const auto& def = weapons->table().weapon(vm.weapon);
            const Vec3 muzzle = weapon_view->draw(wc, aspect, vm, def, effects->lighting_at(wc.eye, 2.0f),
                                                  &world->collision());
            if (vm.muzzle_flash > 0.0f && muzzle != Vec3{}) effects->muzzle_flash(muzzle, def, 0);
        }
        if (user_config.sp_debug_collision && drones)
            debug_overlay.draw_collision(*drones, renderer->view_projection(wc, aspect));
        if (user_config.sp_debug_markers) {
            const auto markers = collect_debug_markers();
            debug_overlay.draw_markers(markers, renderer->view_projection(wc, aspect), wc.eye);
        }
        gl::set_alpha_to_coverage(false);
        gl::set_enhanced_pass(false);
        if (postfx) postfx->end({gv.x, gl_y, gv.w, gv.h});
        glEnable(GL_DEPTH_TEST);
        glDisable(GL_BLEND);
        // HUD overlay (the ui canvas letterboxes over the 3D frame; no clear).
        ui.begin(width, height, false);
        ui::select_prompts(0, InputContext::OnFoot);
        if (cutscene) {
            const float edge = (ui.canvas_width() - ui::kScreenW) * -0.5f;
            constexpr float bar = 64.0f;
            ui.fill({edge, 0, ui.canvas_width(), bar}, {0, 0, 0, 255});
            ui.fill({edge, ui::kScreenH - bar, ui.canvas_width(), bar}, {0, 0, 0, 255});
            ui.set_blend(ui::Blend::Additive); // Script_SpriteStart sets GS blend flag 0x100
            for (const auto& sprite : mission_sys->script_sprites()) {
                const auto [width, height] = ui.texture_size(sprite.hash);
                if (width == 0 || height == 0) continue;
                const bool flip_x = (sprite.flags & 2) != 0;
                const bool flip_y = (sprite.flags & 4) != 0;
                constexpr float y_scale = ui::kScreenH / 480.0f;
                ui.draw(sprite.hash, {float(sprite.x), sprite.y * y_scale, float(sprite.w), sprite.h * y_scale},
                        {flip_x ? float(width) : 0.0f, flip_y ? float(height) : 0.0f,
                         float(width) * (flip_x ? -1 : 1), float(height) * (flip_y ? -1 : 1)},
                        {0x80, 0x80, 0x80, 0x80});
            }
            ui.set_blend(ui::Blend::Alpha);
            hud->draw_subtitle(ui, text);
        } else if (feed) {
            constexpr ui::Color red{192, 38, 36, 164};
            constexpr float left = 144, right = ui::kScreenW - left;
            constexpr float top = 72, bottom = ui::kScreenH - top;
            for (const float y : {top, bottom - 2}) {
                ui.fill({left, y, 43, 2}, red);
                ui.fill({right - 43, y, 43, 2}, red);
            }
            for (const float x : {left, right - 2}) {
                ui.fill({x, top, 2, 34}, red);
                ui.fill({x, bottom - 34, 2, 34}, red);
            }
            const auto count = std::to_string(feed->number) + " / " + std::to_string(feed->count);
            text.draw(right, bottom + 24, "REC " + count,
                      ui::TextStyle{.font = 2, .drop_shadow = true, .align = ui::Align::Right});
            const char glyph = ui::prompt_key(action_button());
            const std::string action = glyph ? std::string("~") + glyph : "Action";
            text.draw(ui::kScreenW * .5f, ui::kScreenH - 30,
                      action + (feed->number < feed->count ? "  Next camera" : "  Exit camera"),
                      ui::TextStyle{.font = 2, .drop_shadow = true, .align = ui::Align::Center});
        } else {
            hud->draw(ui, text);
            if (mission_sys && player.alive() && player.enabled()) {
                const auto probe = player.activation_probe();
                if (mission_sys->objects().can_open_load_door(probe.center, probe.radius)) {
                    ui.fill({24, 113, ui::kScreenW - 48, 24}, {24, 12, 8, 120});
                    text.draw(ui::kScreenW * .5f, 128, ctx.assets.strings.label(0x02000009),
                              ui::TextStyle{.font = 3, .drop_shadow = true, .align = ui::Align::Center});
                } else if (mission_sys->can_fold_ronin(probe.center, probe.radius, player.pos)) {
                    const char glyph = ui::prompt_key(action_button());
                    const std::string action = glyph ? std::string("~") + glyph : "Action";
                    text.draw(ui::kScreenW * .5f, ui::kScreenH * .76f, "Press " + action + " to fold Ronin",
                              ui::TextStyle{.font = 2, .drop_shadow = true, .align = ui::Align::Center});
                }
            }
            if (mounted_gun) {
                const float x = ui::kScreenW * .9375f, y = ui::kScreenH * .66f;
                const float height = ui::kScreenH * .22f, used = height * mounted_gun->heat;
                ui.fill({x, y, 14, height}, {42, 13, 13, 72});
                ui.fill({x, y + height - used, 14, used}, {176, 40, 34, 104});
                ui.fill({x, y + height - used, 4, used}, {212, 53, 45, 110});
            }
            if (const auto code = mission_sys ? mission_sys->objects().decryptor_display() : std::string{}; !code.empty())
                text.draw(ui::kScreenW * .5f, ui::kScreenH * .5f + 28, code,
                          ui::TextStyle{.font = 3, .drop_shadow = true, .align = ui::Align::Center});
        }
        // Cutscene fade overlay (MissionSystem::fade 0..1 black).
        if (mission_sys && mission_sys->fade() > 0.001f) {
            const auto a = std::uint8_t(std::clamp(mission_sys->fade(), 0.0f, 1.0f) * 128.0f);
            ui.fill({0, 0, ui::kScreenW, ui::kScreenH}, {0x00, 0x00, 0x00, a});
        }
        if (skip_prompt_time > 0 && skip_prompt_scene && mission_sys->skippable_cutscene() == skip_prompt_scene) {
            const char glyph = ui::prompt_key(action_button());
            const std::string action = glyph ? std::string("~") + glyph : "Action";
            text.draw((ui.canvas_width() + ui::kScreenW) * .5f - 20, ui::kScreenH - 24,
                      "Press " + action + " again to skip",
                      ui::TextStyle{.font = 2, .drop_shadow = true, .align = ui::Align::Right});
        }
        if (user_config.sp_debug_collision) SpDebugOverlay::draw_collision_legend(ui, text);
        if (user_config.sp_debug_markers) {
            debug_overlay.draw_marker_labels(ui, text);
            SpDebugOverlay::draw_marker_legend(ui, text, user_config.sp_debug_collision);
        }
        if (user_config.sp_debug_mission)
            SpDebugOverlay::draw_mission(ui, text, ctx.assets.strings, level_id, mission_sys, world->player(0));
        ui.end();
        glDisable(GL_BLEND);
        glEnable(GL_DEPTH_TEST);
    }

    // Pause / end-mission menu on the shared window. Returns Resume (false) or the session exit.
    std::optional<SpResult> run_menu(std::optional<std::uint32_t> page) {
        if (!has_level_menu) return std::nullopt;
        if (watch_laser_sound != 0) audio->stop_sfx(std::exchange(watch_laser_sound, 0));
        if (mounted_laser_sound != 0) audio->stop_sfx(std::exchange(mounted_laser_sound, 0));
        Frontend menu(ctx.assets, level_menu, &ctx.mp_data, &ctx.sp_data);
        PauseInfo info;
        if (mission_sys) {
            for (const MissionSystem::ObjectiveInfo& o : mission_sys->objectives()) {
                PauseObjective po;
                po.label = o.def.label;
                po.complete = o.state == ObjectiveState::Done || o.state == ObjectiveState::DoneShown;
                info.objectives.push_back(po);
            }
        }
        menu.set_pause_info(info);
        // The CONTROLS tab edits the player's controller style and Y-axis inversion: write them back however the
        // menu closes, into the game and the saved settings.
        menu.player_options().controller_style = world->settings(0).controller_style;
        menu.player_options().invert_y = world->settings(0).invert_look;
        menu.open(FrontendMode::Pause, page);
        struct KeepOptions {
            Impl& s;
            Frontend& menu;
            ~KeepOptions() {
                const PlayerOptions& o = menu.player_options();
                PlayerSettings& ps = s.world->settings(0);
                if (ps.controller_style == o.controller_style && ps.invert_look == o.invert_y) return;
                ps.controller_style = std::clamp(o.controller_style, 0, 7);
                ps.invert_look = o.invert_y;
                s.user_config.controller_style = s.config.controller_style = ps.controller_style;
                s.user_config.invert_y = s.config.invert_y = ps.invert_look;
                save_config(config_path(), s.user_config);
            }
        } keep{*this, menu};
        const bool keypad = page == kPageLockKeypad;
        const bool backdrop = !page || keypad;
        if (backdrop) {
            const Player& player = *world->player(0);
            draw_frame(camera_for_eye_yaw_pitch(player.shaken_eye(), player.view_yaw(), player.view_pitch()), 1.0f);
            int w, h;
            window.begin_frame(w, h);
            const GameView view = game_view(config, w, h);
            ui.capture_backdrop(view.x, h - view.y - view.h, view.w, view.h);
        }
        PadHistory hist;
        bool wait_release = true;
        bool checkpoints_open = false;
        int checkpoint_row = 0;
        const auto checkpoints = mission_checkpoints(mission_base);
        const bool checkpoints_available = !page && !checkpoints.empty();
        while (!menu.wants_close()) {
            SDL_Event e;
            while (SDL_PollEvent(&e)) {
                if (e.type == SDL_EVENT_QUIT) return SpResult{SpExit::QuitToMenu};
                if (e.type == SDL_EVENT_KEY_DOWN && !e.key.repeat && backdrop) {
                    if (e.key.key == SDLK_ESCAPE) {
                        if (!checkpoints_open) return std::nullopt;
                        checkpoints_open = false;
                        wait_release = true;
                    } else if (e.key.key == SDLK_F6 && checkpoints_available) {
                        checkpoints_open = !checkpoints_open;
                        wait_release = true;
                    }
                }
            }
            const PadState s = menu_pad(gamepad);
            if (wait_release) {
                if (s.buttons == 0) wait_release = false;
                hist.push({});
            } else {
                hist.push(s);
            }
            if (checkpoints_available && hist.pressed(kPadSelect)) checkpoints_open = !checkpoints_open;
            else if (checkpoints_open) {
                const int count = int(checkpoints.size());
                if (hist.pressed(kPadUp)) checkpoint_row = (checkpoint_row + count - 1) % count;
                if (hist.pressed(kPadDown)) checkpoint_row = (checkpoint_row + 1) % count;
                if (hist.pressed(kPadCircle)) checkpoints_open = false;
                if (hist.pressed(kPadCross)) {
                    SpResult result{SpExit::Restart};
                    result.checkpoint = checkpoints[checkpoint_row].key;
                    return result;
                }
            } else menu.update(hist);
            // C_NIS accept: play the requested level cutscene and resume into it.
            if (mission_sys) {
                if (const std::uint32_t nis = menu.take_nis_request()) {
                    mission_sys->play_nis(nis);
                    return std::nullopt;
                }
            }
            int w, h;
            window.begin_frame(w, h);
            ui.begin(w, h);
            if (backdrop) ui.draw_backdrop();
            ui::select_prompts(0, InputContext::Menu);
            menu.draw(ui, text);
            if (checkpoints_open) {
                const float x = (ui::kScreenW - 364) * .5f;
                const float panel_height = 129.0f + 32.0f * float(checkpoints.size());
                ui.fill({x, 88, 364, panel_height}, {14, 24, 31, 255});
                text.draw(x + 24, 126, "Debug Checkpoints", ui::TextStyle{.font = 3});
                for (int i = 0; i < int(checkpoints.size()); ++i) {
                    const float y = 169.0f + i * 32.0f;
                    if (i == checkpoint_row) ui.fill({x + 15, y - 19, 334, 28}, {42, 72, 86, 255});
                    text.draw(x + 24, y, checkpoints[i].name, ui::TextStyle{.font = 2});
                }
                text.draw(x + 24, 88 + panel_height - 25, "~A Launch     ~X Back", ui::TextStyle{.font = 2});
            } else if (checkpoints_available) {
                const ui::TextStyle style{.font = 2, .align = ui::Align::Center};
                constexpr std::string_view label = "F6 / ~T Debug Checkpoints";
                const float width = text.measure(label, style).width + 20;
                const float centre = ui::kScreenW * .5f;
                ui.fill({centre - width * .5f, ui::kScreenH - 39, width, 26}, {14, 24, 31, 255});
                text.draw(centre, ui::kScreenH - 20, label, style);
            }
            ui.end();
            window.swap();
            SDL_Delay(33);
        }
        if (keypad) {
            if (menu.keypad_entry().size() == 4)
                mission_sys->objects().submit_keypad(menu.keypad_entry());
            return std::nullopt;
        }
        const FrontendResult& r = menu.result();
        if (r.action == FrontendResult::Action::Resume) return std::nullopt;
        if (r.action == FrontendResult::Action::RestartMission) return SpResult{SpExit::Restart};
        // "Quit" on the pause menu or the mission-failed page goes back to the mission list.
        return SpResult{SpExit::MissionSelect};
    }

    std::optional<SpResult> continuation() const {
        if (!mission_sys || mission_sys->state() == MissionSystem::State::Failed ||
            !world->player(0)->alive() || mission_sys->pending_level() == 0) return std::nullopt;
        const auto next = mission_sys->pending_level();
        const auto rows = load_mission_data(ctx.action_elf);
        const auto current = std::find_if(rows.begin(), rows.end(), [&](const MissionEntry& e) { return e.level == level_id; });
        const auto target = std::find_if(rows.begin(), rows.end(), [&](const MissionEntry& e) { return e.level == next; });
        if (current == rows.end() || target == rows.end() || current->base != target->base || next == level_id)
            return std::nullopt;
        SpResult result{SpExit::NextMission, false, false, next, mission_sys->carried_inventory(),
                        mission_sys->exit_channel(), plr_.bond_count()};
        result.stats = plr_;
        result.play_frames = play_frames;
        result.carried_channels = mission_sys->channel_table();
        return result;
    }

    void draw_section_loading(const SectionLoadingCopy& copy) {
        int w, h;
        window.begin_frame(w, h);
        ui.begin(w, h);
        constexpr float center = ui::kScreenW * 0.5f;
        const auto dimensions = ui.texture_size(copy.artwork);
        const bool has_art = dimensions.first && dimensions.second;
        if (has_art)
            ui.draw(copy.artwork, {0, 0, ui::kScreenW, ui::kScreenH}, {0x80, 0x80, 0x80, 0x80});
        const ui::TextStyle heading{.font = 2, .color = 0x7d6d59ff, .drop_shadow = true, .align = ui::Align::Center};
        const ui::TextStyle body{.font = 2, .color = 0x7d6d59ff, .drop_shadow = true};
        const auto& strings = ctx.assets.strings;
        if (!has_art && !copy.title.empty()) text.draw(center, 244, copy.title, heading);
        text.draw(center, 323, strings.label(0x000003c1), heading);
        float y = 352;
        const auto draw_row = [&](std::uint32_t label, std::string_view value) {
            if (value.empty()) return;
            const std::string row = '\xba' + std::string(strings.label(label)) + "\xba " + std::string(value);
            y += text.draw(35, y, wrap_loading_text(row, text, body), body).height + 4.0f;
        };
        draw_row(0x02000054, copy.objective);
        draw_row(0x02000055, copy.hint);
        ui.end();
        window.swap();
    }

    bool fade_section(bool incoming, Uint64 start, SectionLoad& load) {
        const Player& player = *world->player(0);
        const Camera camera = camera_for_eye_yaw_pitch(player.shaken_eye(), player.view_yaw(), player.view_pitch());
        for (;;) {
            if (section_load_quit()) return false;
            const float progress = std::min(1.0f, float(SDL_GetTicksNS() - start) / float(kSectionFadeTime));
            draw_frame(camera, 1.0f);
            int w, h;
            window.begin_frame(w, h);
            ui.begin(w, h, false);
            const float width = ui.canvas_width();
            const auto alpha = std::uint8_t((incoming ? 1.0f - progress : progress) * 128.0f);
            ui.fill({(ui::kScreenW - width) * 0.5f, 0, width, ui::kScreenH}, {0, 0, 0, alpha});
            ui.end();
            window.swap();
            load.tick_audio();
            if (progress >= 1.0f) return true;
            SDL_Delay(8);
        }
    }

    bool begin_section_loading(SpResult& result) {
        audio->clear_map_sounds();
        audio->remove_sfx(0);
        audio->set_subtitle_callback({});
        auto load = std::make_shared<SectionLoad>();
        if (menu_audio) {
            if (!music->state().wait_for_end) music->event(audio::music_event::kLevelExit, 1);
            music->update();
            if (!music->state().wait_for_end) audio->play_sfx(0x1d4);
            load->archive = std::move(archive);
            load->audio = std::move(audio);
            load->music = std::move(music);
        } else {
            audio->stop_music();
        }
        if (!fade_section(false, load->started, *load)) return false;
        draw_section_loading(section_loading_copy(ctx, result.next_level));
        result.section_load = std::move(load);
        return true;
    }

    bool finish_section_loading() {
        const auto copy = section_loading_copy(ctx, level_id);
        auto load = std::move(launch.section_load);
        const auto until = load->started + kSectionLoadTime - kSectionFadeTime;
        while (SDL_GetTicksNS() < until) {
            if (section_load_quit()) return false;
            draw_section_loading(copy);
            load->tick_audio();
            SDL_Delay(8);
        }
        return fade_section(true, SDL_GetTicksNS(), *load);
    }

    void setup_results(Frontend& menu, bool persist) {
        configure_campaign_results(menu, ctx, user_config, mission_base != 0 ? mission_base : level_id,
                                   launch.difficulty, plr_, play_frames / unsigned(timing.FRAME_RATE_INT),
                                   score_tables_ok_ ? &score_tables_ : nullptr, persist);
    }

    // Headless results shot (the interactive run_results drove the same page with live input).
    void draw_results_shot(const std::string& path) {
        Frontend menu(ctx.assets, ctx.menu, &ctx.mp_data, &ctx.sp_data);
        setup_results(menu, false);
        draw_campaign_results(menu, window, ui, text, path);
    }

    SpResult run_results() {
        Frontend menu(ctx.assets, ctx.menu, &ctx.mp_data, &ctx.sp_data);
        setup_results(menu, true);
        audio->stop_music();
        audio->clear_map_sounds();
        audio->unload_all_banks();
        if (const auto movie = mission_outro(level_id)) {
            MovieScreen screen(window, ui, text, audio.get(), gamepad, ctx.gamedir);
            screen.play(movie);
        }
        if (run_campaign_results(menu, window, ui, text, ctx, config, menu_audio, gamepad))
            return SpResult{SpExit::MissionSelect, false, true};
        return SpResult{SpExit::QuitToMenu, false, true, 0};
    }
};

SpSession::SpSession(AppContext& ctx, Window& window, ui::Renderer& ui, ui::TextRenderer& text, const SpLaunch& launch,
                     AppConfig& cfg, audio::AudioSystem* menu_audio)
    : impl_(std::make_unique<Impl>(ctx, window, ui, text, launch, cfg, menu_audio)) {
    ready_ = impl_->build();
}

SpSession::~SpSession() = default;

SpResult SpSession::run_interactive() {
    Impl& s = *impl_;
    if (s.launch.section_load && !s.finish_section_loading()) return {};
    int count = 0;
    if (SDL_JoystickID* ids = SDL_GetGamepads(&count)) {
        if (count > 0) {
            s.gamepad = SDL_OpenGamepad(ids[0]);
            s.pad = LocalPad(true, s.gamepad);
        }
        SDL_free(ids);
    }
    s.pad.set_mouse_sensitivity(s.config.mouse_look_sensitivity);
    const bool has_audio = s.audio->open_device();
    std::printf("audio: output device %s\n", has_audio ? "open" : "none");

    const Player& initial_player = *s.world->player(0);
    Vec3 previous_eye = initial_player.shaken_eye();
    float previous_yaw = initial_player.view_yaw();
    float previous_pitch = initial_player.view_pitch();
    bool running = true, captured = false;
    // Coming from a menu or a loading screen the window already has the keyboard, so the mouse is
    // taken at once instead of waiting for a click. LocalPad ignores a button that is down as it is
    // taken, so neither that click nor the one that brings the window back fires the weapon.
    const auto capture_if_focused = [&] {
        if (captured || !(SDL_GetWindowFlags(s.window.sdl()) & SDL_WINDOW_INPUT_FOCUS)) return;
        captured = SDL_SetWindowRelativeMouseMode(s.window.sdl(), true);
        s.pad.set_captured(captured);
    };
    capture_if_focused();
    double accumulator = 0;
    Uint64 last = SDL_GetTicksNS();
    const double kStep = s.timing.REC_FRAME_RATE;
    SpResult done{SpExit::QuitToMenu};
    bool finished = false;
    while (running && !finished) {
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            s.pad.handle_event(e);
            if (e.type == SDL_EVENT_QUIT) running = false;
            else if (e.type == SDL_EVENT_KEY_DOWN && !e.key.repeat && e.key.key == SDLK_F7)
                s.user_config.sp_debug_mission = !s.user_config.sp_debug_mission;
            else if (e.type == SDL_EVENT_KEY_DOWN && !e.key.repeat && e.key.key == SDLK_F8)
                s.user_config.sp_debug_collision = !s.user_config.sp_debug_collision;
            else if (e.type == SDL_EVENT_KEY_DOWN && !e.key.repeat && e.key.key == SDLK_F9)
                s.user_config.sp_debug_markers = !s.user_config.sp_debug_markers;
            else if (e.type == SDL_EVENT_KEY_DOWN && !e.key.repeat && e.key.key == SDLK_F10)
                s.debug_kill(false);
            else if (e.type == SDL_EVENT_WINDOW_FOCUS_GAINED) s.pad.ignore_held_mouse_buttons();
            else if (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN && !captured) {
                captured = SDL_SetWindowRelativeMouseMode(s.window.sdl(), true);
                s.pad.set_captured(captured);
            } else if (e.type == SDL_EVENT_KEY_DOWN && e.key.key == SDLK_ESCAPE) {
                if (captured) {
                    captured = !SDL_SetWindowRelativeMouseMode(s.window.sdl(), false);
                    s.pad.set_captured(captured);
                }
                if (auto r = s.run_menu(std::nullopt)) {
                    done = *r;
                    finished = true;
                } else {
                    capture_if_focused();
                }
                const Player& resumed_player = *s.world->player(0);
                previous_eye = resumed_player.shaken_eye();
                previous_yaw = resumed_player.view_yaw();
                previous_pitch = resumed_player.view_pitch();
                last = SDL_GetTicksNS();
            }
        }
        const Uint64 now = SDL_GetTicksNS();
        accumulator = std::min(accumulator + double(now - last) * 1e-9, 0.25);
        last = now;
        while (accumulator >= kStep) {
            PadState pad = s.pad.sample(s.world->settings(0).invert_look,
                                        s.world->player(0)->substate == SubState::Wire);
            if (pad.buttons & kPadStart) {
                if (auto r = s.run_menu(std::nullopt)) {
                    done = *r;
                    finished = true;
                } else {
                    last = SDL_GetTicksNS();
                    accumulator = 0;
                    const Player& resumed_player = *s.world->player(0);
                    previous_eye = resumed_player.shaken_eye();
                    previous_yaw = resumed_player.view_yaw();
                    previous_pitch = resumed_player.view_pitch();
                }
                break;
            }
            const Player& previous_player = *s.world->player(0);
            previous_eye = previous_player.shaken_eye();
            previous_yaw = previous_player.view_yaw();
            previous_pitch = previous_player.view_pitch();
            if (s.tick_world(pad)) {
                const Player& resumed = *s.world->player(0);
                previous_eye = resumed.shaken_eye();
                previous_yaw = resumed.view_yaw();
                previous_pitch = resumed.view_pitch();
            }
            if (s.mission_sys && s.mission_sys->objects().keypad_open()) {
                if (auto result = s.run_menu(kPageLockKeypad)) {
                    done = *result;
                    finished = true;
                }
                s.mission_sys->objects().cancel_keypad();
                last = SDL_GetTicksNS();
                accumulator = 0;
                break;
            }
            accumulator -= kStep;
            if (auto next = s.continuation()) {
                if (s.begin_section_loading(*next)) done = std::move(*next);
                finished = true;
                break;
            }
            const int end_delay = s.mission_won ? s.timing.FRAME_RATE_INT : 3 * s.timing.FRAME_RATE_INT;
            if (s.death_frames > end_delay && !s.end_shown &&
                (s.mission_won || (!s.hud->blood_wipe_playing() && !s.music->death_sting_playing()))) {
                s.end_shown = true;
                if (s.mission_won) {
                    done = s.run_results();
                    finished = true;
                } else if (auto r = s.run_menu(kPageEndMission)) {
                    done = *r;
                    done.failed = true;
                    finished = true;
                } else {
                    done = SpResult{SpExit::QuitToMenu, true};
                    finished = true;
                }
                break;
            }
        }
        if (finished) break;
        const Player& p = *s.world->player(0);
        s.draw_frame(interpolate_camera(previous_eye, previous_yaw, previous_pitch, p,
                                        float(accumulator / kStep)),
                     float(accumulator / kStep));
        s.window.swap();
    }
    if (s.gamepad) SDL_CloseGamepad(s.gamepad);
    return done;
}

SpResult SpSession::run_headless(const SpHeadless& headless) {
    Impl& s = *impl_;
    // Optional nfgame-format replay (start line + `frame word rx ry lx ly` lines).
    struct Frame {
        PadState pad;
    };
    std::vector<Frame> script;
    Vec3 start_pos{};
    bool has_start = false;
    float start_yaw = 0, start_pitch = 0;
    if (!headless.inputs.empty()) {
        std::ifstream in(headless.inputs);
        if (!in) throw std::runtime_error("cannot open inputs file " + headless.inputs);
        std::string line;
        while (std::getline(in, line)) {
            if (const auto hash = line.find('#'); hash != std::string::npos) line.resize(hash);
            std::istringstream ls(line);
            std::string head;
            if (!(ls >> head)) continue;
            if (head == "start") {
                if (!(ls >> start_pos[0] >> start_pos[1] >> start_pos[2] >> start_yaw)) throw std::runtime_error("bad start line");
                ls >> start_pitch;
                has_start = true;
                continue;
            }
            Frame f;
            unsigned word, rx, ry, lx, ly;
            const long n = std::strtol(head.c_str(), nullptr, 10);
            if (!(ls >> std::hex >> word >> std::dec >> rx >> ry >> lx >> ly)) throw std::runtime_error("bad input line");
            f.pad.buttons = buttons_from_sony_pad_word(std::uint16_t(word));
            f.pad.rx = std::uint8_t(rx), f.pad.ry = std::uint8_t(ry), f.pad.lx = std::uint8_t(lx),
            f.pad.ly = std::uint8_t(ly);
            if (n >= long(script.size())) script.resize(std::size_t(n) + 1);
            script[std::size_t(n)] = f;
        }
    }
    if (has_start) s.world->player(0)->place_at_rest(start_pos, start_yaw, start_pitch, 1.0f);
    long ran = 0;
    for (long i = 0; i < headless.frames; ++i) {
        // Headless neutral: raw 0x80 sticks read as +1/128 strafe/turn (axis()), so a still
        // mission would drift. Live pads pass compensate_sticks (0x80 -> 0x7F -> exact 0);
        // script pads from --inputs already contain compensated bytes (see actions.hpp).
        const PadState pad =
            i < long(script.size()) ? script[std::size_t(i)].pad : compensate_sticks(PadState{});
        s.tick_world(pad);
        ran = i + 1;
        if (auto next = s.continuation()) {
            std::printf("%s -> %08x (entry channel %u)\n", s.launch.bin.c_str(), next->next_level, next->entry_channel);
            return *next;
        }
        if (s.mission_sys && s.mission_sys->state() == MissionSystem::State::Done &&
            (s.mission_won || (!s.hud->blood_wipe_playing() && !s.music->death_sting_playing()))) break;
    }
    const Player& p = *s.world->player(0);
    const char* mstate = s.mission_sys
                             ? (s.mission_sys->state() == MissionSystem::State::Done
                                    ? (s.mission_won ? "mission-done-won" : "mission-done")
                                    : "mission-playing")
                             : "no-mission";
    std::printf("%s: %ld frames, pos %.2f,%.2f,%.2f yaw %.3f alive %d npcs %zu %s\n", s.launch.bin.c_str(), ran,
                p.pos[0], p.pos[1], p.pos[2], p.yaw, int(p.alive()), s.spsys->spawned(), mstate);
    if (!headless.shot.empty()) {
        s.draw_frame(camera_for_eye_yaw_pitch(p.shaken_eye(), p.view_yaw(), p.view_pitch()), 1.0f);
        const bool ok = s.window.save_bmp(headless.shot);
        std::printf("shot -> %s\n", ok ? headless.shot.c_str() : SDL_GetError());
        if (!ok) throw std::runtime_error("cannot write shot");
        if (s.mission_won) {
            std::string results = headless.shot;
            if (const auto dot = results.find_last_of('.'); dot != std::string::npos)
                results = results.substr(0, dot) + "_results" + results.substr(dot);
            else
                results += "_results.bmp";
            s.draw_results_shot(results);
        }
    }
    const bool failed = !p.alive() || s.spsys->mission_fail_reason != 0 ||
                        (s.mission_sys && s.mission_sys->state() == MissionSystem::State::Done && !s.mission_won);
    return SpResult{SpExit::QuitToMenu, failed, s.mission_won, 0};
}

}  // namespace nf::app

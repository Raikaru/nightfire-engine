#include "game/drone_system.hpp"
#include "game/nfgame_effects.hpp"

#include <cstring>

#include <algorithm>
#include <cmath>

#include "assets/anim.hpp"

namespace nf {
using namespace gl;

WeaponEffects::WeaponEffects(const WeaponTable& table, CharacterBank& bank, const SpriteLibrary* sprites)
    : table_(table), bank_(bank), sprites_(sprites) {}
WeaponEffects::~WeaponEffects() = default;  // needs Playback complete (unique_ptr member)

Vec3 WeaponEffects::jitter(float scale) {
    // Shared game_rng stream (MP-lockstep order): two draws per scatter, like the local LCG before.
    GameRng& rng = game_rng();
    const float a = rng.frand(2.0f * 3.14159265f);
    const float b = rng.frand(1.0f) - 0.5f;
    return {std::cos(a) * scale, b * scale, std::sin(a) * scale};
}

unsigned WeaponEffects::upload(std::uint32_t hash) {
    if (hash == 0) return 0;
    if (auto it = textures_.find(hash); it != textures_.end()) return it->second;
    unsigned tex = 0;
    if (sprites_) {
        if (const Texture* t = sprites_->find(hash)) {
            glGenTextures(1, &tex);
            glBindTexture(GL_TEXTURE_2D, tex);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, GLsizei(t->width), GLsizei(t->height), 0, GL_RGBA,
                         GL_UNSIGNED_BYTE, t->rgba.data());
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        }
    }
    textures_.emplace(hash, tex);
    return tex;   // 0 when the library has no such sprite: callers use a flat fallback quad
}

void WeaponEffects::consume(const WeaponEvents& events) {
    beams_ = events.beams;
    for (const ImpactEvent& i : events.impacts) {
        if (i.weapon == 103 && !i.on_body) {
            if (puffs_.size() < 256)
                puffs_.push_back({i.point + i.normal * .08f, i.normal * .025f, .18f, .008f, 0, 10,
                                  {1.0f, .6f, .25f, .7f}, table_.surface(i.surface).spark_gfx, true});
            continue;
        }
        if (i.weapon >= 0 && i.weapon < WeaponTable::kWeaponCount &&
            (table_.weapon(i.weapon).flags2 & wf2::kLaserBeam) != 0) {
            if (!i.on_body && puffs_.size() < 256)
                puffs_.push_back({i.point + i.normal * .03f, {0, .08f, 0}, .05f, -.002f, 0, 10,
                                  {1.0f, .55f, .05f, .9f}, table_.surface(i.surface).spark_gfx, true});
            continue;
        }
        if (i.on_body) {
            for (int k = 0; k < 3; ++k)
                puffs_.push_back({i.point, jitter(0.06f) + i.normal * 0.03f, 0.12f, 0.004f, 0, 25,
                                  {0.45f, 0.03f, 0.03f, 0.85f}, 0, false});
            continue;
        }
        if (impact_art_ && enhanced_impact(i)) continue;
        const SurfaceEffect& s = table_.surface(i.surface);
        Decal d;
        // On the surface. A polygon offset at draw keeps it clear of the wall's own depth; the 5 cm it
        // used to stand off made it visibly float when seen from the side.
        d.pos = i.point + i.normal * 0.003f;
        d.normal = i.normal;
        d.gfx = s.decal_gfx;
        if (!sprites_ || !sprites_->find(s.decal_gfx)) d.size = 0.14f;   // flat fallback quad is smaller
        decals_.push_back(d);
        if (decals_.size() > 160) decals_.erase(decals_.begin());
        for (int k = 0; k < 2; ++k)
            puffs_.push_back({i.point + i.normal * 0.03f, jitter(0.12f) + i.normal * 0.12f, 0.09f, -0.002f, 0, 18,
                              {1.0f, 0.85f, 0.4f, 0.95f}, s.spark_gfx, true});
        puffs_.push_back({i.point + i.normal * 0.05f, i.normal * 0.02f, 0.18f, 0.012f, 0, 35,
                          {0.62f, 0.62f, 0.62f, 0.5f}, s.puff_gfx[0], false});
        if (puffs_.size() > 256) puffs_.erase(puffs_.begin(), puffs_.begin() + (puffs_.size() - 256));
    }
    for (const ExplosionEvent& x : events.explosions) {
        if (x.radius > 0.0f && fx_bins_.count(x.script) != 0) {
            // Script-driven blast: entities + light + boom ride the effect script below.
            start_playback(x);
            continue;
        }
        if (x.radius > 0.0f) {
            blasts_.push_back({x.position, x.radius * 0.7f, x.radius * 1.5f, 0, 18, {1.0f, 0.55f, 0.2f, 0.9f}});
            glow(x.position, {1.0f, 0.55f, 0.2f}, x.radius * 2.0f + 4.0f, 25);
            for (int k = 0; k < 4; ++k)
                puffs_.push_back({x.position, jitter(0.25f) + Vec3{0, 0.15f, 0}, 0.15f, 0.01f, 0, 30,
                                  {1.0f, 0.7f, 0.3f, 0.9f}, 0, true});
        } else {
            // Smoke / stun / flash grenades (no blast): a lingering grey puff; the stun adds a white-out flash.
            puffs_.push_back({x.position, Vec3{0, 0.05f, 0}, 1.1f, 0.03f, 0, 90, {0.6f, 0.6f, 0.6f, 0.55f}, 0, false});
            // The F3 & 0x2000 fuse block lights white for every row (stun 53, smoke 54/105).
            if (x.weapon == 53 || x.weapon == 54 || x.weapon == 105) glow(x.position, {1.0f, 1.0f, 1.0f}, 12.0f, 40);
        }
    }
}
float WeaponEffects::impact_rand(float lo, float hi) {
    return lo + (hi - lo) * float(impact_rng_() % 10001) / 10000.0f;
}

// Cell `art` (ImpactArt * 4 + variation) of the atlas as x, y, width, height in texture coordinates,
// pulled in a texel so neighbours do not bleed.
std::array<float, 4> WeaponEffects::impact_uv(int art) {
    const int kind = art / 4, v = art % 4;
    const bool mark = kind < kSparks;
    const float cell = mark ? 256.0f : 128.0f;
    const float x = (mark ? float(kind) * 512.0f : float(kind - kSparks) * 256.0f) + float(v % 2) * cell;
    const float y = (mark ? 0.0f : 512.0f) + float(v / 2) * cell;
    return {(x + 1.0f) / 2048.0f, (y + 1.0f) / 768.0f, (cell - 2.0f) / 2048.0f, (cell - 2.0f) / 768.0f};
}

unsigned WeaponEffects::impact_texture() {
    if (impact_texture_ != 0 || !impact_art_) return impact_texture_;
    // Transparent texels take the colour of their nearest visible neighbour, so filtering the edge of
    // a splinter or a mark blends towards its own colour and not towards black.
    const int w = int(impact_art_->width), h = int(impact_art_->height);
    std::vector<std::uint8_t> px(std::size_t(w) * h * 4), known(std::size_t(w) * h);
    std::memcpy(px.data(), impact_art_->rgba.data(), px.size());
    for (std::size_t i = 0; i < known.size(); ++i) known[i] = px[i * 4 + 3] > 8;
    for (int pass = 0; pass < 6; ++pass) {
        std::vector<std::uint8_t> next = known;
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x) {
                const std::size_t i = std::size_t(y) * w + x;
                if (known[i]) continue;
                int r = 0, g = 0, b = 0, n = 0;
                const int dx[] = {-1, 1, 0, 0}, dy[] = {0, 0, -1, 1};
                for (int k = 0; k < 4; ++k) {
                    const int xx = x + dx[k], yy = y + dy[k];
                    if (xx < 0 || yy < 0 || xx >= w || yy >= h) continue;
                    const std::size_t j = std::size_t(yy) * w + xx;
                    if (!known[j]) continue;
                    r += px[j * 4], g += px[j * 4 + 1], b += px[j * 4 + 2], ++n;
                }
                if (n == 0) continue;
                px[i * 4] = std::uint8_t(r / n), px[i * 4 + 1] = std::uint8_t(g / n), px[i * 4 + 2] = std::uint8_t(b / n);
                next[i] = 1;
            }
        known.swap(next);
    }
    glGenTextures(1, &impact_texture_);
    glBindTexture(GL_TEXTURE_2D, impact_texture_);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
    glGenerateMipmap(GL_TEXTURE_2D);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 3);   // deeper levels would mix neighbouring cells
    // A mark on a wall seen at an angle is squeezed one way only; without this the sampler takes the
    // small blurry level for both and the mark all but vanishes.
    glTexParameterf(GL_TEXTURE_2D, 0x84FE /* GL_TEXTURE_MAX_ANISOTROPY */, 16.0f);
    glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_LOD_BIAS, -0.75f);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    return impact_texture_;
}

// The enhanced effect of a bullet on a surface, by the surface's material class.
bool WeaponEffects::enhanced_impact(const ImpactEvent& i) {
    enum class Kind { Metal, Wood, Stone, Glass, Soft, Loose, Snow };
    Kind kind;
    std::array<float, 3> dust{0.62f, 0.62f, 0.62f};   // colour of the puff
    switch (i.surface > 22 ? 22 : i.surface) {
        case 5: case 6: kind = Kind::Metal; break;                                  // METALTHIN, METALTHICK
        case 3: case 4: kind = Kind::Wood; dust = {0.66f, 0.56f, 0.42f}; break;     // WOODTHIN, WOODTHICK
        case 10: case 17: case 18: case 21: kind = Kind::Stone; break;              // STONE, CERAMIC*, GENERIC
        case 15: case 16: kind = Kind::Glass; dust = {0.9f, 0.95f, 1.0f}; break;    // ICE, GLASS
        case 1: case 2: case 20: kind = Kind::Soft; break;                          // CARPET, PAPER, FABRIC
        case 8: kind = Kind::Loose; dust = {0.42f, 0.34f, 0.26f}; break;            // EARTH
        case 9: kind = Kind::Loose; dust = {0.74f, 0.66f, 0.48f}; break;            // SAND
        case 11: kind = Kind::Loose; dust = {0.55f, 0.53f, 0.5f}; break;            // GRAVEL
        case 7: kind = Kind::Loose; dust = {0.36f, 0.34f, 0.24f}; break;            // GRASS
        case 12: kind = Kind::Snow; dust = {0.95f, 0.97f, 1.0f}; break;             // SNOW
        default: return false;                                                      // water, foliage, none
    }
    const Vec3 n = i.normal;
    // The art is drawn fully lit; in a dark room that glows. Marks, pieces and dust take the
    // brightness of the room's ambient light (sparks and the flash are light themselves).
    float light = 1.0f;
    if (const LightZone* cel = bank_.find_cel(i.point + n * 0.1f))
        light = std::clamp(0.25f + 1.5f * float(cel->ambient[0] + cel->ambient[1] + cel->ambient[2]) / 765.0f, 0.25f, 1.0f);
    for (float& c : dust) c *= light;
    Vec3 t = cross(n, std::fabs(n[1]) > 0.9f ? Vec3{1, 0, 0} : Vec3{0, 1, 0});
    t = t * (1.0f / std::max(length(t), 1e-4f));
    const Vec3 b = cross(n, t);
    const float pi = 3.14159265f;
    auto variation = [&] { return int(impact_rng_() % 4); };
    // A direction in the cone around the normal: `spread` 0 is straight out, 1 is along the surface.
    auto spray = [&](float spread) {
        const float a = impact_rand(0, 2 * pi), s = impact_rand(0, spread);
        return normalised(n + (t * std::cos(a) + b * std::sin(a)) * s);
    };
    auto mark = [&](ImpactArt art, float size) {
        Decal d;
        d.pos = i.point + n * 0.003f;
        d.normal = n;
        d.size = size * impact_rand(0.85f, 1.15f);
        d.art = art * 4 + variation();
        d.turn = impact_rand(0, 2 * pi);
        d.light = light;
        decals_.push_back(d);
        if (decals_.size() > 160) decals_.erase(decals_.begin());
    };
    auto puff = [&](float size, float grow, float ttl, float alpha, float speed) {
        Piece p;
        p.pos = p.previous_pos = i.point + n * 0.06f;
        p.vel = spray(0.4f) * speed;
        p.drag = 0.93f;
        p.size = size, p.grow = grow, p.ttl = ttl;
        p.turn = impact_rand(0, 2 * pi), p.spin = impact_rand(-0.02f, 0.02f);
        p.color = {dust[0], dust[1], dust[2], alpha};
        p.art = kDust * 4 + variation();
        pieces_.push_back(p);
    };
    auto thrown = [&](ImpactArt art, int count, float size, float speed, float ttl) {
        for (int k = 0; k < count; ++k) {
            Piece p;
            p.pos = p.previous_pos = i.point + n * 0.04f;
            p.vel = spray(1.1f) * (speed * impact_rand(0.5f, 1.0f));
            p.gravity = 0.006f, p.drag = 0.985f;
            p.size = size * impact_rand(0.6f, 1.1f);
            p.turn = impact_rand(0, 2 * pi), p.spin = impact_rand(-0.25f, 0.25f);
            p.ttl = ttl * impact_rand(0.7f, 1.0f);
            p.color = {light, light, light, 1.0f};
            p.art = art * 4 + variation();
            pieces_.push_back(p);
        }
    };
    switch (kind) {
        case Kind::Metal: {
            mark(kMarkMetal, 0.13f);
            Piece burst;   // the spray of sparks as one sprite that opens out and is gone in a tenth of a second
            burst.pos = burst.previous_pos = i.point + n * 0.07f;
            burst.size = 0.18f, burst.grow = 0.04f, burst.ttl = 7;
            burst.turn = impact_rand(0, 2 * pi);
            burst.color = {1, 1, 1, 1};
            burst.art = kSparks * 4 + variation();
            burst.additive = true;
            pieces_.push_back(burst);
            Piece flash = burst;
            flash.size = 0.16f, flash.grow = 0.03f, flash.ttl = 4;
            flash.art = kFlash * 4 + variation();
            pieces_.push_back(flash);
            for (int k = 0; k < 5; ++k) {   // single sparks that arc away and die
                Piece p;
                p.pos = p.previous_pos = i.point + n * 0.04f;
                p.vel = spray(1.2f) * impact_rand(0.05f, 0.13f);
                p.gravity = 0.005f, p.drag = 0.97f;
                p.size = impact_rand(0.02f, 0.035f), p.ttl = impact_rand(10, 22);
                p.color = {1.0f, 0.75f, 0.35f, 1.0f};
                p.art = -1;
                p.additive = true;
                pieces_.push_back(p);
            }
            glow(i.point + n * 0.15f, {1.0f, 0.72f, 0.35f}, 3.0f, 4);
            puff(0.12f, 0.005f, 22, 0.25f, 0.01f);
            break;
        }
        case Kind::Wood:
            mark(kMarkWood, 0.16f);
            thrown(kSplinters, 3, 0.11f, 0.09f, 40);
            puff(0.14f, 0.006f, 34, 0.4f, 0.02f);
            break;
        case Kind::Stone:
            mark(kMarkStone, 0.17f);
            thrown(kChips, 3, 0.08f, 0.08f, 40);
            puff(0.16f, 0.008f, 40, 0.5f, 0.025f);
            break;
        case Kind::Glass:
            mark(kMarkGlass, 0.24f);
            thrown(kShards, 3, 0.08f, 0.07f, 40);
            puff(0.1f, 0.006f, 20, 0.3f, 0.02f);
            break;
        case Kind::Soft: {
            Decal d;   // the original's hole, and a little dust knocked out of the cloth
            d.pos = i.point + n * 0.003f;
            d.normal = n;
            d.gfx = table_.surface(i.surface).decal_gfx;
            d.size = 0.16f;
            decals_.push_back(d);
            puff(0.1f, 0.006f, 30, 0.35f, 0.015f);
            break;
        }
        case Kind::Loose:
            thrown(kChips, i.surface == 11 ? 3 : 1, 0.06f, 0.07f, 35);
            puff(0.18f, 0.01f, 46, 0.55f, 0.035f);
            puff(0.12f, 0.008f, 34, 0.45f, 0.05f);
            break;
        case Kind::Snow:
            puff(0.2f, 0.01f, 42, 0.6f, 0.035f);
            puff(0.12f, 0.008f, 30, 0.5f, 0.06f);
            break;
    }
    if (pieces_.size() > 400) pieces_.erase(pieces_.begin(), pieces_.begin() + std::ptrdiff_t(pieces_.size() - 400));
    return true;
}

void WeaponEffects::emit_aircraft_smoke(const Vec3& position) {
    if (puffs_.size() >= 256) return;
    puffs_.push_back({position, {0, .04f, 0}, 1.25f, .025f, 0, 155,
                      {.14f, .14f, .14f, .66f}, table_.surface(0).puff_gfx[0], false});
}

// `CutscenePlayer::Host` for effect scripts: sounds and lights drain via take_sounds()/take_lights();
// channel/switch surface only; everything else is a no-op (no cameras, text, drones, fades in blasts).
struct ExplosionHost : CutscenePlayer::Host {
    SwitchChannels* switches = nullptr;
    bool channel(std::uint16_t ch) const override { return switches != nullptr && switches->get(ch) != 0; }
    void set_channel(std::uint16_t ch, std::uint8_t value) override {
        if (switches != nullptr) switches->set(ch, value);
    }
    void spawn_drone(const std::array<float, 3>&, const std::uint32_t[4]) override {}
    void enable_drones(bool) override {}
    void break_near(const std::array<float, 3>&) override {}
    void set_link_byte(const std::array<float, 3>&, std::uint8_t) override {}
    void load_level(std::uint32_t) override {}
    void set_scriptcam(std::uint32_t) override {}
    void camera_mode(std::uint32_t) override {}
    void ram_save() override {}
    void text(std::uint32_t, std::uint16_t) override {}
    void fade(float) override {}
    void music(std::uint32_t, std::int32_t) override {}
    void message_callback(std::uint16_t, std::uint32_t) override {}
};

struct WeaponEffects::Playback {
    Vec3 pos{};
    float radius = 1, yaw = 0;
    const CutsceneBin* bin = nullptr;
    ExplosionHost host;
    std::unique_ptr<CutscenePlayer> player;
    int age = 0;  // 30 Hz ticks since creation
    int kind = 0;  // debris table selector (5,6 metal; 8,10,11 stone); 0 = none, like all ticket weapons
    std::vector<BlastDebris> debris;
};
void WeaponEffects::set_level(Level* level) {
    level_ = level;
    model_cache_.clear();
}

void WeaponEffects::set_explosion_script(std::uint32_t hash, Bytes data) {
    StoredExplosionScript script;
    script.bytes.assign(data.begin(), data.end());
    script.bin = parse_cutscene_bin(Bytes(script.bytes));
    fx_bins_.emplace(hash, std::move(script));
}

void WeaponEffects::start_playback(const ExplosionEvent& x) {
    auto it = fx_bins_.find(x.script);
    if (it == fx_bins_.end()) return;  // caller falls back to the generic blast
    if (playbacks_.size() >= 16) playbacks_.erase(playbacks_.begin());
    auto pb = std::make_unique<Playback>();
    pb->pos = x.position;
    pb->radius = x.radius;
    pb->yaw = x.yaw;
    pb->bin = &it->second.bin;
    pb->host.switches = &switches_;
    pb->player = std::make_unique<CutscenePlayer>(pb->bin, x.script, &pb->host);
    pb->player->play(false);
    playbacks_.push_back(std::move(pb));
}

std::pair<std::size_t, std::size_t> WeaponEffects::resolve_model(std::uint32_t hash) {
    if (level_ == nullptr) return {SIZE_MAX, SIZE_MAX};
    if (auto it = model_cache_.find(hash); it != model_cache_.end()) return it->second;
    for (std::size_t c = 0; c < level_->chunks().size(); ++c)
        for (std::size_t m = 0; m < level_->chunks()[c].chunk.models.size(); ++m)
            if (level_->chunks()[c].chunk.models[m].hash == std::int32_t(hash)) {
                auto target = std::pair{c, m};
                model_cache_.emplace(hash, target);
                return target;
            }
    model_cache_.emplace(hash, std::pair{SIZE_MAX, SIZE_MAX});
    return {SIZE_MAX, SIZE_MAX};
}

void WeaponEffects::tick(float mul, const std::vector<Projectile>& projectiles) {
    // Debris_Update (0x1aac00): move, fall, tumble; after its life a chunk fades away.
    for (SurfaceChunk& c : surface_chunks_) {
        c.previous_pos = c.pos;
        if (!c.resting) {
            const Vec3 next = c.pos + c.vel * mul;
            c.vel[1] -= 9.8f / 3600.0f * mul;
            c.euler = c.euler + c.spin * mul;
            const auto hit = debris_ray_ ? debris_ray_(c.pos, next) : std::nullopt;
            if (!hit) {
                c.pos = next;
            } else {
                // Bounce off whatever it met, losing most of its speed; once it is slow on something
                // close to level it lies there.
                const Vec3& n = hit->normal;
                c.pos = hit->point + n * 0.02f;
                c.vel = (c.vel - n * (1.3f * dot(c.vel, n))) * 0.45f;
                c.spin = c.spin * 0.4f;
                if (n[1] > 0.6f && length(c.vel) < 0.02f) {
                    c.resting = true;
                    c.vel = {};
                }
            }
        }
        if (c.life > 0) c.life -= mul;
        else c.fade -= mul / 255.0f;   // the original takes 255 frames to fade a chunk out
    }
    std::erase_if(surface_chunks_, [](const SurfaceChunk& c) { return c.fade <= 0; });
    muzzle_flash_added_.fill(false);
    // DynamicLights::update is one Light_Update tick; run it mul times for mul 60 Hz frames.
    for (int i = 0; i < std::max(1, int(mul + 0.5f)); ++i) lights_.update(switches_);
    for (Decal& d : decals_) {
        d.previous_age = d.age;
        d.age += mul;
    }
    std::erase_if(decals_, [](const Decal& d) { return d.age >= d.ttl; });
    for (Puff& p : puffs_) {
        p.previous_pos = p.pos;
        p.previous_age = p.age;
        p.previous_size = p.size;
        p.age += mul;
        p.pos = p.pos + p.vel * mul;
        p.size = std::max(0.01f, p.size + p.grow * mul);
    }
    std::erase_if(puffs_, [](const Puff& p) { return p.age >= p.ttl; });
    for (Piece& p : pieces_) {
        p.previous_pos = p.pos;
        p.previous_age = p.age;
        p.age += mul;
        p.vel[1] -= p.gravity * mul;
        p.vel = p.vel * std::pow(p.drag, mul);
        p.pos = p.pos + p.vel * mul;
        p.size = std::max(0.005f, p.size + p.grow * mul);
        p.turn += p.spin * mul;
    }
    std::erase_if(pieces_, [](const Piece& p) { return p.age >= p.ttl; });
    for (Blast& b : blasts_) {
        b.previous_age = b.age;
        b.age += mul;
    }
    std::erase_if(blasts_, [](const Blast& b) { return b.age >= b.ttl; });
    tick_playbacks(mul);
    for (const Projectile& b : projectiles) {
        const WeaponDef& def = table_.weapon(b.weapon);
        if ((def.flags2 & wf2::kLight) == 0) continue;
        glow(b.pos, {float(def.flash_r) / 255.0f, float(def.flash_g) / 255.0f, float(def.flash_b) / 255.0f}, 4.0f, 2);
    }
}
// One playback tick (`Explode_Update`): run the script, drain its light/sound queues, then the
// SP-only debris gate. Debris RNG draws shared game_rng in `Debris_CreateEx` order; MP draws nothing.
void WeaponEffects::tick_playbacks(float mul) {
    for (std::size_t i = 0; i < playbacks_.size();) {
        Playback& pb = *playbacks_[i];
        pb.player->tick(mul);
        for (const auto& l : pb.player->take_lights()) {
            // `Script_LightStart` (00 ff 01 18): red-orange blast light for the script's light
            // window (op 24 at t=0, op 26 at t=80: 40 ticks); radius scales with the blast.
            lights_.create({pb.pos[0] + l.pos[0], pb.pos[1] + l.pos[1], pb.pos[2] + l.pos[2]},
                           pb.radius * 3.0f, 255, 2, 3, 1.0f, 40, 0, l.type ? 1 : 0);
        }
        for (const auto& s : pb.player->take_sounds()) {
            if (s.action != CutscenePlayer::SoundAction::Start) continue;
            blast_sounds_.push_back({int(s.id), {pb.pos[0] + s.pos[0], pb.pos[1] + s.pos[1], pb.pos[2] + s.pos[2]},
                                     s.positional, -1, -1});
        }
        if (!is_mp_) tick_playback_debris(pb);
        ++pb.age;
        if (!pb.player->playing() && pb.debris.empty())
            playbacks_.erase(playbacks_.begin() + std::ptrdiff_t(i));
        else
            ++i;
    }
    if (blast_sounds_.size() > 64) blast_sounds_.erase(blast_sounds_.begin(), blast_sounds_.end() - 64);
}

void WeaponEffects::tick_playback_debris(Playback& pb) {
    // `Explode_Update` debris gate, SP only (MP returns before the first Rand draw). Kind comes
    // from the explosion caller (all observed weapon/mine call sites pass 0 = none; vehicles use 6;
    // stone 8,10,11 needs level 07000008). With kind 0 this draws no RNG, exactly like the original.
    if (pb.kind != 0 && pb.player->playing() && pb.age >= 1) {
        const std::uint32_t r = game_rng().rand_int(5);
        if (std::uint32_t(pb.age) % (r + 10) == 0) spawn_blast_debris(pb);
    }
    for (BlastDebris& d : pb.debris) {
        d.previous_pos = d.pos;
        d.age += 2.0f;
        d.pos = d.pos + d.vel * 2.0f;
        d.pos[1] -= 9.8f / 3600.0f * 4.0f;
    }
    std::erase_if(pb.debris, [](const BlastDebris& d) { return d.age >= d.life; });
}

// One `Debris_CreateEx` burst (count 3): shared-RNG draws in original order — life, rotation,
// speed factor, three half-range velocity components, model index — then ballistic motion.
void WeaponEffects::spawn_blast_debris(Playback& pb) {
    static constexpr std::uint32_t kMetal[] = {0x02000414u, 0x02000415u, 0x02000416u, 0x0200041Bu};
    static constexpr std::uint32_t kStone[] = {0x02000664u, 0x02000665u, 0x02000666u, 0x02000664u};
    const std::uint32_t* table = nullptr;
    if (pb.kind == 5 || pb.kind == 6) table = kMetal;
    if (pb.kind == 8 || pb.kind == 10 || pb.kind == 11) table = kStone;
    if (table == nullptr) return;
    GameRng& rng = game_rng();
    for (int k = 0; k < 3; ++k) {
        const float life = (0.4f + rng.frand(0.3f)) * 60.0f;
        const float rot = float(rng.rand_int(256)) + 128.0f;
        (void)rot;
        const float speed = (pb.radius * 0.5f) * (rng.frand(2.0f) + 0.1f);
        const float hx = rng.frand(1.0f) - 0.5f, hy = rng.frand(1.0f) - 0.5f, hz = rng.frand(1.0f) - 0.5f;
        const std::uint32_t model = table[rng.rand_int(3)];
        const auto [chunk, m] = resolve_model(model);
        if (chunk == SIZE_MAX) continue;
        BlastDebris d;
        d.pos = pb.pos;
        d.vel = {speed * 0.2f + hx * speed, speed * 0.5f + hy * speed, speed * 0.2f + hz * speed};
        d.chunk = chunk;
        d.model = m;
        d.life = life;
        pb.debris.push_back(d);
    }
}
void WeaponEffects::surface_debris(const Vec3& point, const Vec3& normal, int surface) {
    const SurfaceEffect& row = table_.surface(surface);
    if (row.debris_gfx == 0 || surface_chunks_.size() >= 160) return;
    const auto [chunk, model] = resolve_model(row.debris_gfx);
    if (chunk == SIZE_MAX) return;
    // Visual only, so these draws stay off the shared game RNG.
    std::uniform_real_distribution<float> unit(0.0f, 1.0f);
    SurfaceChunk c;
    c.pos = c.previous_pos = point;
    c.chunk = chunk;
    c.model = model;
    c.scale = 0.4f + 0.1f * unit(flash_rng_);
    const float life = float(row.debris_life);
    c.life = life * 0.5f + life * 0.5f * unit(flash_rng_);
    c.vel = normal * (0.5f * row.debris_speed / 60.0f);
    for (float& axis : c.spin) axis = (unit(flash_rng_) - 0.5f) * row.debris_spin;
    surface_chunks_.push_back(c);
}

std::vector<LevelRenderer::ObjectDraw> WeaponEffects::take_blast_draws(float interpolation) {
    std::vector<LevelRenderer::ObjectDraw> out;
    for (const SurfaceChunk& c : surface_chunks_) {
        const Vec3 p = c.previous_pos + (c.pos - c.previous_pos) * interpolation;
        const float cx = std::cos(c.euler[0]), sx = std::sin(c.euler[0]);
        const float cy = std::cos(c.euler[1]), sy = std::sin(c.euler[1]);
        const float cz = std::cos(c.euler[2]), sz = std::sin(c.euler[2]);
        const float k = c.scale * std::min(1.0f, c.fade * (255.0f / 60.0f));   // no alpha here: shrink at the end
        out.push_back({c.chunk, c.model,
                       {cy * cz * k, sz * k, -sy * cz * k, 0,
                        (sx * sy - cx * cy * sz) * k, cx * cz * k, (sx * cy + cx * sy * sz) * k, 0,
                        (cx * sy + sx * cy * sz) * k, -sx * cz * k, (cx * cy - sx * sy * sz) * k, 0,
                        p[0], p[1], p[2], 1}});
    }
    for (const auto& pb : playbacks_) {
        const float c = std::cos(pb->yaw), s = std::sin(pb->yaw);
        const float k = pb->radius / 8.0f;  // script scale: grenade radius 8 renders authored size
        for (const auto& e : pb->player->entities()) {
            const auto [chunk, model] = resolve_model(e.hash);
            if (chunk == SIZE_MAX) continue;
            const Vec3 p = {pb->pos[0] + e.pos[0], pb->pos[1] + e.pos[1], pb->pos[2] + e.pos[2]};
            out.push_back({chunk, model,
                           {c * k, 0, -s * k, 0, 0, k, 0, 0, s * k, 0, c * k, 0, p[0], p[1], p[2], 1}});
        }
        for (const BlastDebris& d : pb->debris) {
            const Vec3 p = d.previous_pos + (d.pos - d.previous_pos) * interpolation;
            out.push_back({d.chunk, d.model, {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, p[0], p[1], p[2], 1}});
        }
    }
    return out;
}

std::vector<LevelRenderer::ObjectDraw> WeaponEffects::projectile_draws(const std::vector<Projectile>& projectiles,
                                                                      float interpolation,
                                                                      const Projectile* camera_projectile) {
    std::vector<LevelRenderer::ObjectDraw> out;
    for (const auto& b : projectiles) {
        const auto hash = table_.weapon(b.weapon).projectile_gfx;
        if (&b == camera_projectile || (hash >> 24) != 0x02) continue;
        const auto [chunk, model] = resolve_model(hash);
        if (chunk == SIZE_MAX) continue;
        Vec3 x = cross(Vec3{0, 1, 0}, b.dir);
        x = length(x) > 1e-4f ? x * (1.0f / length(x)) : Vec3{1, 0, 0};
        const Vec3 y = cross(b.dir, x);
        const Vec3 p = b.previous_pos + (b.pos - b.previous_pos) * std::clamp(interpolation, 0.0f, 1.0f);
        out.push_back({chunk, model, {x[0], x[1], x[2], 0, y[0], y[1], y[2], 0,
                                     b.dir[0], b.dir[1], b.dir[2], 0, p[0], p[1], p[2], 1}});
    }
    return out;
}

std::vector<SoundEvent> WeaponEffects::take_blast_sounds() {
    std::vector<SoundEvent> out;
    out.swap(blast_sounds_);
    return out;
}
void WeaponEffects::glow(const Vec3& pos, const Vec3& color01, float radius, int life) {
    auto byte = [](float c) { return std::uint8_t(std::lround(std::clamp(c, 0.0f, 1.0f) * 255.0f)); };
    lights_.create(pos, radius, byte(color01[0]), byte(color01[1]), byte(color01[2]), 1.0f, life);
}
void WeaponEffects::muzzle_flash(const Vec3& pos, const WeaponDef& def, int player_slot) {
    if (player_slot < 0 || player_slot >= int(muzzle_flash_added_.size())) return;
    // Called every drawn frame while the flash shows: keep one draw of the variation per shot, and re-draw it
    // about 30 times a second under sustained fire so automatic weapons flicker.
    HeldFlash& held = held_flashes_[std::size_t(player_slot)];
    const auto now = std::chrono::steady_clock::now();
    const bool reroll = !held.set || now - held.rolled > std::chrono::milliseconds(33);
    held.pos = pos;
    held.color = {def.flash_r / 255.0f, def.flash_g / 255.0f, def.flash_b / 255.0f};
    held.at = now;
    held.set = true;
    if (reroll) roll_flash(held);
    if (muzzle_flash_added_[std::size_t(player_slot)]) return;
    muzzle_flash_added_[std::size_t(player_slot)] = true;
    lights_.muzzle(pos, 5.0f, def.flash_r, def.flash_g, def.flash_b);
}
std::vector<WorldLight> WeaponEffects::world_lights() const {
    constexpr float kIntensity = 0.6f;   // vertex-colour units per unit of light colour * brightness
    constexpr float kFlashRadius = 5.0f, kFlashBrightness = 2.0f;   // Player_MuzzleFlash
    constexpr std::chrono::duration<float> kFlashHold{0.07f};
    std::vector<WorldLight> out;
    for (std::size_t i = map_light_count_; i < lights_.size(); ++i) {
        const DynamicLight& l = lights_.at(i);
        if (!l.enabled || l.type == 1) continue;   // type 1 = muzzle flashes, taken from held_flashes_ below
        const float scale = kIntensity * l.brightness / 255.0f;
        out.push_back({l.position, l.radius, {l.r * scale, l.g * scale, l.b * scale}});
    }
    const auto now = std::chrono::steady_clock::now();
    auto held = [&](const HeldFlash& f) {
        const float age = std::chrono::duration<float>(now - f.at) / kFlashHold;
        if (f.set && age < 1.0f)
            out.push_back({f.pos, kFlashRadius * f.reach,
                           Vec3{f.color[0], f.color[1], f.color[2] * f.warmth} *
                               (kIntensity * kFlashBrightness * f.gain * (1.0f - age))});
    };
    for (const HeldFlash& f : held_flashes_) held(f);
    for (const HeldFlash& f : drone_flashes_) held(f);
    return out;
}
void WeaponEffects::roll_flash(HeldFlash& flash) {
    std::uniform_real_distribution<float> gain(0.7f, 1.3f), reach(0.88f, 1.12f), warmth(0.9f, 1.0f);
    flash.gain = gain(flash_rng_);
    flash.reach = reach(flash_rng_);
    flash.warmth = warmth(flash_rng_);   // blue scale: a touch warmer or cooler shot to shot
    flash.rolled = std::chrono::steady_clock::now();
}
void WeaponEffects::track_drone_shots(const drone::DroneSystem& drones) {
    const auto now = std::chrono::steady_clock::now();
    std::erase_if(drone_flashes_, [&](const HeldFlash& f) { return now - f.at > std::chrono::seconds(1); });
    for (const auto& dp : drones.drones()) {
        const drone::Drone& d = *dp;
        auto [it, fresh] = drone_shots_.try_emplace(&d, d.shots_fired);
        const bool fired = !fresh && d.shots_fired > it->second;
        it->second = d.shots_fired;
        if (!fired || d.hidden || drone_flashes_.size() >= 16) continue;
        Vec3 color{1.0f, 0.85f, 0.5f};
        if (d.weapon >= 0 && d.weapon < int(WeaponTable::kWeaponCount)) {
            const WeaponDef& def = table_.weapon(d.weapon);
            if (def.flash_r || def.flash_g || def.flash_b)
                color = {def.flash_r / 255.0f, def.flash_g / 255.0f, def.flash_b / 255.0f};
        }
        // d.pos is chest height; the gun is held about half a unit ahead of it.
        const Vec3 muzzle = d.pos + Vec3{std::sin(d.yaw) * 0.55f, 0.25f, std::cos(d.yaw) * 0.55f};
        HeldFlash flash{muzzle, color, now, true};
        roll_flash(flash);
        drone_flashes_.push_back(flash);
    }
}
CharacterLighting WeaponEffects::lighting_at(const Vec3& pos, float radius) const {
    CharacterLighting out;
    out.lights = lights_.lights_for(pos, radius);
    return out;
}

void WeaponEffects::draw(const Camera& cam, float aspect, CharacterRenderer& chars,
                         const std::vector<Projectile>& projectiles, float interpolation) {
    interpolation = std::clamp(interpolation, 0.0f, 1.0f);
    auto lerp_pos = [interpolation](const Vec3& a, const Vec3& b) { return a + (b - a) * interpolation; };
    const Vec3 f = cam.forward(), r = cam.right(), u = cross(r, f);
    const Mat4 vp = mul(perspective(cam.fovy, aspect, 0.05f, 2000.0f), cam.view());

    // Pass 1: live projectiles with a model (grenades, rockets, mines, darts) under opaque state.
    glDepthMask(GL_TRUE);
    glDisable(GL_BLEND);
    for (const Projectile& b : projectiles) {
        const WeaponDef& def = table_.weapon(b.weapon);
        if (def.projectile_gfx == 0 || def.projectile_gfx == 0xFFFFFFFF) continue;
        const SkinDef* skin = bank_.skin(def.projectile_gfx);
        if (!skin) continue;
        auto it = model_palettes_.find(skin->hash);
        if (it == model_palettes_.end()) {
            const Skeleton* sk = bank_.skeleton(std::uint16_t(skin->skeleton));
            if (!sk) continue;
            it = model_palettes_.emplace(skin->hash, bind_palette(*skin, *sk)).first;
        }
        const Vec3 pos = lerp_pos(b.previous_pos, b.pos);
        const Vec3 z = {b.dir[0], b.dir[1], b.dir[2]};
        Vec3 x = cross(Vec3{0, 1, 0}, z);
        if (length(x) < 1e-4f) x = {1, 0, 0};
        x = x * (1.0f / length(x));
        const Vec3 y = cross(z, x);
        const Mat4 model = {x[0], x[1], x[2], 0, y[0], y[1], y[2], 0, z[0], z[1], z[2], 0,
                            pos[0], pos[1], pos[2], 1};
        chars.draw(cam, aspect, *skin, it->second, model, 0, {}, lighting_at(pos, 2.0f));
    }
    // Pass 2: tracers in open air (LESS occludes them behind walls correctly).
    glDepthFunc(GL_LESS);
    quads_.set_additive(true);
    glDepthMask(GL_FALSE);
    for (const auto& beam : beams_) {
        const Vec3 span = beam.to - beam.from;
        const float size = length(span);
        if (size < .001f) continue;
        const Vec3 centre = (beam.from + beam.to) * .5f;
        const Vec3 side = cross(span, centre - cam.eye);
        const float width = length(side);
        const Vec3 right = width > .001f ? side * (1.0f / width) : r;
        const Vec3 axis = span * (1.0f / size);
        if (beam.mounted) {
            // The mounted weapon's lazer_Big texture has a blue-white core.
            quads_.draw(vp, centre, right, axis, .38f, size, {.45f, .8f, 1.0f, .37f});
            quads_.draw(vp, centre, right, axis, .09f, size, {.83f, .96f, 1.0f, .88f});
        } else {
            quads_.draw(vp, centre, right, axis, .018f, size, {1.0f, .12f, .025f, .85f});
        }
    }
    for (const Projectile& b : projectiles) {
        const WeaponDef& def = table_.weapon(b.weapon);
        if ((def.flags2 & (wf2::kTracerAll | wf2::kTracer)) == 0) continue;
        quads_.draw(vp, lerp_pos(b.previous_pos, b.pos), r, u, 0.07f, 0.07f, {1.0f, 0.9f, 0.6f, 0.8f},
                    quads_.soft_dot());
    }
    // Projectile lights are updated once by tick(), not once per render frame.
    // Pass 3: surface effects. Impact points sit exactly on the wall that stopped them and the projection
    // (near 0.05, far 2000) cannot resolve centimetre offsets there, so glows (blast, sparks) skip the depth
    // test entirely while decals and smoke stay LEQUAL-tested against their own surface.
    quads_.set_additive(true);
    glDisable(GL_DEPTH_TEST);
    for (const Blast& b : blasts_) {
        const float age = b.previous_age + (b.age - b.previous_age) * interpolation;
        const float k = age / b.ttl;
        const float size = b.size0 + (b.size1 - b.size0) * k;
        auto c = b.color;
        c[3] *= 1.0f - k;
        quads_.draw(vp, b.pos, r, u, size, size, c, quads_.soft_dot());
    }
    for (const Puff& p : puffs_) {
        if (!p.additive) continue;   // sparks join the blast above (no depth test)
        const float age = p.previous_age + (p.age - p.previous_age) * interpolation;
        const float fade = 1.0f - age / p.ttl;
        const float size = p.previous_size + (p.size - p.previous_size) * interpolation;
        auto c = p.color;
        c[3] *= fade;
        const unsigned tex = upload(p.gfx);
        quads_.draw(vp, lerp_pos(p.previous_pos, p.pos), r, u, size, size, c, tex ? tex : quads_.soft_dot());
    }
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LEQUAL);
    quads_.set_additive(false);
    glEnable(GL_POLYGON_OFFSET_FILL);
    glPolygonOffset(-2.0f, -4.0f);
    for (const Decal& d : decals_) {
        Vec3 t = cross(d.normal, std::fabs(d.normal[1]) > 0.9f ? r : Vec3{0, 1, 0});
        t = t * (1.0f / std::max(length(t), 1e-4f));
        const Vec3 b = cross(d.normal, t);
        const float age = d.previous_age + (d.age - d.previous_age) * interpolation;
        const float fade = 1.0f - age / d.ttl;
        // The depth buffer cannot tell a mark from its wall at a distance, least of all on a wall seen
        // at an angle, and the mark flickered out. Drawing it a little nearer along the line of sight
        // (0.4% of its distance) fixes the depth without moving it on screen.
        const Vec3 to_eye = cam.eye - d.pos;
        const Vec3 pos = d.pos + to_eye * std::min(0.004f, 0.3f / std::max(length(to_eye), 1e-3f));
        if (d.art >= 0 && impact_texture() != 0) {
            const Vec3 tt = t * std::cos(d.turn) + b * std::sin(d.turn), bb = cross(d.normal, tt);
            // A mark stays whole for most of its life and fades over the last fifth.
            quads_.draw(vp, pos, tt, bb, d.size, d.size, {d.light, d.light, d.light, std::min(1.0f, fade * 5.0f)}, impact_texture(),
                        impact_uv(d.art));
        } else if (const unsigned tex = upload(d.gfx)) quads_.draw(vp, pos, t, b, d.size, d.size, {1, 1, 1, 0.9f * fade}, tex);
        else quads_.draw(vp, pos, t, b, d.size, d.size, {0.04f, 0.04f, 0.04f, 0.7f * fade}, quads_.soft_dot());
    }
    glDisable(GL_POLYGON_OFFSET_FILL);
    for (const Puff& p : puffs_) {
        if (p.additive) continue;
        const float age = p.previous_age + (p.age - p.previous_age) * interpolation;
        const float fade = 1.0f - age / p.ttl;
        const float size = p.previous_size + (p.size - p.previous_size) * interpolation;
        auto c = p.color;
        c[3] *= fade;
        const unsigned tex = upload(p.gfx);
        quads_.draw(vp, lerp_pos(p.previous_pos, p.pos), r, u, size, size, c, tex ? tex : quads_.soft_dot());
    }
    // Enhanced impact pieces: depth-tested (a spark behind a pillar is hidden), the solid ones first.
    for (int pass = 0; pass < 2 && !pieces_.empty(); ++pass) {
        quads_.set_additive(pass == 1);
        for (const Piece& p : pieces_) {
            if (p.additive != (pass == 1)) continue;
            const float age = p.previous_age + (p.age - p.previous_age) * interpolation;
            const float k = std::clamp(age / p.ttl, 0.0f, 1.0f);
            auto c = p.color;
            c[3] *= p.additive || p.grow > 0 ? 1.0f - k : std::min(1.0f, (1.0f - k) * 4.0f);   // thrown pieces fade late
            const float size = p.size + p.grow * (age - p.age);
            const Vec3 x = r * std::cos(p.turn) + u * std::sin(p.turn), y = u * std::cos(p.turn) - r * std::sin(p.turn);
            if (p.art >= 0 && impact_texture() != 0)
                quads_.draw(vp, lerp_pos(p.previous_pos, p.pos), x, y, size, size, c, impact_texture(), impact_uv(p.art));
            else
                quads_.draw(vp, lerp_pos(p.previous_pos, p.pos), x, y, size, size, c, quads_.soft_dot());
        }
    }
    glDepthMask(GL_TRUE);
    quads_.set_additive(false);
    glDisable(GL_BLEND);
    glDepthFunc(GL_LESS);
}

}  // namespace nf

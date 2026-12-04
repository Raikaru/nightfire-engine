#include "driving/particles.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <vector>
#include <string_view>
#include <span>
#include <array>

#include "driving/drive_session.hpp"
#include "driving/mission.hpp"
#include "driving/vehicle.hpp"

namespace nf::driving {

ParticleSystem::Config ParticleSystem::Config::for_archive(std::string_view viv) {
    Config config;
    config.snow = viv == "MIS3" || viv == "MIS4" || viv == "RACE";
    config.underwater = viv == "MIS11";
    return config;
}

namespace {

constexpr float kDt = 1.0f / 60.0f;
constexpr std::size_t kMaxParticles = 1024;
// BulletStreakSpeed and BulletStreakLength for the snowmobile's gun (snow1a_mis3.tun).
constexpr float kTracerSpeed = 130.0f, kTracerLength = 2.5f;
// File alpha to 0..255. The game's data preparation halves it (255 -> about half opaque); whether its
// vertex program doubles it back was not read, so this is the value as read.
constexpr float kEffectAlpha = 0.5f;

// Deterministic wobble (no RNG: headless shots stay identical run to run).
float wobble(std::uint64_t tick, std::uint64_t salt) {
    std::uint64_t x = tick * 6364136223846793005ull + salt * 1442695040888963407ull;
    x ^= x >> 29;
    x *= 0xBF58476D1CE4E5B9ull;
    x ^= x >> 32;
    return float(x % 1000) * (1.0f / 500.0f) - 1.0f;
}

Vec3 smoke_colour(Surface surface) {
    switch (surface) {
        case Surface::Dirt:
        case Surface::Gravel:
        case Surface::Grass: return {0.55f, 0.48f, 0.40f};
        case Surface::Snow:
        case Surface::Ice: return {0.92f, 0.93f, 0.95f};
        default: return {0.72f, 0.72f, 0.73f};
    }
}

}  // namespace

void ParticleSystem::spawn(const Vec3& pos, const Vec3& vel, float life, float size, float growth,
                           const Vec3& colour, float alpha, float gravity, Image image, const Vec3& streak) {
    if (particles_.size() >= kMaxParticles) return;
    Particle p;
    p.pos = pos;
    p.vel = vel;
    p.life = p.max_life = life;
    p.size = size;
    p.growth = growth;
    p.colour = colour;
    p.alpha = alpha;
    p.gravity = gravity;
    p.image = image;
    p.streak = streak;
    particles_.push_back(p);
}

void ParticleSystem::burst_explosion(const Vec3& centre, float scale) {
    const std::uint64_t count = scale > 2.0f ? 34 : 14;
    for (std::uint64_t i = 0; i < count; ++i) {
        const Vec3 spread{wobble(ticks_, 67 + i), wobble(ticks_, 103 + i), wobble(ticks_, 147 + i)};
        const Vec3 offset = spread * scale;
        const float lift = 1.5f + 0.6f * scale;
        const float variation = 0.78f + 0.53f * std::abs(spread[1]);
        spawn(centre + offset, offset * 2.7f + Vec3{0, lift, 0},
              (0.51f + 0.06f * scale) * variation, 0.85f * scale, 2.5f * scale,
              {1.0f, 0.47f + 0.23f * variation, 0.13f}, 0.97f, 2.5f);
        spawn(centre + offset * 0.85f, offset * 0.55f + Vec3{0, lift, 0},
              (1.75f + 0.51f * scale) * variation, 0.60f * scale, 1.25f * scale,
              {0.24f, 0.225f, 0.22f}, 0.65f, -0.3f);
        spawn(centre + offset * 0.45f, spread * (3.5f + 2.6f * scale) + Vec3{0, lift * 1.5f, 0},
              0.95f * variation, 0.06f + 0.045f * scale, -0.06f,
              {1.0f, 0.72f, 0.23f}, 1.0f, 11.0f);
    }
}

namespace {

// One `gp` emitter of a gallery effect (244-byte key, GenericParticleData from +48). Speeds are metres per
// 60 Hz tick, sizes half-widths in metres, gravity in the file's units (x127/4096 per tick squared),
// rotation in turns, colours A, R, G, B at birth, half life and death.
struct Emitter {
    int count, cell_x, cell_y, cell, life, delay;
    bool additive;
    float size_start, size_end, speed, speed_var, side_x, side_z, spread_x, spread_z, drag, gravity,
          gravity_var, turns;
    std::array<float, 12> argb;
};
struct Effect {
    std::string_view name;
    std::span<const Emitter> emitters;
};

// Copied from `sav_gall1.gal` (MISC.VIV); the port does not parse the gallery yet. The velocity-aligned
// streak emitters, debris chunks, glares and the dynamic light are left out.
constexpr Emitter kSnowSpecific[] = {
    {7, 64, 64, 64, 140, 0, false, 1.78f, 3.56f, 0.134f, 0.085f, 0.110f, 0.146f, 0, 0, 0.936f, -0.0513f, 0.0244f, 0.5f, {255, 80, 52, 33, 118, 42, 42, 42, 0, 10, 10, 10}},
    {9, 64, 64, 64, 110, 0, false, 0.66f, 3.52f, 0.037f, 0.110f, 0.122f, 0.134f, 0, 0, 0.929f, -0.0244f, 0.0244f, 0.5f, {255, 73, 54, 33, 95, 40, 40, 40, 0, 36, 36, 36}},
    {4, 0, 0, 64, 70, 0, false, 0.44f, 3.08f, 0.098f, 0.110f, 0.146f, 0.146f, 0.05f, 0.05f, 0.936f, -0.015f, 0, 0.4f, {255, 213, 142, 210, 255, 223, 201, 200, 0, 73, 48, 33}},
    {4, 64, 0, 64, 65, 0, false, 0.66f, 3.08f, 0.085f, 0.085f, 0.159f, 0.171f, 0.05f, 0.05f, 0.865f, -0.122f, 0, 0.22f, {255, 226, 191, 165, 193, 255, 255, 255, 0, 134, 134, 134}},
    {17, 0, 0, 64, 70, 0, false, 0.66f, 2.86f, 0.037f, 0.103f, 0.115f, 0.115f, 0.090f, 0.077f, 0.936f, -0.015f, 0, -0.41f, {255, 236, 193, 228, 124, 255, 255, 255, 0, 78, 61, 61}},
    {6, 160, 192, 32, 116, 0, false, 0.07f, 0, 0.134f, 0.146f, 0.244f, 0.220f, 0.05f, 0.05f, 0.95f, 0.1463f, 0.0488f, 1, {255, 253, 255, 217, 255, 255, 255, 255, 0, 206, 206, 206}},
    {7, 64, 0, 64, 50, 0, true, 0.44f, 2.20f, 0.085f, 0.098f, 0.183f, 0.183f, 0.05f, 0.05f, 0.922f, -0.018f, 0, 0.22f, {255, 226, 191, 165, 193, 255, 255, 255, 0, 134, 134, 134}},
    {6, 160, 192, 32, 119, 0, false, 0.10f, 0, 0.171f, 0.146f, 0.195f, 0.195f, 0.03f, 0.03f, 0.95f, 0.1463f, 0.0732f, 0.463f, {255, 220, 128, 44, 255, 255, 255, 255, 0, 206, 206, 206}},
    {27, 0, 224, 32, 40, 0, false, 0.89f, 0.89f, 0.077f, 0.180f, 0.231f, 0.269f, 0, 0, 0.95f, 0.2308f, 0, 0, {255, 235, 233, 224, 114, 255, 255, 255, 0, 255, 255, 255}},
};
constexpr Emitter kExSmall[] = {
    {7, 192, 192, 64, 120, 0, false, 0.88f, 3.30f, 0.134f, 0.085f, 0.110f, 0.146f, 0, 0, 0.936f, -0.01f, 0.0244f, 0.5f, {255, 80, 52, 33, 146, 42, 42, 42, 0, 10, 10, 10}},
    {9, 192, 192, 64, 110, 0, false, 0.66f, 3.52f, 0.037f, 0.110f, 0.122f, 0.134f, 0, 0, 0.929f, -0.0244f, 0.0244f, 0.5f, {255, 73, 54, 33, 149, 40, 40, 40, 0, 36, 36, 36}},
    {4, 128, 0, 64, 70, 0, false, 0.44f, 3.08f, 0.098f, 0.110f, 0.146f, 0.146f, 0, 0, 0.936f, -0.015f, 0, 0.4f, {255, 213, 142, 210, 255, 223, 201, 200, 0, 73, 48, 33}},
    {4, 64, 0, 64, 65, 0, false, 0.66f, 3.08f, 0.085f, 0.085f, 0.159f, 0.171f, 0, 0, 0.865f, -0.122f, 0, 0.22f, {255, 226, 191, 165, 193, 255, 255, 255, 0, 134, 134, 134}},
    {5, 128, 0, 64, 70, 0, false, 0.66f, 2.86f, 0.037f, 0.098f, 0.134f, 0.146f, 0, 0, 0.936f, -0.015f, 0, 0.5f, {255, 236, 193, 228, 193, 255, 255, 255, 0, 78, 61, 61}},
    {6, 160, 192, 32, 116, 0, false, 0.12f, 0, 0.134f, 0.146f, 0.244f, 0.220f, 0, 0, 0.95f, 0.1463f, 0.0488f, 1, {255, 253, 255, 217, 255, 255, 255, 255, 0, 206, 206, 206}},
    {4, 64, 0, 64, 50, 0, true, 0.44f, 2.20f, 0.085f, 0.098f, 0.183f, 0.183f, 0, 0, 0.922f, -0.018f, 0, 0.22f, {255, 226, 191, 165, 193, 255, 255, 255, 0, 134, 134, 134}},
    {6, 160, 192, 32, 119, 0, false, 0.15f, 0, 0.171f, 0.146f, 0.195f, 0.195f, 0, 0, 0.95f, 0.1463f, 0.0732f, 0.463f, {255, 220, 128, 44, 255, 255, 255, 255, 0, 206, 206, 206}},
};
constexpr Emitter kSnowBridge[] = {
    {8, 64, 64, 64, 300, 0, false, 7.78f, 12.7f, 0.731f, 0.5f, 0.256f, 0.256f, 0.423f, 0.423f, 0.934f, -0.01f, 0.0244f, 0.5f, {255, 80, 52, 33, 85, 42, 42, 42, 0, 10, 10, 10}},
    {4, 64, 64, 64, 200, 0, false, 9.78f, 12.7f, 0.628f, 0.333f, 0.692f, 0.641f, 0, 0, 0.929f, -0.0244f, 0.0244f, 0.5f, {209, 73, 54, 33, 111, 40, 40, 40, 0, 36, 36, 36}},
    {5, 0, 0, 64, 70, 60, false, 4.89f, 10.2f, 0.654f, 0.449f, 0.256f, 0.218f, 0.32f, 0.295f, 0.936f, -0.015f, 0, 0.4f, {216, 213, 142, 210, 229, 223, 201, 200, 0, 73, 48, 33}},
    {5, 64, 0, 64, 65, 0, false, 6.22f, 10.2f, 0.718f, 0.577f, 0.282f, 0.231f, 0.05f, 0.05f, 0.912f, -0.122f, 0, 0.22f, {160, 181, 105, 30, 147, 222, 207, 124, 0, 37, 37, 37}},
    {15, 0, 0, 64, 99, 0, true, 4.44f, 8.22f, 0.59f, 0.231f, 0.5f, 0.538f, 0.859f, 0.769f, 0.929f, -0.015f, 0, 0.5f, {173, 236, 193, 228, 118, 238, 177, 51, 0, 78, 61, 61}},
    {7, 160, 192, 32, 78, 0, false, 0.223f, 0, 0.641f, 0.134f, 0.333f, 0.359f, 0.05f, 0.05f, 0.95f, 0.1463f, 0.06097f, 1, {255, 253, 255, 217, 255, 255, 255, 255, 0, 206, 206, 206}},
    {6, 0, 64, 32, 49, 0, true, 2.89f, 6.22f, 0.436f, 0.423f, 0.295f, 0.269f, 0.122f, 0.171f, 0.934f, -0.018f, 0, 0.22f, {255, 221, 221, 221, 131, 110, 110, 110, 0, 0, 0, 0}},
    {4, 160, 192, 32, 102, 0, false, 0.223f, 0.443f, 0.449f, 0.11f, 0.513f, 0.449f, 0.03f, 0.03f, 0.949f, 0, 0.07317f, 0.463f, {255, 220, 128, 44, 137, 255, 255, 255, 0, 206, 206, 206}},
};
constexpr Effect kEffects[] = {
    {"snowspecificexplosion", kSnowSpecific}, {"Ex_Small", kExSmall}, {"snowbridgeexplosion", kSnowBridge},
};

}  // namespace

bool ParticleSystem::spawn_effect(std::string_view name, const Vec3& origin) {
    const auto effect = std::ranges::find(kEffects, name, &Effect::name);
    if (effect == std::end(kEffects)) return false;
    for (const Emitter& e : effect->emitters) {
        // A one-shot emitter releases round(count / 2) on each of its first two frames, less the first.
        const int total = e.count >= 20 ? e.count : 2 * int(std::lround(e.count * 0.5f)) - 1;
        for (int i = 0; i < total; ++i) {
            const auto roll = [&] { return wobble(++effect_seed_, 911); };   // uniform in -1..1
            FxParticle p;
            p.pos = origin + Vec3{roll() * e.spread_x, 0, roll() * e.spread_z};
            // The emitter's main axis is world up for a script explosion.
            p.vel = Vec3{roll() * e.side_x, e.speed + roll() * e.speed_var, roll() * e.side_z};
            p.drag = e.drag;
            p.fall = std::round((e.gravity + roll() * e.gravity_var) * 127.0f) / 4096.0f;
            p.life = p.max_life = e.life;
            p.delay = e.delay;
            p.size_start = e.size_start;
            p.size_end = e.size_end;
            p.turn = roll() * e.turns * 2.0f * 3.14159265f;
            p.argb = e.argb;
            p.u0 = (float(e.cell_x) + 0.5f) / 256.0f;
            p.v0 = (float(e.cell_y) + 0.5f) / 256.0f;
            p.uv = (float(e.cell) - 0.5f) / 256.0f;
            p.additive = e.additive;
            if (effects_.size() < 1024) effects_.push_back(p);
        }
    }
    return true;
}

std::vector<ParticleSystem::FxSprite> ParticleSystem::effect_sprites() const {
    std::vector<FxSprite> out;
    out.reserve(effects_.size());
    for (const FxParticle& p : effects_) {
        if (p.delay > 0) continue;
        const float left = float(p.life) / float(p.max_life);   // 1 at birth, 0 at death
        // Colour runs birth -> half life -> death. Tint is the file value over 256 and alpha over 512, as
        // the game's data preparation scales them.
        const float k = left > 0.5f ? (1.0f - left) * 2.0f : (0.5f - left) * 2.0f;
        const std::size_t a = left > 0.5f ? 0 : 4;
        const auto mix = [&](std::size_t c) { return p.argb[a + c] + (p.argb[a + 4 + c] - p.argb[a + c]) * k; };
        const auto byte = [](float v) { return std::uint32_t(std::clamp(v, 0.0f, 255.0f)); };
        const std::uint32_t rgba = byte(mix(1)) | byte(mix(2)) << 8 | byte(mix(3)) << 16 |
                                   byte(mix(0) * kEffectAlpha) << 24;
        out.push_back({p.pos, p.size_end + left * (p.size_start - p.size_end), left * p.turn, rgba,
                       p.u0, p.v0, p.uv, p.additive});
    }
    return out;
}

void ParticleSystem::add_tracer(const Vec3& from, const Vec3& to) {
    const Vec3 ray = to - from;
    const float reach = length(ray);
    if (reach > 0.5f) tracers_.push_back({from, ray * (1.0f / reach), reach, 0});
}

std::vector<ParticleSystem::Tracer> ParticleSystem::tracers() const {
    std::vector<Tracer> out;
    for (const TracerState& t : tracers_) {
        const float head = std::min(t.reach, kTracerSpeed * float(t.age) * kDt + kTracerLength);
        out.push_back({t.from + t.dir * head, t.from + t.dir * std::max(0.0f, head - kTracerLength)});
    }
    return out;
}

void ParticleSystem::burst_prop_debris(const Vec3& center, const Vec3& direction, bool glass, float width, float height) {
    const Vec3 lateral = cross(Vec3{0, 1, 0}, direction);
    const Vec3 colour = glass ? Vec3{0.60f, 0.83f, 1.0f} : Vec3{0.58f, 0.31f, 0.14f};
    for (std::uint64_t i = 0; i < (glass ? 65u : 26u); ++i) {
        const float across = wobble(ticks_, 100 + i);
        const float up = wobble(ticks_, 170 + i);
        const float scatter = wobble(ticks_, 237 + i);
        const Vec3 origin = center + lateral * (across * width) + Vec3{0, up * height, 0};
        const Vec3 velocity = direction * (5.0f + scatter * 4.0f) +
            lateral * (across * 4.8f) + Vec3{0, 2.7f + up * 2.0f, 0};
        spawn(origin, velocity, 0.45f + std::abs(scatter) * 0.85f,
              glass ? 0.072f : 0.12f, 0, colour, 0.94f, 10.0f);
    }
}

void ParticleSystem::tick(const DriveSession& session, const Mission& mission) {
    ++ticks_;
    // RParticleSystem::UpdateBlock: pos += vel, vel *= drag, vel.y -= fall, one tick of life.
    for (FxParticle& p : effects_) {
        if (p.delay > 0) {
            --p.delay;
            continue;
        }
        p.pos = p.pos + p.vel;
        p.vel = p.vel * p.drag;
        p.vel[1] -= p.fall;
        --p.life;
    }
    std::erase_if(effects_, [](const FxParticle& p) { return p.life <= 0; });
    for (TracerState& t : tracers_) ++t.age;
    std::erase_if(tracers_, [](const TracerState& t) {
        return t.age > 60 || kTracerSpeed * float(t.age) * kDt >= t.reach;
    });
    const auto impacts = session.track_impacts();
    for (std::size_t i = 0; i < impacts.size(); ++i) {
        if (impacts[i].age != 0) continue;
        const auto& prop = session.track_props()[i];
        const Vec3 center = transform_point(prop.placement, (prop.bounds_min + prop.bounds_max) * 0.5f);
        const Vec3 half = (prop.bounds_max - prop.bounds_min) * 0.5f;
        burst_prop_debris(center, impacts[i].direction, prop.glass, std::max(half[0], half[2]), half[1]);
    }
    if (!mission.island_finale()) tick_vehicle(session, mission, kDt);
    tick_projectiles(mission);
    const auto& camera = mission.island_camera();
    tick_ambient(camera && mission.island_finale() ? camera->eye : session.camera_pose().eye);
    for (auto it = particles_.begin(); it != particles_.end();) {
        it->life -= kDt;
        if (it->life <= 0) {
            it = particles_.erase(it);
            continue;
        }
        it->vel[1] -= it->gravity * kDt;
        it->vel = it->vel * (1.0f - 0.6f * kDt);
        it->pos += it->vel * kDt;
        ++it;
    }
}

void ParticleSystem::tick_vehicle(const DriveSession& session, const Mission& mission, float dt) {
    const Vec3 pos = session.player_position();
    const Vec3 fwd = session.player_forward();
    const float speed = session.player_speed();
    const float damage = mission.hud().damage01;

    if (session.kind() == PlayerKind::Car) {
        const Vehicle& vehicle = session.vehicle();
        if (mission.hud().smoke_time > 0.0f && ticks_ % 2 == 0) {
            // Q-Smoke fills the road behind the exhaust while the screen is on.
            const Vec3 right{fwd[2], 0, -fwd[0]};
            const Vec3 tail = pos - fwd * 2.9f + Vec3{0, 0.28f, 0};
            for (float side : {-1.0f, 1.0f}) {
                const Vec3 at = tail + right * (0.48f * side);
                const Vec3 drift = right * (0.65f * side) + Vec3{0, 0.6f + wobble(ticks_, 2) * 0.3f, 0};
                spawn(at, drift, 5.8f, 0.60f, 1.45f, {0.78f, 0.79f, 0.81f}, 0.42f, -0.08f);
            }
        }
        if (const auto& scrape = vehicle.wall_scrape(); scrape && ticks_ % 3 == 0) {
            const Vec3 drift = fwd * (speed * 0.18f) + scrape->normal * 1.5f + Vec3{0, 2.0f, 0};
            spawn(scrape->point + scrape->normal * 0.06f, drift, 0.22f, 0.055f, -0.13f,
                  {1.0f, 0.72f, 0.28f}, 0.90f, 9.0f);
        }
        // Exhaust puffs behind the tail (tailpipe layout unknown: rear centre, clear
        // of the body box so depth testing cannot swallow them [INFERENCE]).
        exhaust_budget_ += (5.0f + 20.0f * vehicle.throttle()) * dt;
        while (exhaust_budget_ >= 1.0f) {
            exhaust_budget_ -= 1.0f;
            const Vec3 rear = pos - fwd * 2.8f + Vec3{0, 0.35f, 0};
            const Vec3 jitter{wobble(ticks_, 1) * 0.3f, 0.8f + wobble(ticks_, 2) * 0.3f, wobble(ticks_, 3) * 0.3f};
            spawn(rear, jitter, 2.0f, 0.22f, 1.00f, {0.55f, 0.55f, 0.56f}, 0.45f, -0.6f);
        }
        // Tyre smoke at slipping wheels, tinted by surface.
        for (int w = 0; w < 4; ++w) {
            const WheelPose& wp = vehicle.wheels()[w];
            if (!wp.in_contact || wp.slip < 0.4f) continue;
            smoke_budget_ += 30.0f * wp.slip * dt;
            while (smoke_budget_ >= 1.0f) {
                smoke_budget_ -= 1.0f;
                const Mat4 hub = session.wheel_matrix(w);
                const Vec3 at{hub[12], hub[13] - vehicle.params().wheel_radius * 0.8f, hub[14]};
                const Vec3 drift{-fwd[0] * speed * 0.2f, 1.0f, -fwd[2] * speed * 0.2f};
                spawn(at, drift, 1.8f, 0.30f, 1.00f, smoke_colour(wp.surface), 0.40f, -0.4f);
            }
        }
    } else if (session.kind() == PlayerKind::Sled) {
        // Snow spray thrown up behind the skis at speed.
        if (speed > 8.0f) {
            spray_budget_ += 25.0f * dt;
            while (spray_budget_ >= 1.0f) {
                spray_budget_ -= 1.0f;
                const Vec3 rear = pos - fwd * 2.3f + Vec3{wobble(ticks_, 4) * 0.8f, 0.6f, 0};
                const Vec3 up{-fwd[0] * speed * 0.15f, 2.0f + speed * 0.05f, -fwd[2] * speed * 0.15f};
                spawn(rear, up, 1.2f, 0.25f, 0.90f, {0.93f, 0.94f, 0.96f}, 0.45f, 2.5f);
            }
        }
    } else if (session.kind() == PlayerKind::Sub) {
        tick_sub_wake(session, speed, dt);
    }
    // Damage smoke from the hood once beaten up.
    if (damage > 0.45f && session.kind() != PlayerKind::Fly) {
        damage_budget_ += 15.0f * damage * dt;
        while (damage_budget_ >= 1.0f) {
            damage_budget_ -= 1.0f;
            const Vec3 hood = pos + fwd * 1.5f + Vec3{0, 1.0f, 0};
            spawn(hood, {0, 1.5f, 0}, 2.5f, 0.40f, 1.00f, {0.16f, 0.16f, 0.17f}, 0.50f, -0.5f);
        }
    }
}

void ParticleSystem::tick_sub_wake(const DriveSession& session, float speed, float dt) {
    const float metres_per_second = std::abs(speed);
    const float flow = std::clamp(metres_per_second / 10.0f, 0.0f, 1.0f);
    if (flow < 0.035f) return;
    const float wash_strength = flow * (1.0f - 0.40f * std::clamp((metres_per_second - 10.0f) / 15.0f, 0.0f, 1.0f));
    const float downstream = speed < 0 ? -1.0f : 1.0f;
    const Vec3 tint{0.96f, 0.98f, 1.0f};
    spray_budget_ += (7.0f + 25.0f * flow) * dt;
    while (spray_budget_ >= 1.0f) {
        spray_budget_ -= 1.0f;
        const auto props = session.sub_propeller_wakes();
        for (std::size_t i = 0; i < props.size(); ++i) {
            const auto& socket = props[i];
            if (length(socket.direction) < 0.5f) continue;
            const float jitter = wobble(ticks_, 31 + i);
            const Vec3 aft = socket.direction * downstream;
            const Vec3 rise{jitter * 0.30f, 0.35f + 0.14f * jitter, wobble(ticks_, 59 + i) * 0.30f};
            if (i % 2 == ticks_ % 2)
                spawn(socket.position, aft * (1.2f + 1.9f * flow) + rise, 0.59f + 0.12f * jitter,
                      0.075f + 0.045f * flow, 0.06f, tint, 0.44f * wash_strength, -0.40f, Image::Bubble);
            spawn(socket.position + aft * 0.14f, aft * 1.25f, 0.42f, 0.24f + 0.19f * flow, 0.31f,
                  tint, 0.62f * wash_strength, -0.02f, Image::PropWash, aft * (0.5f + flow * 1.05f));
        }
    }
    fin_budget_ += (5.0f + 17.0f * flow) * dt;
    while (fin_budget_ >= 1.0f) {
        fin_budget_ -= 1.0f;
        const auto fins = session.sub_fin_wakes();
        for (std::size_t i = 0; i < fins.size(); ++i) {
            const auto& socket = fins[i];
            if (length(socket.direction) < 0.5f) continue;
            const Vec3 aft = socket.direction * downstream;
            // Side planes produce the two readable trails. The narrower
            // rudders leave much fainter traces, even at full deflection.
            const float wash = wash_strength * (0.68f + socket.deflection * 0.32f) * (i % 2 == 0 ? 1.0f : 0.34f);
            spawn(socket.position, aft * (1.05f + 1.4f * flow), 0.36f, 0.15f + 0.10f * wash, 0.12f,
                  tint, 0.35f * wash, -0.08f, Image::FinWash, aft * (0.56f + 0.9f * wash));
        }
    }
}

void ParticleSystem::tick_projectiles(const Mission& mission) {
    // A puff per tick per live projectile reads as a trail at 60 Hz (torpedo bubble
    // trails underwater, rocket smoke in air).
    for (const Projectile& p : mission.projectiles()) {
        if (p.life <= 0) continue;
        if (p.loft_time >= 0) {
            const Vec3 direction = p.vel * (1.0f / length(p.vel));
            spawn(p.pos - direction * 1.1f, {0, 0.32f, 0}, 0.90f, 0.19f, 0.58f,
                  {0.78f, 0.76f, 0.72f}, 0.49f, -0.2f);
            continue;
        }
        spawn(p.pos, {0, 0.4f, 0}, 1.2f, 0.20f, config_.underwater ? 0.25f : 0.70f,
              config_.underwater ? Vec3{0.75f, 0.87f, 0.92f} : Vec3{0.70f, 0.70f, 0.71f}, 0.45f, -0.3f,
              config_.underwater ? Image::Bubble : Image::Soft);
    }
}

void ParticleSystem::tick_ambient(const Vec3& eye) {
    // Snowfall / sea motes in a box around the eye, wrapping (visual only).
    const int target = config_.snow ? 120 : (config_.underwater ? 80 : 0);
    int ambient = 0;
    for (const Particle& p : particles_) {
        if (p.max_life > 100.0f) ++ambient;
    }
    if (ambient < target) {
        const float t = float((ticks_ * 7919) % 1000) * 0.001f;
        Vec3 at{eye[0] + wobble(ticks_, 7) * 20.0f, eye[1] + (t - 0.5f) * 20.0f, eye[2] + wobble(ticks_, 8) * 20.0f};
        Particle p;
        p.pos = at;
        if (config_.snow) {
            p.vel = {wobble(ticks_, 9) * 0.5f, -2.0f, wobble(ticks_, 10) * 0.5f};
            p.colour = {0.95f, 0.96f, 0.98f};
            p.size = 0.06f;
            p.alpha = 0.85f;
        } else {
            p.vel = {wobble(ticks_, 9) * 0.3f, 0.2f, wobble(ticks_, 10) * 0.3f};
            p.colour = {0.70f, 0.85f, 0.90f};
            p.size = 0.05f;
            p.alpha = 0.40f;
        }
        p.life = p.max_life = 1e9f;
        p.growth = 0;
        p.gravity = 0;
        if (particles_.size() < kMaxParticles) particles_.push_back(p);
    }
    // Recycle ambient motes that fall out of the box.
    for (auto it = particles_.begin(); it != particles_.end();) {
        if (it->max_life > 100.0f &&
            (std::abs(it->pos[0] - eye[0]) > 25.0f || std::abs(it->pos[1] - eye[1]) > 15.0f ||
             std::abs(it->pos[2] - eye[2]) > 25.0f)) {
            it = particles_.erase(it);
        } else {
            ++it;
        }
    }
}

std::vector<ParticleSystem::Sprite> ParticleSystem::sprites() const {
    std::vector<Sprite> out;
    out.reserve(particles_.size());
    for (const Particle& p : particles_) {
        const float t = p.life / p.max_life;
        const float fade =
            p.max_life > 100.0f ? 1.0f : std::min(1.0f, (1.0f - t) * 8.0f) * std::min(1.0f, t * 3.0f);
        const std::uint32_t r = std::uint32_t(p.colour[0] * 255.0f), g = std::uint32_t(p.colour[1] * 255.0f),
                             b = std::uint32_t(p.colour[2] * 255.0f);
        const std::uint32_t a = std::uint32_t(std::clamp(p.alpha * fade, 0.0f, 1.0f) * 255.0f);
        out.push_back({p.pos, p.size + p.growth * (1.0f - std::min(1.0f, t)), r | g << 8 | b << 16 | a << 24,
                       p.image, p.streak});
    }
    return out;
}

}  // namespace nf::driving

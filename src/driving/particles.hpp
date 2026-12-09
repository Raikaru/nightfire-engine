#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>
#include <vector>

#include "core/math.hpp"

namespace nf::driving {

class DriveSession;
class DrivingLevel;
class Mission;
// CPU particle pool for driving-mission effects (tyre smoke, exhaust, damage smoke,
// snow spray, submarine bubbles, projectile trails, falling snow, sea motes). Visual only:
// fixed 60 Hz ticks, deterministic, no gameplay effect. Rendered as camera-facing
// blended quads, including the disc's wake sprites for the underwater mission.
class ParticleSystem {
public:
    enum class Image : std::uint8_t { Soft, Bubble, PropWash, FinWash };
    struct Config {
        bool snow = false;        // alpine levels: ambient snowfall
        bool underwater = false;  // MIS11: bubbles + motes instead of smoke
        // Snow on the alpine archives, water in MIS11 (archive names are stable).
        static Config for_archive(std::string_view viv);
    };
    struct Sprite {
        Vec3 pos;
        float size;
        std::uint32_t rgba;  // current fade applied
        Image image;
        Vec3 streak;        // world-space extra length for directional wash
    };

    explicit ParticleSystem(Config config) : config_(config) { particles_.reserve(1024); }

    // One 60 Hz tick. Reads the player vehicle, projectiles and damage from the mission.
    void tick(const DriveSession& session, const Mission& mission);
    void burst_explosion(const Vec3& centre, float scale);
    void burst_prop_debris(const Vec3& center, const Vec3& direction, bool glass,
                           float width = 1.30f, float height = 0.92f);
    std::vector<Sprite> sprites() const;

    // The game's own effects (GFX gallery `sav_gall1.gal`): sprites cut from the particle atlas `MAIN`
    // (`sav_partic01.ssh`). `half` is the quad's half-width, `angle` its turn in radians, and u0/v0/uv the
    // atlas cell.
    struct FxSprite {
        Vec3 pos;
        float half, angle;
        std::uint32_t rgba;
        float u0, v0, uv;
        bool additive;
    };
    // Starts a gallery effect by name at a world position. Returns false for a name not carried here.
    bool spawn_effect(std::string_view name, const Vec3& origin);
    std::vector<FxSprite> effect_sprites() const;

    // A bullet streak (RBulletStreak): a 2.5 m quad that runs from the muzzle to the hit point at 130 m/s.
    struct Tracer {
        Vec3 head, tail;
    };
    void add_tracer(const Vec3& from, const Vec3& to);
    std::vector<Tracer> tracers() const;

private:
    struct Particle {
        Vec3 pos{}, vel{};
        float life = 0, max_life = 1;
        float size = 0.3f, growth = 0.5f;
        Vec3 colour{0.7f, 0.7f, 0.7f};
        float alpha = 0.35f, gravity = 0;  // -y accel (negative = rises)
        Image image = Image::Soft;
        Vec3 streak{};
    };

    void spawn(const Vec3& pos, const Vec3& vel, float life, float size, float growth, const Vec3& colour,
               float alpha, float gravity, Image image = Image::Soft, const Vec3& streak = {});
    void tick_vehicle(const DriveSession& session, const Mission& mission, float dt);
    void tick_sub_wake(const DriveSession& session, float speed, float dt);
    void tick_projectiles(const Mission& mission);
    void tick_ambient(const Vec3& eye);

    struct FxParticle {
        Vec3 pos{}, vel{};
        float drag = 1, fall = 0;          // per tick: vel *= drag, vel.y -= fall
        int life = 0, max_life = 1, delay = 0;
        float size_start = 0, size_end = 0, turn = 0;
        std::array<float, 12> argb{};      // colour at birth, half life and death, each A, R, G, B
        float u0 = 0, v0 = 0, uv = 0;
        bool additive = false;
    };
    struct TracerState {
        Vec3 from{}, dir{};
        float reach = 0;
        int age = 0;
    };
    std::vector<FxParticle> effects_;
    std::vector<TracerState> tracers_;
    std::uint64_t effect_seed_ = 0;

    Config config_;
    std::vector<Particle> particles_;
    float exhaust_budget_ = 0, smoke_budget_ = 0, damage_budget_ = 0, spray_budget_ = 0;
    float fin_budget_ = 0;
    std::uint64_t ticks_ = 0;
};

// Streams ParticleSystem sprites as one blended billboard draw (own GL objects, no leak:
// a single STREAM VBO rewritten every draw).
class ParticleRenderer {
public:
    explicit ParticleRenderer(DrivingLevel& level);
    ~ParticleRenderer();
    ParticleRenderer(const ParticleRenderer&) = delete;
    ParticleRenderer& operator=(const ParticleRenderer&) = delete;

    void draw(const ParticleSystem& system, const Mat4& vp, const Vec3& eye, const Vec3& right, const Vec3& up);
    // The gun's muzzle flash (RMuzzleFlash::DrawPOV): one additive starburst quad in the gun's view space.
    void draw_flash(const Mat4& projection, const Vec3& position, float half, unsigned variant);
    bool has_effects() const { return fx_textures_[0] != 0; }

private:
    // GL object names (plain integers here so the sim library stays GL-free;
    // particle_render.cpp includes render/gl.hpp for the real declarations).
    std::uint32_t program_ = 0, vao_ = 0, vbo_ = 0, texture_ = 0;
    std::int32_t u_mvp_ = -1;
    std::array<std::array<float, 4>, 4> sprite_uvs_{};
    // 0 the particle atlas, 1 the bullet streak, 2 to 4 the muzzle flash starbursts.
    std::array<std::uint32_t, 5> fx_textures_{};
};

}  // namespace nf::driving

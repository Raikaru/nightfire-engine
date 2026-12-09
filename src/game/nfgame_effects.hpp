// World-space weapon effects (Effect_Bullet decals/sparks/puffs, blood, explosion sprites, live
// projectile models and tracers) plus the transient dynamic lights (muzzle flash, explosions, F2 & 0x2000
// projectiles) that feed CharacterRenderer lighting. Consumes WeaponSystem::WeaponEvents; purely visual,
// no gameplay state. nfgame-executable only.

#pragma once

#include <functional>
#include <optional>
#include <random>
#include <unordered_map>
#include <chrono>
#include <array>
#include <map>
#include <memory>
#include <unordered_map>
#include <vector>

#include "assets/character.hpp"
#include "assets/cutscene.hpp"
#include "assets/level.hpp"
#include "assets/sprites.hpp"
#include "assets/weapon_data.hpp"
#include "core/math.hpp"
#include "game/nfgame_quads.hpp"
#include "game/projectiles.hpp"
#include "game/script_player.hpp"
#include "game/weapons.hpp"
#include "render/character_renderer.hpp"
#include "render/level_renderer.hpp"   // Camera

namespace nf {

namespace drone {
class DroneSystem;
}

class WeaponEffects {
public:
    WeaponEffects(const WeaponTable& table, CharacterBank& bank, const SpriteLibrary* sprites);
    ~WeaponEffects();

    void set_map_lights(const std::vector<MapLight>& lights) {
        lights_.add_map_lights(lights);
        map_light_count_ = lights_.size();
    }
    // Enhanced lighting: the runtime lights (explosions, projectile glows, script lights, muzzle flashes) for
    // LevelRenderer::set_lights. Map radiators are left out: their light is already baked into the vertex colours.
    // A muzzle flash lives one logic tick, which ends before the next world draw, so each slot's last flash is
    // also held here on a wall clock and fades out over kFlashHold.
    std::vector<WorldLight> world_lights() const;
    // Enhanced lighting only (the original gives NPC gunfire no light): call once per logic tick; every round a
    // drone or bot fired since the last call holds a muzzle light in front of it, like the player's.
    void track_drone_shots(const drone::DroneSystem& drones);

    // Enhanced bullet impacts, not in the original (which leaves a soft dot, two sparks and a puff
    // whatever was hit). `atlas` is the art sheet built by tools/art/impacts.sh (nullptr turns them
    // off): a hit then leaves a mark made for its material and throws what that material would throw
    // (sparks and a flash of light off metal, splinters off wood, chips and dust off stone, shards
    // off glass, a puff off snow, earth and cloth). The Texture must outlive this object.
    void set_impact_art(const Texture* atlas) { impact_art_ = atlas; }

    void consume(const WeaponEvents& events);   // CPU only: safe to call in headless scripted loops
    void emit_aircraft_smoke(const Vec3& position);
    void tick(float mul, const std::vector<Projectile>& projectiles);  // advance visual state once per logic tick
    // Depth-tested draw before the weapon-layer depth clear: projectile models, decals, puffs, blasts.
    void draw(const Camera& cam, float aspect, CharacterRenderer& chars,
              const std::vector<Projectile>& projectiles, float interpolation = 1.0f);
    // Muzzle flash light (Player_MuzzleFlash via DynamicLights::muzzle): flash colour bytes, 1 tick.
    void muzzle_flash(const Vec3& pos, const WeaponDef& def, int player_slot);
    // Map lights plus live dynamics around `pos` (Lights_CalcClosestLights over the union).
    CharacterLighting lighting_at(const Vec3& pos, float radius) const;

    struct Decal {
        Vec3 pos{}, normal{};
        float size = 0.22f, age = 0, ttl = 1200;
        std::uint32_t gfx = 0;   // sprite hash; uploaded lazily at draw (consume runs headless, no GL)
        float previous_age = 0;
        int art = -1;            // enhanced: cell of the impact atlas (ImpactArt * 4 + variation), -1 = gfx
        float turn = 0;          // enhanced: rotation about the normal, radians
        float light = 1;         // enhanced: brightness of the room it is in (the art is drawn fully lit)
    };
    // What the impact atlas holds, in its order: four marks (512 texels each), then six particle
    // sheets (256 each), every one a 2x2 grid of variations.
    enum ImpactArt { kMarkMetal, kMarkWood, kMarkStone, kMarkGlass, kSparks, kFlash, kDust, kSplinters, kChips, kShards };
    // Enhanced: one thrown piece or glow. Moves under gravity and drag, turns, fades out at the end.
    struct Piece {
        Vec3 pos{}, previous_pos{}, vel{};   // vel per 60 Hz frame
        float gravity = 0, drag = 1;         // per frame: vel.y -= gravity, vel *= drag
        float size = 0.1f, grow = 0, turn = 0, spin = 0;
        float age = 0, previous_age = 0, ttl = 20;
        std::array<float, 4> color{1, 1, 1, 1};
        int art = 0;
        bool additive = false;
    };
    struct Puff {
        Vec3 pos{}, vel{};
        float size = 0.2f, grow = 0.02f, age = 0, ttl = 35;
        std::array<float, 4> color{0.6f, 0.6f, 0.6f, 0.5f};
        std::uint32_t gfx = 0;   // sprite hash, like Decal
        bool additive = false;
        Vec3 previous_pos{};
        float previous_age = 0, previous_size = 0.2f;
    };
    struct Blast {
        Vec3 pos{};
        float size0 = 1, size1 = 2, age = 0, ttl = 18;
        std::array<float, 4> color{1.0f, 0.55f, 0.2f, 0.9f};
        float previous_age = 0;
    };
    // Script-driven explosion (`Explode_Create` + `Script_Play` on 0x06000052/0x060007C4): one
    // playback per blast. Entities/flipbook/smoke come from the script's EntityStart windows
    // (model hashes resolved against the level); the script light/sound ride DynamicLights/audio.
    // SP debris draws shared game_rng in original order (`Explode_Update` gate + `Debris_CreateEx`
    // sequence); MP spawns no debris, so MP playback is fully deterministic.
    struct SurfaceChunk {
        Vec3 pos{}, previous_pos{}, vel{}, euler{}, spin{};   // vel and spin per 60 Hz frame
        std::size_t chunk = 0, model = 0;
        float scale = 0.45f, life = 30, fade = 1;
        bool resting = false;
    };
    std::vector<SurfaceChunk> surface_chunks_;
    struct BlastDebris {
        Vec3 pos{}, vel{};
        std::size_t chunk = 0, model = 0;  // resolved debris model
        float age = 0, life = 60;
        Vec3 previous_pos{};
    };
    void set_level(Level* level);  // model lookup by hash for script entities + debris
    void set_explosion_script(std::uint32_t hash, Bytes data);
    void set_multiplayer(bool mp) { is_mp_ = mp; }  // gates SP-only debris RNG
    // Entity + debris instances for the session's draw_objects call (LevelRenderer::ObjectDraw).
    std::vector<LevelRenderer::ObjectDraw> take_blast_draws(float interpolation = 1.0f);
    // Debris_Create: one chunk of `surface`'s debris model thrown from `point` along `normal`.
    void surface_debris(const Vec3& point, const Vec3& normal, int surface);
    // What debris chunks collide with: the nearest hit point and surface normal on the segment, if any.
    struct DebrisHit {
        Vec3 point, normal;
    };
    using DebrisRay = std::function<std::optional<DebrisHit>(const Vec3& from, const Vec3& to)>;
    void set_debris_collision(DebrisRay ray) { debris_ray_ = std::move(ray); }
    DebrisRay debris_ray_;
    std::vector<LevelRenderer::ObjectDraw> projectile_draws(const std::vector<Projectile>& projectiles,
                                                           float interpolation,
                                                           const Projectile* camera_projectile = nullptr);
    std::vector<SoundEvent> take_blast_sounds();  // script SoundStarts for the session audio drain
    Vec3 jitter(float scale);              // shared game_rng scatter (MP-lockstep order)
    unsigned upload(std::uint32_t hash);   // sprite hash -> GL texture (0 when the library has none)
    void glow(const Vec3& pos, const Vec3& color01, float radius, int life);   // DynamicLights::create
    const WeaponTable& table_;
    CharacterBank& bank_;
    const SpriteLibrary* sprites_;
    Level* level_ = nullptr;
    DynamicLights lights_;
    SwitchChannels switches_;   // all off: channel-0 lights (all weapon lights) always enabled
    std::vector<Decal> decals_;
    std::vector<WeaponEvents::Beam> beams_;
    std::vector<Puff> puffs_;
    const Texture* impact_art_ = nullptr;
    unsigned impact_texture_ = 0;
    std::vector<Piece> pieces_;
    std::minstd_rand impact_rng_{0x1A7AC7};   // its own generator, like flash_rng_: the game RNG stays deterministic
    float impact_rand(float lo, float hi);
    bool enhanced_impact(const ImpactEvent& impact);   // false: this surface keeps the original effect
    unsigned impact_texture();                          // uploads the atlas on first use
    static std::array<float, 4> impact_uv(int art);
    std::array<bool, World::kMaxPlayers> muzzle_flash_added_{};
    struct HeldFlash {
        Vec3 pos{}, color{};
        std::chrono::steady_clock::time_point at{};
        bool set = false;
        float gain = 1, reach = 1, warmth = 1;                          // per-shot brightness and radius variation
        std::chrono::steady_clock::time_point rolled{};     // when gain / reach were last drawn
    };
    // Draws a flash's variation. Its own generator: the shared game RNG must stay deterministic for replays.
    void roll_flash(HeldFlash& flash);
    std::minstd_rand flash_rng_{0x5EED};
    std::array<HeldFlash, World::kMaxPlayers> held_flashes_{};
    std::vector<HeldFlash> drone_flashes_;
    std::unordered_map<const void*, std::uint32_t> drone_shots_;   // Drone* -> shots_fired last seen
    std::size_t map_light_count_ = 0;   // map radiators sit first in lights_ and never expire
    std::vector<Blast> blasts_;
    std::unordered_map<std::uint32_t, unsigned> textures_;
    std::unordered_map<std::uint32_t, Palette> model_palettes_;
    QuadRenderer quads_;
    std::uint32_t rng_ = 0x12345678;
    // Live script playbacks keyed by blast (capped; oldest dropped).
    struct Playback;
    std::vector<std::unique_ptr<Playback>> playbacks_;
    struct StoredExplosionScript {
        std::vector<std::uint8_t> bytes;
        CutsceneBin bin;
    };
    std::map<std::uint32_t, StoredExplosionScript> fx_bins_;
    std::map<std::uint32_t, std::pair<std::size_t, std::size_t>> model_cache_;
    bool is_mp_ = false;
    void start_playback(const ExplosionEvent& x);
    std::pair<std::size_t, std::size_t> resolve_model(std::uint32_t hash);
    std::vector<SoundEvent> blast_sounds_;
    void tick_playbacks(float mul);
    void tick_playback_debris(Playback& pb);
    void spawn_blast_debris(Playback& pb);
};

}  // namespace nf

#pragma once

#include <array>
#include <functional>
#include <cstdint>
#include <memory>
#include <utility>
#include "core/rng.hpp"
#include <vector>

#include "assets/mp_data.hpp"
#include "assets/character.hpp"
#include "assets/weapon_data.hpp"
#include "game/damage.hpp"
#include "game/projectiles.hpp"
#include "game/world.hpp"
namespace nf { struct HudState; }   // ui/hud.hpp; defined there, filled by fill_hud for the UI slice.
namespace nf::drone { class DroneSystem; }   // game/drone_system.hpp; threat query for idle fidgets
namespace nf {

// Weapon animation object states (`obj+244` of BLData+2024, docs/spec-weapons.md 6.1).
enum class WeaponAnim : std::uint8_t {
    Idle = 0, Lower = 1, LowerWait = 2, RaiseStart = 3, RaiseWait = 4, ReloadStart = 5, Reload = 6, ReloadEnd = 7,
    ModeSwitch = 8, Firing = 9, RaiseReverse = 10, FireHold = 11, FireRepeat = 12, LowerAlt = 13, LowerWaitAlt = 14,
    AimIn = 15, AimOut = 16,
};

// What a player spawns with (MP_EquipPlayer): weapon 1 (fists) with 0 rounds, `start_weapon` with `start_rounds`
// (default 2 x clip), optionally the grapple (0x50).
struct SpawnLoadout {
    float health = 100.0f;
    int start_weapon = 6;
    int start_rounds = -1;     // -1: twice the clip size (BOTWEAP_InitWeapon / MP_EquipPlayer)
    bool grapple = false;
    unsigned sleeve = 4;       // BLData+2405; MP sessions replace the Bond default from the selected MP_skins row
};

// Sounds and visual hooks of one tick for the frontend (audio, decals, sparks, explosion sprites).
struct SoundEvent {
    int id;                    // SFX id (Sound_Play / Sound_Play3D argument)
    Vec3 position;
    bool positional;           // Sound_Play3D at `position`; false = Sound_Play (2D, the player's own gun)
    int listener;              // player slot that hears a 2D sound; -1 = everybody
    int exclude = -1;          // player slot that must not hear it (its own gun plays the 2D version)
};
struct ImpactEvent {
    Vec3 point, normal;
    int surface;               // material & 0x3F (EffectInfo row)
    int weapon;
    bool on_body;              // hit a player / target (blood) instead of the world
    int shooter;
    std::size_t placement = SIZE_MAX;   // static or moving surface hit by the trace
};
struct ExplosionEvent {
    Vec3 position;
    float radius;
    int weapon;
    std::uint32_t script = 0x06000052u;  // effect script hash (`Explode_Create` script arg)
    float yaw = 0;                       // base facing (`Mat_Align2Dir` by -dir to nearest player)
};
struct WeaponEvents {
    std::vector<SoundEvent> sounds;
    std::vector<ImpactEvent> impacts;
    std::vector<ExplosionEvent> explosions;
    std::vector<int> player_shots;
    struct Beam { Vec3 from, to; bool mounted = false; };
    std::vector<Beam> beams;
    std::vector<Beam> photos;
    struct QWormUse { Vec3 from, to; };
    std::vector<QWormUse> q_worm_uses;
    struct DecryptorUse { Vec3 from, to; int weapon; };
    std::vector<DecryptorUse> decryptor_uses;
    std::vector<int> ronin_deploys;
    void clear() {
        sounds.clear();
        impacts.clear();
        explosions.clear();
        player_shots.clear();
        beams.clear();
        photos.clear();
        q_worm_uses.clear();
        decryptor_uses.clear();
        ronin_deploys.clear();
    }
};

// Per-player weapon state (BLData weapon fields + obj220 weapon bytes + the weapon anim object).
struct PlayerWeapons {
    struct Slot {
        std::int16_t clip = 0;         // BLData+440 + 12 w
        bool owned = false;            // +442
        std::uint8_t mode_index = 0;   // +443 fire-mode cycle index
        std::int8_t upgrade_off = 0;   // +444
        float saved_zoom = 1.0f;       // +436
    };
    std::array<Slot, WeaponTable::kWeaponCount> weapon{};
    std::array<std::uint16_t, WeaponTable::kAmmoCount> pool{};   // BLData+368
    int current = 71, selected = 71, previous = 71;               // obj220+98 / +99 / +100
    int last_gun = 0, last_gadget = 0;   // BLData+2352 / +2354
    bool aim = false;                  // obj220+96 bit 0
    bool aim_latched = false;          // bit 1
    WeaponAnim anim_state = WeaponAnim::Idle;
    float cooldown = 0;                // BLData+2348 (60 Hz frames)
    int shots_left = 0;                // +2358
    int cycle_start = 0;               // burst size at trigger time (spread growth: def+40 - shots_left)
    std::uint8_t idle_phase = 0;       // +2393: 0 wait, 1 fidget playing, 3 fidget armed (spec 760)
    int idle_frames = 0;               // +2362: settled frames while idle
    int fidget_frames = 0;             // +2366: fidget countdown (20 s once started)
    bool bullet_spawned = false;       // +2396
    bool alt_reload = false;           // +2392
    bool alt_hand = false;
    bool fire_blocked = false;         // Input_ClearAction(pad, 9): fire ignored until released
    bool anim_reverse = false;         // aim-out plays the aim-in script backwards
    float reverse_frame = 0;
    float zoom = 1.0f, zoom_target = 1.0f;   // +2256 / +2260
    int lock_victim = -1;              // BLData+276: auto-aim target (Victim::id), -1 = none
    float lock_yaw = 0, lock_pitch = 0;   // +288/+292 cursor: yaw/pitch offsets (radians) to the lock.
                                          // The original stores screen-space pixels and converts back in
                                          // Player_GetAimingPoint; angles are that round trip to first order.
    int muzzle_frames = 0;             // +2360: frames left of the muzzle flash quad
    int target_id = -1;                // BLData+2176: Check_Target object under the gun beam (-1 = none)
    bool target_valid = false;         // +306: usable as an Activate/gadget target
    std::uint8_t target_kind = 0;      // +307: target class (2 drone/bot, 3 player)
    float recoil_phase = 0;
    bool dead = false;                 // mirrors !Player::alive(): the gun is put away and stops firing
    std::uint32_t rumble = 0;
    // The weapon anim object: skin of def[current].model_gfx, its clip player.
    std::unique_ptr<CharacterInstance> anim;
    int anim_weapon = -1;              // weapon id `anim` was built for
    float anim_frame_prev = 0;
    std::size_t anim_cmd_next = 0;     // next script sound command to trigger
    std::uint32_t anim_script = 0;
    unsigned sleeve = 4;       // BLData+2405: sleeve type (default character 0 is Bond_hands_malewhite)
    std::uint32_t datum0_entity = 0;   // Player_WeaponFiring datum-0 override: entity model hash, 0 = hidden
    std::uint32_t datum0_part = 0;     // skin part hidden while the override runs (def.datum0_gfx, e.g. suppressor)
};

// First-person weapon draw data (Player_SetWeaponAnim / Player_PositionGun).
struct ViewModel {
    bool visible = false;
    int weapon = 0;
    const SkinDef* skin = nullptr;
    const CharacterInstance* anim = nullptr;
    unsigned sleeve = 0;
    Vec3 offset{};              // gun position in view space (x right, y up, z forward), including recoil sway
    float muzzle_flash = 0;     // > 0 while the muzzle flash quad shows (frames left)
    Vec3 flash_color{};         // 0..1 (def+86/85/84)
    float zoom = 1.0f;
    bool aiming = false;
    std::uint32_t datum0_entity = 0;   // draw this model at datum 0 (0 = hide; Characters honours it)
    std::uint32_t datum0_part = 0;     // skip the skin part with this hash (parked suppressor placeholder)
};

// The weapon system: inventory, the weapon state machine, bullets/projectiles/explosions and damage. A
// `System` that runs after the players moved.
class WeaponSystem : public System {
public:
    WeaponSystem(WeaponTable table, DamageTuning tuning);
    ~WeaponSystem() override;

    const WeaponTable& table() const { return table_; }
    const Projectile* guided_projectile(int owner) const;
    DamageTuning& tuning() { return tuning_; }
    AutoaimTuning& autoaim() { return autoaim_; }
    void set_autoaim(AutoaimTuning t) { autoaim_ = t; }   // from TuningVars.txt (GLOBAL + level section)

    // Weapon skins and animation scripts (a level's CharacterBank). Without it weapons have no animation
    // timing: every anim counts as finished at once and there is no view model.
    void set_bank(CharacterBank* bank) { bank_ = bank; }
    void set_drone_system(const drone::DroneSystem* drones) { drones_ = drones; }   // threat gate for idle fidgets; null = none
    void set_match_rules(MatchRules* rules) { rules_ = rules; }
    void set_mission_targets(const CollisionWorld* targets) { mission_targets_ = targets; }
    using SceneryHit = std::function<void(std::size_t placement, float damage, std::uint16_t weapon_class, int attacker)>;
    using SceneryBlast = std::function<void(const Vec3& position, float radius, float damage, int attacker)>;
    void set_scenery_callbacks(SceneryHit hit, SceneryBlast blast) {
        scenery_hit_ = std::move(hit);
        scenery_blast_ = std::move(blast);
    }
    // The world the shooters live in; tick() attaches it too, call this earlier when fire()/spawn_player() run before the first tick.
    void attach(World& world) { world_ = &world; }
    // Multiplayer view RNG runs after bot systems, matching Player_LaserPointer's source frame order.
    void post_tick_rng();

    // Bots may request their participant slot as shooter id; other targets receive ids above the player slots.
    int register_target(DamageTarget* target, int preferred_id = -1);
    void unregister_target(DamageTarget* target);

    // Any shooter (Player_WeaponInitBullet's spawn loop -> Bullet_init): spawns weapon `weapon_id`'s bullets or
    // projectile from `origin` along `direction`. `owner_aiming` matters for F1 & 0x400000 weapons.
    struct Shooter {
        int id = -1;

        Vec3 origin{}, direction{0, 0, 1};
        bool owner_aiming = false;
        int shots_in_burst = 0;
        float damage_scale = 1.0f;   // multiplies the direct and blast damage of this shot (Drone_ModBulletDamage)
        int ignored_target = -1;
    };
    struct LagCompVolume {
        int id = -1;
        bool alive = false;
        Vec3 a{}, b{}, blast_ref{};
        float radius = 0.0f;
    };
    struct LagCompVolumes {
        std::array<LagCompVolume, kMpSlots> values{};
        std::size_t count = 0;
    };
    using LagCompProvider = std::function<LagCompVolumes(int shooter)>;
    void set_lag_comp_provider(LagCompProvider provider) { lag_comp_provider_ = std::move(provider); }
    void fire(const Shooter& shooter, int weapon_id, int sound_override = 0);
    void fire_mounted_laser(const World& world, int slot, const Vec3& muzzle, const Vec3& target);
    // Explode_Create at `position` with the weapon's radius and damage.
    void explode(const Vec3& position, int weapon_id, int attacker);
    // Same, with an explicit def (map mines author their own radius/damage per placement).
    // `script` overrides the def's blast script when nonzero (placed mines carry p5).
    void explode_at(const Vec3& pos, const WeaponDef& def, int attacker, float scale = 1.0f,
                    std::uint32_t script = 0);

    // --- players (MP participant slot 0..15) ------------------------------------------------------
    void spawn_player(int slot, const SpawnLoadout& loadout = {});   // MP_EquipPlayer, done lazily by tick()
    void respawn(int slot, const Vec3& position, float yaw, const SpawnLoadout& loadout);
    bool has_player(int slot) const;
    bool alive(int slot) const;
    float health(int slot) const;
    float armour(int slot) const;
    void kill(int slot);
    bool give_weapon(int slot, int weapon_id, int rounds);   // Player_EquipWeapon; false if refused (model missing)
    bool give_ammo(int slot, int weapon_id, int rounds);     // Player_EquipAmmo; false when the pool is full
    bool give_armour(int slot, float amount);                // false when armour >= 50
    bool spend_ronin(int slot);                             // after the mission finds valid ground
    // Damage from scripts / the environment (Player_Hurt).
    void hurt_player(int slot, float damage, DamageType type, int attacker = -1);

    // Inventory and state queries.
    int current_weapon(int slot) const;
    int selected_weapon(int slot) const;
    WeaponAnim anim_state(int slot) const;
    bool owns(int slot, int weapon_id) const;
    int clip(int slot, int weapon_id) const;               // Player_AmmoInGun
    int ammo_pool(int slot, int ammo_type) const;
    void restore_clip(int slot, int weapon_id, int rounds);
    bool aiming(int slot) const;
    float zoom(int slot) const;                            // current zoom factor (BLData+2256)
    // Fills the weapon/aiming/ammo fields of the HUD state for the UI slice (HUD_UpdateAmmoPane,
    // HUD_UpdateCrossHair): weapon in hand / being switched to, clip + reserve, aim/zoom/scope, crosshair
    // row, damage flash. Needs ui/hud.hpp where defined; no link dependency (plain data).
    void fill_hud(int slot, HudState& hud) const;
    ViewModel viewmodel(int slot) const;
    const PlayerWeapons* state(int slot) const;
    PlayerWeapons* state(int slot);
    void select_weapon(int slot, int weapon_id);           // scripted / debug select (Player_WeaponSelect path)
    Vec3 aim_direction(int slot, const World& world) const;

    // --- simulation ---------------------------------------------------------------------------------
    void tick(World& world, FrameTiming timing) override;
    WeaponEvents& events() { return events_; }               // cleared by the consumer
    const std::vector<Projectile>& projectiles() const { return projectiles_; }
    void restore_projectiles_for_replay(std::vector<Projectile>&& state) { projectiles_ = std::move(state); }

    // Ammo pool / clip rules (docs/spec-weapons.md 3.2), public for the HUD and bots.
    int ammo_index(int weapon_id) const;                   // Player_AmmoIndex
    bool has_ammo(const PlayerWeapons& p, int weapon_id) const;   // Player_WeaponHasAmmo

    // Deterministic random source shared by spread, ricochets, sound picks: the process-global
    // game Rand stream (core/rng.hpp; Rand_Rand/Rand_FRand/Rand_FRand_MVar2 exact).
    float frand(const std::source_location& loc = std::source_location::current()); // [0, 1), Rand_FRand(1)
    GameRng& rng() { return game_rng(); }
    void seed(std::uint32_t x, std::uint32_t y) { game_rng().seed(x, y); }   // differential poking
    void seed_match(std::uint32_t s) {   // --seed / options.seed: fold one word into both lanes
        game_rng().seed(GameRng::kBootX ^ s, GameRng::kBootY ^ (s * 0x85EBCA6Bu));
    }

private:
    // One thing a bullet can hit: a player capsule or a registered target.
    struct Victim {
        int id;
        Vec3 a, b;
        float radius;
        DamageTarget* target;   // null for players
        Vec3 blast_ref{};       // Explode_Propagate's obj+128: the eye for players (savestate-measured:
                               // +128 == +0x70 bit-exact), the centre for targets
    };
    struct SegmentHit {
        bool world = false;     // false: a victim
        float t = 1.0f;
        Vec3 point{}, normal{};
        int surface = 0;
        int victim = -1;        // Victim::id
        DamageTarget* target = nullptr;
        int part = bodypart::kNone;
        std::size_t scenery = SIZE_MAX;
        std::size_t placement = SIZE_MAX;
    };

    void ensure_player(int slot, World& world);
    void tick_player(int slot, World& world, FrameTiming timing);
    void anim_update(int slot, PlayerWeapons& p, World& world, FrameTiming timing);   // Player_SetWeaponAnimObj
    void weapon_input(int slot, PlayerWeapons& p, World& world, FrameTiming timing);  // Player_Weapon
    void weapon_firing(int slot, PlayerWeapons& p, World& world, FrameTiming timing); // Player_WeaponFiring
    void weapon_change(PlayerWeapons& p, int dir, int group);
    void weapon_select(PlayerWeapons& p);
    void weapon_none(PlayerWeapons& p);
    void handle_no_ammo(PlayerWeapons& p);
    void best_weapon(PlayerWeapons& p);
    bool round_to_fire(PlayerWeapons& p, int weapon_id, int need, int use);
    bool reload_ammo(PlayerWeapons& p, int weapon_id, bool dry);
    void equip_weapon(PlayerWeapons& p, int weapon_id, int rounds, bool auto_switch);
    bool better_weapon(const PlayerWeapons& p, int candidate) const;
    void init_bullet(int slot, PlayerWeapons& p, World& world);            // Player_WeaponInitBullet
    void set_firing_anim(PlayerWeapons& p, const WeaponDef& d);            // Player_SetFiringAnim
    void start_reload(PlayerWeapons& p, const WeaponDef& d);
    void set_weapon_anim(PlayerWeapons& p);                                // Player_SetWeaponAnim
    void update_datum0(PlayerWeapons& p);                                  // Player_WeaponFiring datum-0 override
    void play_script(PlayerWeapons& p, std::uint32_t script, bool loop, float speed = 1.0f);
    void play_script_reversed(PlayerWeapons& p, std::uint32_t script);
    bool script_stopped(const PlayerWeapons& p) const;
    float script_frame(const PlayerWeapons& p) const;
    void advance_anim(int slot, PlayerWeapons& p, const World& world);
    void update_zoom(PlayerWeapons& p, const ActionInput& in, FrameTiming timing);          // Player_Zoom
    void update_autoaim(int slot, PlayerWeapons& p, World& world);                          // Player_AutoAim
    void update_target(int slot, PlayerWeapons& p, World& world);                           // Check_Target
    void reset_zoom_for_weapon(PlayerWeapons& p);
    void clamp_zoom_target(PlayerWeapons& p);
    bool owned(const PlayerWeapons& p, int weapon_id) const;
    void sound(int id, const Vec3& pos, bool positional, int listener = -1, int exclude = -1);
    Vec3 head_pos(int slot, const World& world) const;

    // projectiles.cpp
    std::vector<Victim> collect_victims(const World& world) const;
    void spawn_projectile(const Shooter& shooter, const WeaponDef& def);
    void step_projectiles(World& world, FrameTiming timing);
    bool step_projectile(Projectile& b, World& world, FrameTiming timing, const std::vector<Victim>& victims);
    void detonate_owned(int owner, int weapon_id);  // explode every live projectile of the pair (detonators)
    void update_owner_locks(World& world);           // guided / weapon-lock projectiles freeze their owner
    SegmentHit trace_segment(const World& world, const Vec3& from, const Vec3& to, int owner,
                             const std::vector<Victim>& victims, bool solid_water = false, int ignored_target = -1) const;
    void bullet_hit(Projectile& b, const SegmentHit& hit, const WeaponDef& def, const Vec3& dir);
    void hurt_victim(int victim_id, DamageTarget* target, const HitInfo& hit);
    void damage_player(int slot, const HitInfo& hit);
    void stun_blast(const Vec3& pos, const WeaponDef& def, int attacker, FrameTiming timing);

    WeaponTable table_;
    DamageTuning tuning_;
    AutoaimTuning autoaim_;
    CharacterBank* bank_ = nullptr;
    const drone::DroneSystem* drones_ = nullptr;   // threat gate for idle fidgets (Bots-2 any_visible_threat)
    MatchRules* rules_ = nullptr;
    const CollisionWorld* mission_targets_ = nullptr;  // shot-only geometry owned by the mission
    LagCompProvider lag_comp_provider_;
    LagCompVolumes active_lag_comp_{};
    std::array<std::unique_ptr<PlayerWeapons>, World::kMaxPlayers> players_;
    std::array<SpawnLoadout, World::kMaxPlayers> loadouts_{};
    std::vector<DamageTarget*> targets_;
    SceneryHit scenery_hit_;
    SceneryBlast scenery_blast_;
    std::vector<int> target_ids_;
    int next_target_id_ = World::kMaxPlayers;
    std::vector<Projectile> projectiles_;
    WeaponEvents events_;
    World* world_ = nullptr;   // valid during tick() and fire()
    FrameTiming timing_;
};

}  // namespace nf

#pragma once

// Dynamic objects from map statics: `parsemap_create_dynamic_objects` (0x1d04f0) builds one
// control object per non-world static; this system is its functional reimplementation. Every
// entry below names the original `*_Create`/`*_Update` pair and the static params it reads
// (`StaticInstance::param(key)` = `level_tag+0x2c+4*key`). Only gameplay-relevant behaviour is
// modelled; purely visual/ambience objects are recorded for validate + the renderer and otherwise
// static. Approximations are marked [INFERENCE].
//
// Owned by `game/mission.hpp`'s mission system, which supplies channels, players and sounds:
//   tick() updates everything, publishes solid movers for `ObjectWorld::set_movers` (doors,
//   lifts, parked cars: closed poses block like the original's object collision; open poses move
//   the volume with the panel), draw overrides for `LevelRenderer::draw_objects` (open doors,
//   broken hidings, spinning rotors) and 3D/2D sounds for the audio hook.

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>
#include "assets/nav_data.hpp"
#include "core/rng.hpp"
#include "game/object_world.hpp"

namespace nf {

class Player;
class CutscenePlayer;
class CharacterBank;
class WeaponSystem;
class World;
struct FrameTiming;
enum class DamageType : std::uint8_t;
struct WeaponEvents;
struct SoundEvent;
struct ObjectDraw;

namespace sp {
class SwitchChannels;
}

// Entity types of `parsemap_create_dynamic_objects` handled here (the rest: Bots' NPC/spawner/
// cover/AI classes, Movement's ladder/wire/grapple/creep, world spawns, ObjectWorld icons,
// MP-only registrations, renderer sky/env). Unknown classes are counted for validate.
enum class ObjectKind : std::uint32_t {
    Breakable = 32,      // `Break_Create` / `Break_Update`: glass/crates, HP from param 48
    Sensor = 40,         // `Sensor_Create` / `Sensor_Update`: laser trip -> alarm channel
    Switch = 41,         // `Switch_Create` / `Switch_Update` + `Switch_Activate`: use toggles channel
    Lock = 46,           // `Lock_Create` / `Lock_Update`: keypad, gate channel -> unlock channel
    Copter = 47,         // `Copter_Create` / `Copter_Update`: attack helicopter
    Monitor = 48,        // `Monitor_Create` / `Monitor_Update`: use -> channel (security screens)
    FuseBox = 49,        // `FuseBox_Create` / `FuseBox_Update`: use -> channel (needs fuse [INFERENCE])
    Hint = 51,           // `Hint_Create` / `Hint_Update`: channel -> hint text + sound
    GunTurret = 52,      // `GunImp_Create` / `GunImp_Update`: aimed turret
    QWormComputer = 53,  // `PCQWorm_Update`: gadget hit -> installation channel
    GrapplePoint = 58,   //-physics anchor only (Movement); recorded for validate
    DynamicProp = 59,    // `DynamicObject_Create` / `DynamicObject_Update`: path-animated prop
    WireAnchor = 62,     // physics anchor only (Movement); recorded for validate
    CreepAnchor = 63,    // physics anchor only (Movement); recorded for validate
    Light = 78,          // `Light_Create`: level light (Characters' bank); recorded
    Rotor = 113,         // `rotor_init`: spinning rotor (angle animated for the renderer)
    Shooter = 210,       // `Shooter_Create`: fixed lane shooter
    Car = 218,           // `Car_Create` / `Car_Update`: parked car (solid; scripted motion [INFERENCE: static])
    Door = 219,          // `Door_Create` / `Door_Update` / `Door_Activate` / `Door_Interp`
    Trigger = 220,       // `Trigger_Create` / `Trigger_Update` (+ Touch/TouchOnce/Multiplex/LoadLevel/MoviePlayer)
    Searchlight = 222,   // `Searchlight_Create`: sweeping cone -> alarm channel
    Creature = 224,      // `Creature_Create` / `Creature_Update`: underwater attacker
    Destroyable = 225,   // `Destroy_Create` / `Destroy_Update` / `Destroy_Smash`: channel-gated smash
    SimpleScript = 226,  // `SS_Create` + `SS_Operate`: touch + gate channel -> output channel
    HurtVolume = 228,    // `Hurt_Create` / `Hurt_Update`: channel-gated damage volume
    LoadLevel = 232,     // `Trigger_LoadLevelCreate`: touch -> level transition
    TouchOnce = 234,     // `Trigger_TouchOnce`: fires once
    Touch = 235,         // `Trigger_Touch`: latches while touched
    MultiplexIn = 236,   // `Trigger_MultiplexIn`: AND of up to 8 input channels
    MultiplexSeq = 237,  // `Trigger_MultiplexSIn`: inputs in sequence (4-tick window)
    MultiplexOut = 238,  // `Trigger_MultiplexOut`: fans the output out to inputs
    MultiplexOr = 239,   // `Trigger_MultiplexOrIn`: OR of up to 8 input channels
    Pickup = 240,        // `Pickup_Create`: SP walk-over grants (weapon/ammo/armour/health)
    MoviePlayer = 244,   // `Trigger_MoviePlayer`: touch -> play cutscene
    SoundTrigger = 249,  // `SoundTrigger_Create` / `SoundTrigger_Update`: channel -> sound
    MusicTrigger = 251,  // `MusicTrigger_Create` / `MusicTrigger_Update`: channel -> Music_Event
    CamSubject = 253,    // `CamSubject_Create`: photographable mission target
    Mine = 254,          // `Mine_Create` / `Mine_Update`: proximity explosive
};

// One trigger volume (`Trigger_Create`): type = param 44 (Touch/TouchOnce/Multiplex*/LoadLevel/
// MoviePlayer preset it to 2/3/4/5/12/13/10 first, like the originals do).
struct TriggerObject {
    std::size_t placement = 0;
    std::uint16_t type = 2;        // +56: 1 gate, 2 touch latch, 3 AND, 4 sequence, 5 fan-out, 10 activate, 12 OR, 13 load
    std::uint32_t out_channel = 0;  // +32 = param 48
    std::uint16_t gate_channel = 0;  // +36 = param 52 (0 = always armed)
    std::uint16_t disable_channel = 0;  // Trigger_Update suppression channel
    std::uint16_t touch_mask = 8;   // Trigger_Hit: player 8, drone 0x10
    std::uint16_t inputs[8]{};      // +38.. = params 52/56/... (mux channels or touch actor filters)
    std::uint16_t cooldown = 0;      // +60 countdown
    std::uint16_t extra = 0;        // +58 (movie id / level id low word for LoadLevel/MoviePlayer)
    float rate = 0;                 // +8: spline anim rate for roving volumes
    std::uint32_t level_id = 0;     // LoadLevel destination (params 48/52 combined [INFERENCE])
    std::uint32_t script_hash = 0;  // MoviePlayer script to play
    bool once_fired = false;        // TouchOnce latch
    bool momentary = false;        // clear before sampling all plates on this channel
    bool activated = false;        // Action reached a momentary trigger since the last update
    bool touched = false;           // touch state last tick (rising edges)
    std::uint32_t value = 0;        // SS value channel (param 3): out |= channels[value]
};

// One door (`Door_Create`): params 44 flags, 48 unlock channel, 52 group, 56 lock channel,
// 60 swing/spline selector, 64/68/72 sounds (open/close/locked), 76/80 mode bits, 84/88 bytes.
struct DoorObject {
    std::size_t placement = 0;
    std::uint16_t unlock_channel = 0;
    std::uint16_t lock_channel = 0;
    bool player_blocked = false;   // p11: a player's Action is ignored (no sound)
    bool was_locked = false, lock_known = false;  // unlock edge, per door
    float rattle_cooldown = 0;     // frames until the locked sound may repeat
    std::uint16_t group = 0;
    std::uint16_t open_sound = 0, close_sound = 0, locked_sound = 0;
    std::uint16_t open_signal = 0, cut_signal = 0; // signal-operated track / laser lock
    bool signal_driven = false, laser_lock = false, action_opens = false;
    float lock_heat = 0, cooling_delay = 0;
    float progress = 0;      // +80: 0 closed .. 1 open (`Door_Interp`)
    float rate = 0;          // +84: 1 / param 4 (or 1 / FRAME_RATE)
    float direction = 1;     // +88: +1 opening, -1 closing
    bool opening = false;    // target state (`Door_Activate` toggles)
    bool locked_shown = false;  // +112 & 0x10: the "locked" message already fired
    std::uint16_t auto_close = 0;  // +114: frames without anyone near before auto-close
    bool swing = true;       // yaw fallback: no framelist path (`Door_SetupSwing` doors)
    bool spline = false;     // framelist eval mode (`+112 & 1` from param 4: spline vs keyframe)
    std::uint16_t path_index = 0;  // spline path when !swing
    bool has_path = false;
    bool swings_both_ways = false;  // the middle key is closed, either end is open
    bool auto_door = false;  // opens on proximity (`obj+244 & 2`, data: p0 = 2)
    bool drone_only = false;  // shaft ambush doors respond to a guard on the landing
    bool hold_open = false;  // Door_Update flags 0x20 skips the idle close timer
    std::uint16_t flags = 0;        // param 0 (door mode bits)
    float idle_frames = 0;          // open frames with nobody near (auto-close)
    std::array<float, 3> last_max{};  // mover displacement tracking
    bool has_last = false;
    std::vector<PathKey> path;    // spline track (`static_path_refs` match, else swing)
    std::array<float, 3> local_mn{}, local_mx{};  // model-space bounds (rotated each tick)
    bool has_local = false;
};

struct SoundRequest {
    std::uint32_t id = 0;
    std::array<float, 3> pos{};
    bool positional = false;
};


class SpObjects {
public:
    struct DynamicBlocker {
        std::size_t placement;
        std::uint16_t show_channel, hide_channel;
        bool reversible;
        bool visible;
        bool removed = false;
        std::optional<Mat4> pose;
    };

    SpObjects(Level& level, std::uint32_t level_id, sp::SwitchChannels& channels, int difficulty = 2);

    struct LaserTestState {
        float office_remaining = 0;
        float executive_remaining = 0;
        float handover_remaining = 0;
    };
    const LaserTestState& laser_tests() const { return laser_tests_; }
    void restore_laser_tests(const LaserTestState& state);

    // Build from the map statics (classes above; everything else is ignored here).
    void build();

    // One 30 Hz tick. Touchers come from the mission system (slot 0 is Bond, -1 a drone);
    // weapon impacts/explosions break breakables; `weapons` grants pickups (null in tools).
    struct Toucher {
        std::array<float, 3> pos{};
        float radius = 0.55f;
        float height = 1.0f;
        bool is_player = true;
        int slot = -1;  // player slot for use-presses and hurt, -1 = drone
        std::optional<CylinderQuery> capsule;
        std::uint32_t skin_hash = 0; // actor identity for authored touch filters
        std::optional<Vec3> move_target;  // next NPC route segment, used to operate doors
    };
    // `hurt(slot, damage, type, from)`: damage sink (players), null = ignore.
    using HurtSink = std::function<void(int, float, DamageType, const std::array<float, 3>&)>;
    void tick(const std::vector<Toucher>& touchers, const std::vector<bool>& use_pressed,
              const WeaponEvents& weapon_events, float dt_frames, WeaponSystem* weapons,
              const HurtSink& hurt, const CollisionWorld* world = nullptr,
              const CollisionWorld* moving = nullptr);

    // `ObjectWorld::set_movers` input (doors/panels/cars this frame).
    const std::vector<Mover>& movers() const { return movers_; }
    // `LevelRenderer::draw_objects` overrides (open doors, hidden broken, rotor angles).
    struct DrawOverride {
        std::size_t placement = 0;
        std::array<float, 16> transform{};  // model -> world, column-major
        bool hide = false;                  // broken/removed: skip the static draw
        std::size_t model = SIZE_MAX;
        Vec3 tint{1, 1, 1};
        bool night_sight_only = false;
    };
    struct ThirdCamAnchor {  // `ThirdCam_Create` (231): script-camera anchor by id
        std::size_t placement = 0;
        std::uint32_t id = 0;
    };
    struct ScriptPlayerAnchor {  // `SP_CreateScriptPlayer` (217): cutscene hook
        std::size_t placement = 0;
        std::uint32_t hash = 0;
        bool auto_play = false;
        bool repeat = false;
        float translation_scale = 1.0f;
        std::uint16_t trigger_channel = 0;  // param 6: play on rising edge
        bool preload = false;  // param 2: load and pose before the trigger
        std::uint16_t flags = 0;  // param 5: bit 4 enables the Action button
        bool action_requested = false;
        CutscenePlayer* staged = nullptr;
        bool started = false;
        bool latch_on_action = false;  // One-shot ScriptPlayer writes its switch channel when used.
        bool switch_visual = false;  // Switch_Create attaches a staged script to the wall switch.
        bool laser_console = false;
        bool garage_lift = false;
        // SCRIPTPLAYER fields for the ported SP_Update state machine (MissionSystem::update_script_player).
        // Only read when `generic` is set; see sp_generic_script_players().
        bool generic = false;
        std::array<std::uint32_t, 2> hashes{};  // +28: params 0 and 1
        std::array<std::uint16_t, 2> modes{};   // +38: params 2 and 3 (1 play at once, 8 loop, other = pose and wait)
        bool remove_after = false;              // +53: param 4, the player goes away after the first play
        float damage_threshold = 0;             // +20: param 7, hit damage that releases a hold
        std::uint16_t hit_filter = 0;           // +55: param 8, the only bullet id that counts as a shot
        std::uint16_t enable_channel = 0;       // +50: param 9, nothing runs while this channel is off
        std::uint8_t state = 0;                 // +36
        std::uint8_t index = 0;                 // +42: which of the two scripts is current
        bool unpause = false;                   // +44: SP_UnPause / SP_Activate happened since the last update
        std::uint64_t cooldown_from = 0;        // +52 as the tick it was set on (0 = never)
        float damage = 0;                       // +24: hit damage gathered while held
        std::array<CutscenePlayer*, 2> info{};  // +12
        bool switch_owned = false;              // +0 is a switch: Action goes to Switch_Activate instead
        bool switch_starts_on = false;          // Switch_Create runs the script to its second hold
        bool shot = false;                      // SP_Hit bit 2 gathered this tick
        float hit_damage = 0;                   // SP_GetHitDamage gathered this tick
    };
    // Per-map switch: true when a map's SP_CreateScriptPlayer objects run the ported SP_Update state
    // machine (holds from script event 3 included) instead of the per-level staging in
    // MissionSystem::start_ready_scripts. NF_SP_GENERIC=all|none|<hex level>[,..] overrides the table.
    static bool sp_generic_script_players(std::uint32_t level);
    // Per-map switch: Touch triggers (class 235) are on only while touched, as in Trigger_Calc.
    static bool touch_triggers_momentary(std::uint32_t level);
    // One live script entity (`Script_CreateEntity`): model hash + interpolated key pose.
    // Entity hashes name models (`SP_SetPosRot` drives the object); poses are key offsets
    // composed with the placement transform.
    struct ScriptEntity {
        std::uint32_t hash = 0;
        Vec3 pos{};
        std::array<float, 4> quat{0, 0, 0, 1};
    };
    // Publish movers (+ draw overrides / hides) for script entities whose model hash matches
    // a placement with collision. Called after tick(), before the movers are read.
    // `hide_templates`: a matching placement that is a script template is hidden and not posed.
    void update_script_entities(const std::vector<ScriptEntity>& ents, bool hide_templates = false);
    struct Rotor {  // `rotor_init` (113): spins for the renderer
        std::size_t placement = 0;
        float angle = 0;
    };
    const std::vector<DrawOverride>& draws() const { return draws_; }
    void add_weapon_drop(const Placement& model, int weapon, int rounds);
    void register_photos(const WeaponEvents& events);
    void update_weapon_drops(const std::vector<Toucher>& touchers, float dt_frames, WeaponSystem& weapons,
                             const CollisionWorld& world, const CollisionWorld* moving);
    void append_weapon_drops(std::vector<Placement>& models) const;
    // Debug overlay: every pickup placement and live weapon drop.
    struct PickupInfo {
        Vec3 position{};
        std::uint16_t kind = 0;        // PickupObj::kind; drops report 0 (weapon)
        std::uint32_t arg0 = 0, arg1 = 0;
        bool taken = false, dropped = false;
    };
    std::vector<PickupInfo> pickup_info() const;
    unsigned take_bond_pickups() { const auto count = bond_pickups_; bond_pickups_ = 0; return count; }
    std::optional<Vec3> update_searchlights(const std::vector<Toucher>& touchers, const CollisionWorld& world,
                                           float frames, const CollisionWorld* moving = nullptr);
    // Placements the static draw pass must skip this frame (taken over by draws_).
    const std::vector<std::size_t>& hides() const { return hides_; }
    void hide_placement(std::size_t placement) { hides_.push_back(placement); }
    const std::vector<DynamicBlocker>& dynamic_blockers() const { return dynamic_blockers_; }
    const std::vector<ThirdCamAnchor>& thirdcams() const { return thirdcams_; }
    const std::vector<ScriptPlayerAnchor>& script_players() const { return script_players_; }
    std::vector<ScriptPlayerAnchor>& script_players() { return script_players_; }
    std::vector<SoundRequest> take_sounds();
    bool transient_channel(int channel) const { return transient_channels_[std::size_t(channel)]; }
    // Use-action entry for Movement's `Player_Activate` probe (Cross): toggles the nearest
    // door / switch / lock / monitor / fusebox in the sphere, true when something took it.
    bool activate_at(const Vec3& center, float radius, std::optional<Vec3> actor_pos = std::nullopt);
    bool can_open_load_door(const Vec3& center, float radius) const;
    struct MountedGunView { Vec3 eye; float yaw, pitch, heat; };
    std::optional<MountedGunView> mounted_gun_view() const;
    void update_mounted_gun(World& world, WeaponSystem& weapons, FrameTiming timing, bool allowed);
    void add_script_action_trigger(std::uint16_t channel, const Vec3& center, float reach);
    struct SecurityFeed { Vec3 eye, forward; unsigned number, count; };
    std::optional<SecurityFeed> security_feed() const;
    void advance_security_feed();
    void close_security_feed() { viewed_sensor_.reset(); }
    void add_fuse_colliders(CollisionWorld& collision) const;
    const CollisionWorld* mission_targets() const { return mine_targets_ ? &*mine_targets_ : nullptr; }
    void append_fuse_models(std::vector<Placement>& draws, const CharacterBank& bank) const;
    bool keypad_open() const { return active_keypad_.has_value(); }
    void cancel_keypad() { active_keypad_.reset(); }
    bool submit_keypad(std::string_view code);
    std::string decryptor_display() const;
    std::optional<std::string> take_keypad_hint();
    std::uint16_t q_worm_target(const Vec3& from, const Vec3& to) const;
    std::uint16_t alarm_switch_near(const Vec3& point) const;
    // Music events (`MusicTrigger_Update`: id with value 2) for the music hook.
    std::vector<std::uint32_t> take_music();
    // HUD text (`Hint_Update`, locked doors): (label, frames, type).
    static constexpr int kPickupTextType = 6;  // Pickup_Handler's Text_AddMsg type
    struct Text {
        std::uint32_t label = 0;
        int frames = 180;
        int type = 1;
        std::uint32_t arg_label = 0;
        int count = 0;
    };
    std::vector<Text> take_texts();

    // Cutscene/script hooks.
    void break_near(const std::array<float, 3>& pos);              // `Break_DoBreak` (event 10)
    void set_link_byte(const std::array<float, 3>& pos, std::uint8_t value);  // event 11 (door lock)
    std::size_t door_count() const;
    bool any_door_open() const;
    const std::vector<DoorObject>& doors() const { return doors_; }
    // Live panel transform for the renderer/movers (`Door_Interp` pose).
    void door_pose(DoorObject& d, std::array<float, 16>& out) const;
    // LoadLevel/MoviePlayer requests (level id / script hash, 0 = none).
    std::uint32_t take_load_level();
    std::uint16_t exit_channel() const { return exit_channel_; }
    std::uint16_t consumed_exit_channel() const { return consumed_exit_channel_ < 256 ? consumed_exit_channel_ : 0; }
    void set_section_handoffs(std::map<std::uint32_t, std::uint16_t> handoffs) { section_handoffs_ = std::move(handoffs); }
    std::uint32_t take_movie();

    // Validation: per-class placement counts + issues (unknown classes, dangling params).
    struct Census {
        std::array<std::size_t, 256> per_class{};
        std::vector<std::string> issues;
    };
    Census census() const;

    struct Breakable {
        std::size_t placement = 0;
        float hp = 50;
        std::uint32_t sound = 0;
        std::uint16_t gate = 0;  // Destroy gate channel (param 1); 0 = damage-driven
        std::uint16_t out_channel = 0;  // Destroy_Smash writes param 0
        bool broken = false;
        std::array<float, 3> center{};
        float radius = 1;
        std::size_t damaged_model = SIZE_MAX;
        std::size_t damaged_placement = SIZE_MAX;  // disabled reference for a separately placed wreck
        bool precise_hits = false;
        bool is_break = false;         // class 32 (Break_Create); the rest are Destroy objects
        std::uint32_t break_type = 0;  // Break p0: 2 = glass (shatters into shards)
        bool mounted_laser_gate = false;
        float laser_scorch = 0;
        float signal_frames = 0;
        float blast_radius = 0;
        std::uint8_t blast_power = 0;
    };
    const std::vector<Breakable>& breakables() const { return breakables_; }
    // Placements of glass broken since the last call, for the shard effect.
    std::vector<std::size_t> take_shattered() { return std::exchange(shattered_, {}); }
    // Debris thrown by props broken since the last call (Debris_Create_Loop).
    struct BreakDebris {
        Vec3 point, normal;
        int surface;
    };
    std::vector<BreakDebris> take_break_debris() { return std::exchange(break_debris_, {}); }

private:
    void add_mounted_gun(std::size_t placement, std::uint16_t weapon);
    bool request_mounted_gun(const Vec3& center, const Vec3& actor_pos, float radius);
    struct MountedGun {
        std::size_t placement, barrel;
        Mat4 base, pose;
        float yaw = 0, pitch = 0, heat = 0, cooldown = 0;
        bool overheated = false;
    };
    std::vector<MountedGun> mounted_guns_;
    std::optional<std::size_t> mounted_gun_, requested_mounted_gun_;
    struct LaserTrip {
        std::size_t placement;
        std::uint16_t output, disable;
        std::vector<PathKey> path;
        float duration = 0;
        float phase = 0;
    };
    struct Sensor {
        std::size_t placement = 0;
        std::uint16_t alarm_channel = 0, gate_channel = 0;
        std::uint16_t group = 0; // monitor selector (param 6)
        Vec3 eye{}, forward{};
        float range = 20.0f;      // param 2 (`+64`)
        float half_sin = 0.10f;   // param 1 (`+60 = sin(p1 * 0.5 deg)` [INFERENCE])
        bool tripped = false;
    };
    struct Searchlight {
        std::size_t head = 0, beam = SIZE_MAX, pool = SIZE_MAX;
        std::uint16_t on = 0, off = 0, alarm = 0;
        float phase = 0, yaw = 0, pitch = 0, amp = 0, base_yaw = 0, base_pitch = 0, hold = 0;
    };
    struct Turret {
        std::size_t placement = 0;
        std::uint32_t kind = 0;  // Copter / GunTurret / Shooter / Creature
        float range = 30, damage = 10, period = 60, timer = 0;
        std::uint32_t sound = 0;
    };
    struct Volume {  // Hurt volumes (damage per tick) and mines (authored blast damage/radius)
        std::size_t placement = 0;
        std::uint32_t kind = 0;
        std::uint16_t gate_channel = 0;
        float damage = 10, radius = 2;
        std::uint32_t script = 0;  // mines: explosion script hash (p5); 0 = weapon default
        bool uses_trigger_mesh = false;
        bool spent = false;  // mines: detonated once, then hidden
    };
    struct Switch {
        std::size_t placement = 0;
        std::uint16_t channel = 0, gate = 0;
        std::uint16_t out = 0;  // Lock/Monitor/FuseBox unlock channel (param 1)
        std::uint32_t label = 0;
        std::uint16_t sound = 0, disable = 0;  // Hint sound and disable channel
        bool fired = false;                  // one-shot latches (Hint/SoundTrigger)
        // Switch_Create (0x1adcc0) fields for the ported Switch_Update / Switch_Activate. Only read
        // when `generic` is set; see sp_generic_script_players().
        bool generic = false;
        std::uint16_t delay = 0;             // +16: param 2, updates before the channel flips back
        bool initial = false;                // +22: param 3, the channel's starting value
        bool one_shot = false;               // +25: param 4
        bool state = false;                  // obj+244: the side the switch's script is posed on
        std::uint8_t moves = 0;              // +24: times the script was let go
        std::uint16_t timer = 0;             // obj+246: updates spent away from `initial`
        std::size_t anchor = SIZE_MAX;       // +12: its own script player, in script_players_
    };
    struct MusicTrigger {
        std::uint16_t channel, stop_channel;
        std::uint32_t event;
        bool once;
        float remaining = 0;
        bool retired = false;
    };
    struct PickupObj {
        std::size_t placement = 0;
        std::uint16_t kind = 0;  // param 0: weapon, ammo, key, armour, objective, health, 007 token
        std::uint32_t arg0 = 0, arg1 = 0;
        std::uint16_t channel = 0;
        std::uint32_t sound = 245;  // pickup jingle (param 4, 0xFFFF = default)
        std::uint16_t respawn_units = 0;  // param 5: 10 s units, 0 = one-shot, 0xFFFF = always present
        float respawn_in = 0;
        bool taken = false;
    };
    struct WeaponDrop {
        Placement model;
        Vec3 center;
        float reach;
        int weapon, rounds;
        float remaining;
        // Pickup_Update state 0: the pickup falls from the hand until a floor ray stops it.
        Vec3 min{}, max{};         // model-space box
        Vec3 velocity{};           // units/s
        int flat_axis = 1;         // thinnest box axis; it turns to face up so the gun ends lying on its side
        bool grounded = false, settled = false;
    };
    struct StaticNote {  // ambience/visual/static: kept for census + renderer only
        std::size_t placement = 0;
        std::uint32_t cls = 0;
    };

    const StaticInstance* statics(std::size_t placement) const;
    std::array<float, 3> placement_pos(std::size_t placement) const;
    void object_bounds(std::size_t placement, std::array<float, 3>& mn, std::array<float, 3>& mx) const;
    const TriggerObject* load_door_at(const Vec3& center, float radius) const;
    bool activate_load_level(const TriggerObject& trigger, bool signalled);
    void fall_weapon_drop(WeaponDrop& drop, float dt, const CollisionWorld& world, const CollisionWorld* moving) const;
    bool touch_test(std::size_t placement, const Toucher& t) const;
    bool use_door(DoorObject& d, const Vec3& from);  // `Door_Activate` toggle/deny for one use edge
    void set_door_target(DoorObject& door, bool open, const Vec3& from);
    void smash(Breakable& b, WeaponSystem* weapons = nullptr);
    void update_switch(Switch& sw);  // Switch_Update (0x1adea8), generic maps only
    bool use_switch(Switch& sw);   // switch toggle / lock-out set for one use edge
    void tick_switches(const std::vector<Toucher>& touchers, const std::vector<bool>& use_pressed);
    void tick_damage(const std::vector<Toucher>& touchers, const WeaponEvents& weapon_events, float dt_frames,
                     WeaponSystem* weapons, const HurtSink& hurt,
                     const CollisionWorld* world, const CollisionWorld* moving);
    bool collect_arms_pickup(WeaponSystem& weapons, int slot, bool ammo_only, int id, int rounds);

    Level& level_;
    std::uint32_t level_id_ = 0;
    int difficulty_;
    sp::SwitchChannels& channels_;
    CollisionWorld trigger_volumes_;
    std::vector<TriggerObject> triggers_;
    struct PhotoSubject { std::size_t placement; std::uint16_t channel; };
    std::vector<PhotoSubject> photo_subjects_;
    struct ScriptActionTrigger { std::uint16_t channel; Vec3 center; float reach; };
    std::vector<ScriptActionTrigger> script_action_triggers_;
    std::vector<LaserTrip> laser_trips_;
    struct QWormComputer {
        std::size_t placement;
        std::uint16_t install_channel;
    };
    std::vector<QWormComputer> q_worm_computers_;
    struct Keypad {
        std::size_t placement;
        std::uint16_t unlock_channel, code_index;
        Mat4 pose;
        Vec3 face;
        float progress = 0, aim_grace = 0;
        int digits = 0;
    };
    std::vector<Keypad> keypads_;
    std::array<std::array<char, 4>, 51> keypad_codes_{};
    struct CodeReader { std::size_t placement; std::uint16_t code_index; std::uint16_t read_channel; };
    std::vector<CodeReader> code_readers_;
    std::optional<std::size_t> active_keypad_, decryptor_target_;
    Vec3 keypad_actor_{};
    std::optional<std::string> keypad_hint_;
    void unlock_keypad(const Keypad& pad, const Vec3& from);
    void update_keypads(const WeaponEvents& weapons, float frames);
    bool door_locked(const DoorObject& door) const;
    std::array<bool, 256> transient_channels_{};
    LaserTestState laser_tests_;
    void update_laser_tests(float frames);
    std::vector<DoorObject> doors_;
    std::vector<Breakable> breakables_;
    std::vector<Sensor> sensors_;
    struct Monitor { std::size_t placement; std::uint16_t group; };
    std::vector<Monitor> monitors_;
    std::optional<std::size_t> viewed_sensor_;
    struct FuseBox {
        std::size_t placement;
        std::uint16_t green, alarm;            // p1 / p2: set when wire group 0 / 1 is cut
        std::uint16_t green_done, alarm_done;  // p3 / p4: second channel of each group
        bool wired;                            // the Countdown cabinet, whose two wires are modelled
        bool green_cut = false, alarm_cut = false;
    };
    std::vector<FuseBox> fuse_boxes_;
    std::vector<std::pair<std::uint16_t, std::uint16_t>> channel_clears_;
    bool sensor_enabled(const Sensor& sensor) const;
    std::optional<std::size_t> security_monitor_at(const Vec3& center, float radius, const Vec3& actor) const;
    std::vector<Searchlight> searchlights_;
    std::optional<CollisionWorld> mine_targets_;
    std::vector<bool> trigger_meshes_;
    std::vector<Turret> turrets_;
    std::vector<Volume> volumes_;
    std::vector<Switch> switches_;
    std::vector<MusicTrigger> music_triggers_;
    std::vector<PickupObj> pickups_;
    std::vector<WeaponDrop> weapon_drops_;
    std::vector<StaticNote> statics_;
    std::vector<TriggerObject> multiplex_;  // types 3/4/5/12 live here (same update, no volume)
    std::vector<ThirdCamAnchor> thirdcams_;
    std::vector<ScriptPlayerAnchor> script_players_;
    std::vector<Rotor> rotors_;
    std::vector<Mover> movers_;
    std::vector<DrawOverride> draws_;
    std::vector<std::size_t> hides_;  // placements the static pass must skip (doors/rotors/broken/taken)
    std::vector<DynamicBlocker> dynamic_blockers_;
    std::vector<SoundRequest> sounds_;
    std::vector<std::size_t> shattered_;
    std::vector<BreakDebris> break_debris_;
    std::vector<std::uint32_t> music_;
    std::vector<Text> texts_;
    // World-space bounds per placement with collision (touch tests + movers).
    std::unordered_map<std::size_t, std::pair<std::array<float, 3>, std::array<float, 3>>> bounds_;
    // Model-space solid leaves per script-driven placement (parsed once from the model's
    // collision BVH, pass-through tris skipped) and the last published world max per merged
    // group (for the mover displacement; regrouping resets it, which is benign).
    struct ScriptSolid {
        std::vector<std::pair<std::array<float, 3>, std::array<float, 3>>> leaves;
        std::vector<std::array<float, 3>> last_max;
    };
    std::unordered_map<std::size_t, ScriptSolid> script_solids_;
    std::uint32_t load_level_ = 0, movie_ = 0;
    std::uint16_t exit_channel_ = 0;
    std::uint16_t consumed_exit_channel_ = 0;   // the channel that fired the load point
    std::map<std::uint32_t, std::uint16_t> section_handoffs_;   // destination level -> channel
    unsigned bond_pickups_ = 0;
    std::array<std::uint8_t, 256> prev_{};  // channel snapshot for rising edges
    std::array<std::uint64_t, 256> channel_activated_{};
    std::uint64_t tick_ = 0;

    static CollisionWorld make_volumes(Level& level);
};

}  // namespace nf

#pragma once

#include <array>
#include <memory>
#include <optional>
#include <string_view>
#include <vector>

#include "assets/anim.hpp"
#include "driving/driving_checkpoint.hpp"
#include "driving/car_weapons.hpp"
#include "driving/drive_session.hpp"
#include "driving/mission_data.hpp"
#include "driving/scene_path.hpp"
#include "driving/script_runtime.hpp"

namespace nf::driving {

// MIS3 opening encounter. Zoe follows the course while Bond controls the mounted
// weapon independently. The driver pose, gun aim and camera cuts share one tick.
class AlpineEscape : private ScriptRuntime::Host {
public:
    static constexpr std::size_t kGarageDoorInstance = 3351;
    static constexpr std::size_t kExitDoorInstance = 3348;
    static constexpr std::size_t kIntactGarageInstance = 3345;
    static constexpr std::size_t kWreckGarageInstance = 3344;
    static constexpr std::size_t kBombInstance = 3392;
    static constexpr std::size_t kHillTokenInstance = 3333;
    static constexpr std::size_t kHillShackInstance = 3390;
    static constexpr Vec3 kHillToken{375.027f, 1.781f, -297.116f};
    static constexpr std::size_t kOtherShutters[] = {3347, 3349, 3350, 3352};
    // Every garage shutter the mission script opens, in the order `shutter_frame` indexes them.
    static constexpr std::size_t kShutters[] = {3351, 3348, 3347, 3349, 3350, 3352};
    static constexpr std::size_t kGrateInstance = 3342;
    static constexpr std::size_t kChaletDoorInstance = 3336;
    static constexpr std::size_t kChaletDoorExteriorInstance = 145;
    static constexpr std::size_t kChaletWindowInstances[] = {3338, 3340, 3341};
    static constexpr Vec3 kChaletDoor{1831.958f, -235.882f, 57.128f};
    static constexpr Vec3 kChaletWindow{1875.254f, -239.963f, 10.536f};
    static constexpr std::size_t kBridgeInstance = 3334;
    static constexpr std::size_t kRavineArmorInstance = 3672;
    static constexpr Vec3 kBridgeCenter{1744.490f, -171.5f, 239.904f};
    static constexpr std::size_t kGateLeaves[] = {3686, 3687};
    static constexpr Vec3 kGateCenter{1637.73f, -170.45f, 278.61f};
    static constexpr Vec3 kGratePosition{916.941f, -92.586f, 134.562f};
    static constexpr std::string_view kSpeech[] = {
        "sno_r_bond_1.asf", "sno_r_zoe_10a.asf", "sno_r_zoe_10b.asf", "chicken.asf", "gateclose.asf",
        "007logo.asf", "bridgeblow.asf", "chalet.asf", "snowcave.asf", "sno_r_bond_10.asf",
    };

    struct Guard {
        Vec3 position{};
        Vec3 destination{};
        float appears_at = 0;
        float yaw = 0;
        float turn_rate = 0;
        float health = 36;
        float fire_at = 0;
        bool active = false;
        float step_distance = 0;
        bool sled = false;
        float lane = 0;
        float lead = 0;
        bool forest = false;
        Vec3 fall_velocity{};
        float fall_angle = 0;
        float fall_spin = 0;
        bool landed = false;
        Vec3 sled_wreck{};
        float sled_drift = 0;
        float sled_roll = 0;
        int element = -1;      // AIEl record of a soldier the mission script controls
        bool dormant = false;  // waiting for the script's EActivateAIElement
        bool hold_fire = false;  // EAIElementFireOff
        // A script sled (AIEl kind 1). `supersnow` is the two-seat model with a rear gunner; the gunner is
        // not modelled yet. `role` picks which of the port's movement patterns it rides.
        bool two_seat = false;
        int role = 0;
        float activated_at = -1;
        // The crew (AIEl +0x7C count, 32-byte records from +0x80). Seat type 14 is the armed rider of a
        // single-seat sled; 16 the driver and 15 the rear gunner of a two-seater.
        struct Rider {
            int type = 0;
            float health = 0;
            int accuracy = 0, damage_modifier = 0;
            float range = 0;
            bool armed = false;
            float hurt_at = -10;
        };
        std::array<Rider, 2> riders{};
        int rider_count = 0;
        // The two-seater's turret gun, from the element's AICo command: seconds between shots (below
        // zero = off) and damage modifier in percent.
        float turret_interval = -1;
        int turret_modifier = 0;
        float turret_sound_at = 0;
        // The turret's angle from the sled's heading, in turns (0..1, 0.75 = towards +x of a sled facing +z),
        // and whether it has reached its target's bearing; it only fires then (TurnTurret 0x12f170).
        float turret = 0;
        bool turret_on = false;
        // How a script sled's rider left it: thrown clear after being shot, or blown off with the sled.
        // `body` is the thrown rider (the sled's own wreck is `sled_wreck`), `died_at` the mission clock.
        bool blown_off = false;
        float died_at = -1;
        Vec3 body{}, body_velocity{};
        float body_yaw = 0;
        // The AICo command in force: which tagged route the sled drives and how its speed is chosen.
        int command = -1, order = -1, route = -1, attack = 0;   // default command, command in force
        float route_s = 0, drive_speed = 0, limit = 0, min_distance = 0, scaler = 1;
        // A script soldier's record values (AIEl +0x68, +0x64, +0x74): chance in percent of an exactly aimed
        // shot, damage modifier in percent, and firing range.
        int accuracy = 0, damage_modifier = 0;
        float range = 0;
        // A soldier on foot: weapon (AIEl +0x60: 1 machine gun, 2 bazooka), character table index (+0x5C),
        // entry animation code (+0x70), in-place deaths only (+0x74 in {1, 4, 5}) and the way the record
        // faces. `hit_zone` is the body zone of the last hit
        // (1 head, 2 / 3 upper body right / left, 5 abdomen, 6 / 7 leg right / left; 0 none).
        // `kind` is the record's word at +0x58: a soldier of kind 10 never runs from a vehicle. `avoids` once
        // the script's ESetAvoidZone names him: he may duck or side-step when aimed at.
        int weapon = 1, look = 21, entry = 0, kind = 10;
        bool claustrophobic = false, puppet = false, avoids = false;
        float facing = 0;
        int hit_zone = 0;
        float hurt_at = -10, fired_at = -10;
    };

    struct Barrel {
        Vec3 center;
        bool destroyed = false;
    };

    struct Blast {
        Vec3 center;
        float scale;
        // The GFX gallery effect to draw, when the script names the kind; otherwise chosen from the scale.
        std::string_view effect{};
    };

    // A seated guest of the chalet: one of the road network's "special ped" points (an `rs` segment with
    // flag 0x100 and an id in byte +89). `reacted_at` is the mission clock when the sled threatened it.
    struct ChaletGuest {
        Vec3 position{};
        float yaw = 0;
        int id = 0;
        float reacted_at = -1;
    };
    const auto& chalet_guests() const { return chalet_guests_; }
    // A vehicle the script moves along authored splines (AI navigate mode 5): the van and the 4x4 of the
    // road collision and the two helicopters. `pose` is the spline's own key pose at `time` (path units, 30
    // a second at throttle 1); its first column is the way the vehicle faces.
    struct SceneActor {
        int element = -1;
        std::string_view model;
        bool helicopter = false;
        bool active = false, wrecked = false;
        int spline = -1, next = -1, command = -1;
        float time = 0, throttle = 1, desired = 1, accel = 1;
        int delay = 0;
        Mat4 pose = identity();
        std::optional<Vec3> goal;      // a point to fly to once ordered off its spline
        int rockets = 0;               // rockets still to fire at `aim` (below zero: no limit)
        float rate = 0.5f, cooldown = 0, ordered_at = -1;
        Vec3 aim{};
    };
    const std::vector<SceneActor>& scene_actors() const { return scene_actors_; }
    // The road collision as the script stages it: seconds since the sled was put on its spline, or below
    // zero outside the scene.
    bool road_scene() const { return stage_ == Stage::RoadCut && road_scripted_; }
    // A script soldier whose state machine the renderer runs on the game's clips (it owns them): from the
    // first call the soldier stands and faces where the clips put him and fires only through guard_shot,
    // once for every Fire event of a clip.
    void guard_puppet(std::size_t guard, const Vec3& position, float yaw);
    void guard_shot(std::size_t guard, const DriveSession& session);
    // The rider of a single-seat script sled whose clips the renderer plays: from this call he fires only
    // through guard_shot, once for every Fire event of a fire clip.
    void rider_puppet(std::size_t guard);
    void startle_guests(const Vec3& source, float range_squared);
    float chalet_rail_age(std::size_t rail) const { return clock_ - chalet_rail_at_[rail]; }
    bool chalet_rail_broken(std::size_t rail) const { return chalet_rail_at_[rail] >= 0; }

    AlpineEscape(DriveSession& session, const CarpFile& carp, const MissionData& data, const TrackRenderExtras& extras,
                 DrivingCheckpoint checkpoint = DrivingCheckpoint::Garage, int difficulty = 0);

    // Returns incoming damage this tick. Sound events use the common driving mixer.
    float tick(const PadState& pad, DriveSession& session, std::vector<SoundEvent>& sounds);
    const CameraPose& camera() const { return camera_; }
    const std::vector<Guard>& guards() const { return guards_; }
    const Vec3& shot_end() const { return shot_end_; }
    float shot_seconds() const { return shot_seconds_; }
    float door_lift() const { return door_lift_; }
    float exit_door_lift() const { return exit_door_lift_; }
    // Frame of a scripted prop's animation (EPlaySystemAnim on `instance`), or -1 before it plays.
    float prop_frame(std::size_t instance) const;
    // The sled's velocity when it smashed through a prop (EPlaySystemAnim type 4), or zero.
    Vec3 prop_push(std::size_t instance) const {
        const auto push = prop_push_.find(instance);
        return push == prop_push_.end() ? Vec3{} : push->second;
    }
    // Frame of garage shutter `kShutters[shutter]` on its roll-up animation; 0 is closed.
    float shutter_frame(std::size_t shutter) const;
    // True while the opening is run by the disc's mission script (a fresh start from the garage).
    bool scripted() const { return script_ != nullptr; }
    int ammo() const { return ammo_; }
    bool locked() const { return lock_.has_value(); }
    // A world point under the gun sight, which the aim assist slides away from the centre of the view.
    const Vec3& sight() const { return sight_; }
    // The bomb's countdown cut. With the script it runs from the sled crossing trigger 223 on its way out
    // (EPlayCameraSpline on path_BombCamera) to trigger 224 (EEndCameraAnim), about five seconds, and the
    // garage goes up just after. Without it, the port's short staged version.
    bool timer_cut() const {
        return script_ ? bomb_cut_ : departure_ >= kTimerCutStart && departure_ < kGarageDetonation;
    }
    bool garage_blast_cut() const {
        return !script_ && departure_ >= kGarageDetonation && departure_ < kDepartureCutEnd;
    }
    bool garage_destroyed() const { return garage_detonated_at_ >= 0; }
    float garage_blast_age() const { return clock_ - garage_detonated_at_; }
    bool token_visible() const { return token_revealed_ && !token_collected_; }
    bool token_collected() const { return token_collected_; }
    bool hill_shack_destroyed() const { return token_revealed_; }
    float token_notice() const { return token_notice_; }
    float clock() const { return clock_; }
    int timer_digit() const;
    const std::vector<Barrel>& barrels() const { return barrels_; }
    const std::vector<Blast>& blasts() const { return blasts_; }
    bool exterior() const {
        return timer_cut() || garage_blast_cut() || stage_ == Stage::RoadCut ||
               stage_ == Stage::HeadOn || stage_ == Stage::GateCut || stage_ == Stage::BridgeCut ||
               stage_ == Stage::ChaletExit || stage_ == Stage::CaveJump || trail_end();
    }
    bool checkpoint() const { return passed_opening_; }
    bool in_chalet() const { return stage_ == Stage::ChaletInterior; }
    bool chalet_chase() const { return stage_ == Stage::ChaletChase; }
    bool chalet_door_broken() const { return chalet_door_at_ >= 0; }
    bool chalet_window_broken() const { return chalet_window_at_ >= 0; }
    float chalet_door_age() const { return clock_ - chalet_door_at_; }
    float chalet_window_age() const { return clock_ - chalet_window_at_; }
    bool trail_end() const { return stage_ == Stage::TrailEnd || script_won_; }
    bool grate_broken() const { return grate_broken_; }
    bool gate_waiting() const { return stage_ == Stage::GateHold; }
    bool gate_destroyed() const { return gate_destroyed_; }
    bool bridge_destroyed() const { return bridge_destroyed_at_ >= 0; }
    float bridge_blast_age() const { return clock_ - bridge_destroyed_at_; }
    bool pursuing_helicopter() const { return stage_ == Stage::Ravine; }
    bool show_ravine_objective() const { return pursuing_helicopter() && stage_time_ < 5.5f; }
    const std::optional<Mat4>& helicopter() const { return helicopter_; }
    std::optional<Vec3> bridge_rocket() const;
    std::optional<Vec3> helicopter_round() const;
    bool ravine_armor_collected() const { return ravine_armor_collected_; }
    float gate_closure() const { return gate_closure_; }
    bool grenade_selected() const { return grenade_selected_; }
    int grenade_ammo() const { return grenade_ammo_; }
    const Projectile& grenade() const { return grenade_; }
    bool armor() const { return armor_; }
    float armor_points() const { return armor_points_; }
    bool took_damage() const { return took_damage_; }
    unsigned shots_fired() const { return shots_fired_; }
    unsigned weapon_hits() const { return weapon_hits_; }
    const char* objective() const;

private:
    static constexpr float kTimerCutStart = 0.2f;
    static constexpr float kTimerZero = 1.75f;
    static constexpr float kGarageDetonation = 1.97f;
    static constexpr float kDepartureCutEnd = 3.55f;

    enum class Stage {
        Garage, Escape, RoadCut, Chase, Pursuit, HeadOn, ForestRun, GateCut,
        GateApproach, GateHold, GateClear, BridgeCut, Ravine, ChaletInterior, ChaletExit, ChaletChase,
        CaveJump, TrailEnd
    };

    void start_at(DriveSession& session, DrivingCheckpoint checkpoint);
    void begin_chalet_chase(std::size_t route_point);
    void advance_bridge(DriveSession& session);
    void advance_chalet(DriveSession& session);
    void update_chalet(const DriveSession& session, std::vector<SoundEvent>& sounds);
    Vec3 sample_chase(float distance) const;
    void follow_scene_sled(DriveSession& session, const Mat4& pose, float height_offset);
    void update_helicopter();
    float tick_helicopter_attack(const DriveSession& session, std::vector<SoundEvent>& sounds);

    void advance_driver(DriveSession& session);
    void follow_ground(DriveSession& session, Vec3 position);
    void update_camera(const DriveSession& session);
    float tick_guards(const DriveSession& session, std::vector<SoundEvent>& sounds);
    void place_sled(Guard& guard, const DriveSession& session, float distance, float lane, bool oncoming, bool was_active);
    void tick_gun(const PadState& pad, const DriveSession& session, std::vector<SoundEvent>& sounds);
    void update_grenade(const DriveSession& session, std::vector<SoundEvent>& sounds);
    bool visible(const DriveSession& session, const Vec3& target) const;
    Barrel* barrel_hit(const Vec3& origin, const Vec3& direction, float& nearest);
    void damage_guard(Guard& guard, float damage, const Vec3& impulse, std::vector<SoundEvent>& sounds);
    void advance_fall(Guard& guard, const DriveSession& session);
    void explode(const Vec3& center, float scale, float radius, std::string_view sound,
                 const DriveSession& session, std::vector<SoundEvent>& sounds);
    void detonate(Barrel& barrel, const DriveSession& session, std::vector<SoundEvent>& sounds);

    // ScriptRuntime::Host
    void event(const ScriptEvent& event, bool immediate) override;
    float target_health(int kind, int ai_element) override;
    Guard* soldier(int element);

    std::unique_ptr<ScriptRuntime> script_;
    std::vector<SoundEvent>* script_sounds_ = nullptr;
    std::array<float, std::size(kShutters)> shutter_opened_at_{};
    bool leave_garage_ = false;
    bool immune_ = false;   // EPlayerSetImmunity
    bool script_garage_blast_ = false;   // the script played the garage's explosion sound
    // The CPU driver's target speed is the script's factor (EAutoDriveSpeedChange) times the speed stored on
    // the road segment under the sled (`rs` record +76).
    struct RoadSpeed {
        Vec3 a, b;
        float speed;
    };
    std::vector<RoadSpeed> road_speeds_;
    float drive_factor_ = 0, halted_ = 0;
    float script_yaw_ = 0;   // ESetAutoDriveCamOn / OnMovie: the gunner's starting yaw, radians
    // Camera cuts: the script's splines (AISp) are the level's named paths, so EPlayCameraSpline names the
    // cut to start and EEndCameraAnim ends it.
    std::vector<std::string> spline_names_;
    std::uint32_t soldier_random_ = 0x1234567u;
    float soldier_shot(const Guard& guard, float distance);
    float soldier_shot(int accuracy, int damage_modifier, float distance);
    void set_command(Guard& guard, int command);
    float drive_script_sled(Guard& guard, const DriveSession& session, std::vector<SoundEvent>& sounds);
    struct Route {
        std::vector<Vec3> points;
        std::vector<float> distances;
    };
    std::map<int, Route> routes_;
    int difficulty_ = 0;
    bool head_on_cut_ = false, gate_cut_ = false, cut_over_ = false;
    float road_speed(const Vec3& position) const;
    void reset_aim();

    std::vector<Barrel> barrels_;
    std::vector<Blast> blasts_;
    std::vector<Vec3> bomb_camera_;
    float departure_ = 0, garage_detonated_at_ = -1, token_notice_ = 0;
    bool token_revealed_ = false, token_collected_ = false;

    std::vector<Vec3> escape_path_, pickup_path_, chase_path_, head_on_camera_, gate_camera_;
    std::vector<float> chase_distances_;
    std::vector<Guard> guards_;
    Stage stage_ = Stage::Garage;
    CameraPose camera_{};
    float clock_ = 0, stage_time_ = 0;
    float door_lift_ = 0, exit_door_lift_ = 0;
    float speed_ = 0, heading_ = 1.079f;
    float turn_rate_ = 0;
    unsigned shots_fired_ = 0, weapon_hits_ = 0;
    float course_y_, heave_speed_ = 0;
    float chase_distance_ = 0;
    std::size_t opening_end_ = 0;
    std::size_t oncoming_rider_ = 0;
    std::size_t forest_checkpoint_ = 0;
    std::size_t gate_stop_ = 0;
    std::size_t bridge_entry_ = 0;
    ScenePath bridge_camera_, bridge_sled_, bridge_heli_, ravine_heli_;
    ScenePath chalet_interior_, chalet_exit_sled_, chalet_exit_camera_, chalet_reverse_camera_;
    ScenePath chalet_pursuer_path_, chalet_heli_, post_chalet_heli_;
    ScenePath cave_sled_, cave_camera_, cave_heli_;
    std::size_t chalet_entry_ = 0, chalet_rejoin_ = 0, chalet_pursuer_ = 0;
    std::size_t lower_forest_ = 0;
    std::size_t chalet_runout_ = 0;
    float chalet_door_at_ = -1, chalet_window_at_ = -1;
    float chalet_rail_at_[2]{-1, -1};
    Trigger chalet_speech_{}, chalet_mix_{};
    bool chalet_spoke_ = false, chalet_mix_started_ = false;
    std::vector<ChaletGuest> chalet_guests_;
    float puppet_damage_ = 0;
    std::vector<Vec3> puppet_shots_;   // where soldiers fired from since the last tick, for the sound
    std::optional<Mat4> helicopter_;
    std::vector<SceneActor> scene_actors_;
    std::optional<SoundEvent> held_stream_;   // a prebuffered stream waiting for EReleaseStream
    std::vector<std::optional<ScenePath>> splines_;   // by AISp index; empty when the track has no such path
    struct Rocket {
        Vec3 from, to;
        float fired_at, lands_at;
    };
    std::vector<Rocket> rockets_;
    bool road_scripted_ = false, road_released_ = false, road_release_pending_ = false;
    SceneActor* scene_actor(int element);
    int spline_index(std::string_view name) const;
    float tick_scene_actors(const DriveSession& session, std::vector<SoundEvent>& sounds);
    float bridge_destroyed_at_ = -1;
    float helicopter_attack_at_ = 0;
    struct Strafe {
        Vec3 muzzle, impact;
        float starts_at;
    };
    std::optional<Strafe> strafe_;
    bool ravine_armor_collected_ = false;
    bool passed_opening_ = false;
    bool grate_broken_ = false;
    bool gate_destroyed_ = false, grenade_selected_ = false, switch_was_down_ = false;
    bool collected_grenades_ = false;
    float gate_closure_ = 0;
    std::map<std::size_t, float> prop_played_at_;
    std::map<std::size_t, Vec3> prop_push_;
    Vec3 player_velocity_{};   // EPlaySystemAnim by instance
    float gate_closing_since_ = -1;   // EPathChangeThrottleStatic on the gate leaves
    bool bomb_cut_ = false;
    float script_damage_ = 0;         // EDamagePlayer, waiting for this tick's damage total
    bool script_won_ = false;         // EPlayerWin
    bool gate_stopped_ = false;       // the gate control was shot before the leaves met
    int grenade_ammo_ = 0;
    Projectile grenade_{};
    Vec3 sled_up_{0, 1, 0};
    std::size_t waypoint_ = 0;
    float yaw_ = 0, pitch_ = 0;
    std::optional<std::size_t> lock_;
    Vec3 sight_{}, sight_offset_{};
    int ammo_ = 3000;
    float next_shot_ = 0, shot_seconds_ = 0;
    bool armor_ = false;
    float armor_points_ = 0;
    bool took_damage_ = false;
    Vec3 shot_end_{};
};

}  // namespace nf::driving

#pragma once

#include <array>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "driving/ai_driver.hpp"
#include "driving/alpine_escape.hpp"
#include "driving/car_weapons.hpp"
#include "driving/drive_session.hpp"
#include "driving/driving_hud.hpp"
#include "driving/mission_data.hpp"
#include "driving/paris_intro.hpp"
#include "driving/road_network.hpp"
#include "driving/scene_path.hpp"
#include "game/input.hpp"

namespace nf::driving {

// A playable driving mission (DRIVING.ELF gameplay): the player vehicle (DriveSession: car,
// submarine or ultralight), AI traffic/enemies from the track's AIEl roster plus ambient traffic
// up to the world MAX_TRAFFIC, car weapons/gadgets/pickups/damage, checkpoint objectives with
// win/lose, and the HUD feed. Per-mission behaviour:
//
//   paris      escape: follow the route to the finish, henchmen pursuers + bombvan runners,
//              scripted helicopter gunship, Paris traffic, roadblocks.
//   alps       snowmobile escape (supersnow vs small_snowmobile pursuers + paris_hench).
//   alps2      alpine chase (vanquishalps, police + helicopter hunters, traffic).
//   underwater submarine run (vanquishsub vs alpha_sub hunters + mini_subs, mines, torpedoes).
//   jungle1    jungle truck run (checkpoints, jungle_hench pursuers, ultralight/jungleheli air).
//   jungle2    ultralight flight (air checkpoints, patrolboat/jungletank flak).
//   jungle3    ultralightbig assault (destroy the fodbase target, survive).
//   race       3-lap checkpoint race vs 3 AI (position + timer).
//
// Objective structure, trigger wiring and exact AI personalities are functional equivalents
// [INFERENCE]; spawn positions/types, road layout, rosters, weapons fit, sounds and cameras are
// data/spec-driven (see docs/driving-missions.md). Ticks at kTickHz (60 Hz).
enum class MissionState { Running, Won, Lost };

// One loaded car model for rendering (mission-owned copies for AI cars).
struct CarModel {
    SceneMesh body;
    std::array<SceneMesh, 4> wheels{};
    SshFile shapes;
    Vec3 half{};
    bool has_wheels = false;
};

struct AiCar {
    std::unique_ptr<AiDriver> driver;
    std::string car;
    int model = -1;     // into Mission::models_, -1 = player-model fallback
    int node = -1;      // current road node (rs index: a spine_ value)
    int walk = -1;      // position inside spine_ (monotonic route progress)
    int lap = 0;
    float lap_progress = 0;
    int roster_slot = -1;
    bool active = true;  // authored actor waiting offstage until a mission trigger
    bool smoke_evaded = false;
    int lane_direction = 0;  // +1 / -1 for traffic following the alpine road in either direction
    float lane_distance = 0;
    int paris_lane = -1;
    float paris_lost_road_time = 0.0f;
    std::vector<Vec3> flight_waypoints;
    std::size_t flight_waypoint = 0;
    std::size_t flight_loop = 0;
    bool live() const { return active && driver && driver->weapons().alive(); }
};

// Original MIS4 speech stream links attached to route volumes.
struct VanquishRadioCue { int element; std::string_view stream; };
inline constexpr VanquishRadioCue kVanquishRadioCues[] = {
    {231, "alp_r_m_1.asf"},
    {317, "par_r_comp_19.asf"},
    {321, "par_r_comp_19.asf"},
    {258, "par_r_comp_19.asf"},
    {248, "par_r_comp_98.asf"},
    {239, "alp_q1.asf"},
    {292, "alp_r_q_5.asf"},
};
inline constexpr std::string_view kVanquishBondSting = "007logo.asf";
inline constexpr std::string_view kVanquishBridgeMix = "bridgejump.asf";
inline constexpr std::string_view kVanquishCargoMix = "cargoflyby.asf";
inline constexpr std::string_view kVanquishDispatchRadio = "alp_r_q_11.asf";
inline constexpr std::string_view kVanquishApproachRadio = "alp_r_q_7.asf";
inline constexpr std::string_view kVanquishHurryRadio = "alp_r_q_13.asf";
inline constexpr std::string_view kVanquishPursuerRadio = "alp_r_q_16.asf";
inline constexpr std::string_view kVanquishFailureRadio = "alp_r_m_18.asf";
inline constexpr std::string_view kVanquishFadeMusic = "FadeExtractionMusic";

struct Pickup {
    Vec3 pos{};
    std::string kind;   // missiles/rockets/oil/smoke/emp/boost/shield/health/...
    float respawn = 0;  // seconds until it returns (0 = present)
};

class Mission {
public:
    // `car` empty = the mission default (player_car_for()).
    Mission(DrivingLevel& level, const std::string& car, bool alpine_gunner = false,
            DrivingCheckpoint checkpoint = DrivingCheckpoint::Garage);
    ~Mission();

    void tick(const PadState& pad);
    MissionState state() const { return state_; }
    const std::string& banner() const { return banner_; }

    DriveSession& session() { return session_; }
    const DriveSession& session() const { return session_; }
    const DrivingHud& hud() const { return hud_; }
    const AlpineEscape* alpine() const { return alpine_.get(); }
    const ParisIntro* paris_intro() const { return paris_intro_.get(); }
    const MissionData& data() const { return data_; }
    const RoadNetwork& road() const { return road_; }
    // Spine node ids in route order (for progress display/probing).
    const std::vector<int>& spine() const { return spine_; }

    const std::vector<AiCar>& ai() const { return ai_; }
    const std::vector<CarModel>& models() const { return models_; }
    const std::vector<Projectile>& projectiles() const { return projectiles_; }
    const std::vector<HazardZone>& zones() const { return zones_; }
    const std::vector<Pickup>& pickups() const { return pickups_; }
    std::optional<Vec3> vanquish_missile_target() const;
    const std::optional<CameraPose>& vanquish_scene_camera() const { return vanquish_scene_camera_; }
    const std::optional<CameraPose>& paris_chase_camera() const { return paris_chase_camera_; }
    std::optional<Mat4> vanquish_plane_pose() const;
    int vanquish_shots() const { return vanquish_shots_; }
    int vanquish_hits() const { return vanquish_hits_; }
    std::vector<SoundEvent> drain_sfx();
    // Checkpoints remaining (for progress display/probing).
    std::size_t checkpoints_left() const { return gates_.size(); }
    // Position of the next checkpoint gate (player position when none remain).
    Vec3 next_checkpoint() const;
    // Route progress 0..1 along the spine (for HUD progress + probing).
    float route_progress() const;
    // Live autopilot telemetry (probing/debugging stalls).
    struct PlayerDebug {
        Vec3 pos{}, target{};
        float speed = 0, yaw = 0, d0 = 0;
        int walk = -1;
        bool kturn = false, rolling = false, braking = false;
    };
    PlayerDebug player_debug() const;
    // Vehicle-side of Movement-2's board/leave API (GT_LoseControl equivalent): autopilot drives
    // the player vehicle (engine idles through the normal audio path).
    void set_autodrive(bool on) { autodrive_ = on; }
    bool autodrive() const { return autodrive_; }

    // Render matrices for AI car i (body + wheels) and helicopters.
    Mat4 ai_body_matrix(std::size_t i) const;
    Mat4 ai_wheel_matrix(std::size_t i, int wheel) const;
    Mat4 heli_matrix(const AiDriver& heli) const;

private:
    void update_walk();  // monotonic route progress for autopilot/checkpoints/AI
    void build_gates();  // checkpoint trigger volumes along the spine, in route order
    void tick_recoveries();  // lost/progress/gate respawns (all drivers)
    void tick_vanquish_recovery();
    void tick_districts();  // district-seam loading cuts (driver-agnostic respawn)
    void spawn_ai(bool alpine_compound = false);
    void spawn_traffic();
    void build_vanquish_traffic_road();
    TrafficTarget vanquish_traffic_target(AiCar& car, const Vec3& player);
    void retire_vanquish_traffic(const Vec3& player);
    void resolve_vanquish_car_contacts();
    void spawn_pickups();
    void tick_player(const PadState& pad);
    void tick_track_prop_sounds();
    void tick_ai(float now);
    void build_paris_lanes();
    bool place_paris_traffic(AiCar& actor, int index) const;
    void update_paris_pursuit_routes(const Vec3& player);
    TrafficTarget paris_lane_target(AiCar& actor, const Vec3& player);
    void start_paris_chase(DrivingCheckpoint checkpoint = DrivingCheckpoint::ParisChase);
    void tick_paris_chase(const Vec3& previous);
    bool tick_paris_bridge();
    bool tick_paris_finale();
    void launch_paris_van(std::size_t route_node = 0);
    void tick_paris_van(AiCar& van);
    std::optional<Mat4> paris_van_scene_pose(const AiCar& actor) const;
    void set_paris_actor(int slot, AiRole role, bool active = true);
    void tick_vanquish_script(const Vec3& previous);
    void start_vanquish_checkpoint(DrivingCheckpoint checkpoint);
    void load_vanquish_finale();
    void begin_vanquish_extraction();
    bool tick_vanquish_finale();
    bool vanquish_finale_target(const AiCar& actor) const;
    void set_vanquish_actor(int slot, AiRole role, bool active = true);
    void finish_vanquish_bridge_encounter();
    void load_vanquish_helicopter_route(AiCar& actor) const;
    void load_vanquish_bridge();
    bool begin_vanquish_bridge(const Vec3& previous);
    bool tick_vanquish_bridge();
    void sample_vanquish_bridge(float frame, bool rejoin = false);
    void tick_q_smoke();
    void vanquish_smoke_hit(AiCar& actor);
    void tick_weapons(float now);
    void update_vanquish_lock();
    void guide_vanquish_missile(Projectile& projectile) const;
    void tick_pickups_zones(float dt);
    void tick_objectives(float now);
    void damage_player(float amount, int zone, const std::string& what);
    void message(const std::string& text, float seconds = 3.0f);
    int car_model(const std::string& car);
    // Route lookahead: nearest walk node to p, then `ahead` further along the walk. Returns
    // -1 when the walk is empty; callers must guard the target distance (walk teleports at
    // section boundaries must not steer cars across the map).
    int route_ahead(const Vec3& p, int ahead, float speed) const;

    DrivingLevel& level_;
    MissionData data_;
    RoadNetwork road_;
    DriveSession session_;
    WeaponSet player_weapons_;
    bool paris_chase_ = false;
    int paris_chase_start_ = 0;
    int paris_bridge_ticks_ = -1;
    bool paris_bridge_crossed_ = false;
    Vec3 paris_bridge_start_{};
    int paris_finale_start_ = -1;
    bool paris_emp_available_ = false;
    int paris_van_disabled_at_ = -1;
    std::size_t paris_van_route_ = 0;
    float paris_van_distance_ = 0.0f;
    std::vector<Trigger> paris_chase_triggers_;
    ScenePath paris_finale_camera_path_;
    ScenePath paris_finale_van_path_;
    std::optional<CameraPose> paris_chase_camera_;
    Vec3 paris_supported_position_{};
    float paris_supported_yaw_ = 0.0f;
    int vanquish_lock_ = -1;
    bool machine_gun_selected_ = false;
    WeaponSpec player_spec_;
    int max_traffic_ = 0;
    std::vector<std::string> traffic_cars_;
    struct TrafficRoadNode { Vec3 pos; float distance; };
    std::vector<TrafficRoadNode> vanquish_traffic_road_;
    float vanquish_traffic_initial_distance_ = 0.0f;
    TrafficTarget sample_vanquish_lane(float distance, int direction) const;
    struct ParisLane {
        Vec3 start, end, heading;
        float length;
        std::vector<int> next, previous;
    };
    std::vector<ParisLane> paris_lanes_;
    std::vector<float> paris_pursuit_distance_;

    std::vector<AiCar> ai_;
    std::vector<CarModel> models_;
    std::map<std::string, int> model_of_;
    std::vector<Projectile> projectiles_;
    std::vector<HazardZone> zones_;
    std::vector<Pickup> pickups_;
    std::vector<SoundEvent> sfx_;
    DrivingHud hud_;
    std::unique_ptr<AlpineEscape> alpine_;
    std::unique_ptr<ParisIntro> paris_intro_;
    std::vector<Trigger> vanquish_triggers_;
    ScenePath vanquish_bridge_camera_, vanquish_bridge_car_;
    std::optional<Trigger> vanquish_bridge_trigger_;
    std::optional<CameraPose> vanquish_scene_camera_;
    Vec3 vanquish_bridge_entry_offset_{};
    int vanquish_bridge_ticks_ = -1;
    bool vanquish_bridge_armed_ = false;
    std::vector<std::string_view> played_vanquish_radio_;
    float smoke_emit_at_ = 0;
    enum class VanquishStage { Chase, Approach, Airstrip, Extraction };
    VanquishStage vanquish_stage_ = VanquishStage::Chase;
    int vanquish_stage_tick_ = 0;
    int vanquish_shots_ = 0, vanquish_hits_ = 0;
    ScenePath vanquish_plane_, vanquish_plane_camera_;
    std::optional<CameraPose> vanquish_airstrip_camera_;

    // Checkpoint race state.
    struct Gate { Vec3 pos{}; float radius = 0; int walk = -1; };  // mission trigger in route order
    std::vector<Gate> gates_;  // all must be entered in order (last = finish)
    std::vector<int> spine_;        // full road chain from the start node (race order)
    int spine_index(int node) const;
    int player_node_ = -1, player_lap_ = 0;
    float player_progress_ = 0;
    bool raced_ = false;  // race mission laps instead of point-to-point
    int laps_ = 1;

    MissionState state_ = MissionState::Running;
    std::string banner_;
    std::string objective_;
    PadHistory fire_pad_;
    bool autodrive_ = false;
    float clock_ = 0;
    int ticks_ = 0;
    float ram_cooldown_ = 0;  // shared ram-damage cooldown (seconds)
    float recover_cool_ = 0;  // out-of-world reset throttle
    Vec3 vanquish_last_ground_{};
    float vanquish_last_yaw_ = 0;
    float vanquish_fall_time_ = 0;
    float vanquish_scrape_cool_ = 0;
    float lost_clock_ = 0;    // autopilot wrong-way timer (resets onto the walk)
    float gun_clock_ = 0;     // demo-gunner cycle timer
    int prog_walk_ = -1;          // walk index at the last progress (backstop tripwire)
    float prog_clock_ = 0;
    float yaw_rate_ = 0;          // smoothed player yaw rate (spin detection)
    float last_yaw_ = 0;
    bool yaw_init_ = false;
    bool rolling_ = false;        // launch/rolling hysteresis (kills 3 m/s boundary chatter)
    bool braking_ = false;        // latched slow-down (starves turn/gas limit cycles)
    bool kturning_ = false;       // latched K-turn (reverse with lock until nose comes around)
    std::uint8_t kturn_lock_ = 0;  // latched K-turn lock side
    Vec3 last_target_{};           // autopilot steering target (telemetry)
    float kturn_clock_ = 0;        // sustained-reversal timer (yaw-snap tripwire)
    float gate_cool_ = 0;          // missed-gate respawn throttle (independent of recover)
    float d0pers_clock_ = 0;       // slow large-error persistence (angle-snap tripwire)
    float beach_clock_ = 0;        // wheels-dangling timer (fast beached recovery)
    bool nudge_side_ = false;     // alternating lateral nudge side on recovery teleports
    PadState auto_gun();      // synthetic fire inputs for the demo driver (R1 gunner + L1 gadgets)
    int player_walk_ = -1;    // player position inside spine_ (monotonic progress)
};

}  // namespace nf::driving

#pragma once

#include <array>
#include <memory>
#include <string>
#include <vector>

#include "driving/camera_ini.hpp"
#include "driving/chase_camera.hpp"
#include "driving/driving_level.hpp"
#include "driving/special_vehicles.hpp"
#include "driving/track_collision.hpp"
#include "driving/track_model.hpp"
#include "driving/vehicle.hpp"
#include "game/input.hpp"

namespace nf::driving {

// One running driving mission: track collision, the player's car and its chase camera, advanced at the
// simulation rate (kTickHz = 60, sub_1FEDA0). Rendering data (car meshes) is exposed for the app.
// Player kinds (PBondCar physics paths): Car covers wheeled vehicles (cars, trucks, tanks,
// boats: all run the shared Vehicle model from their .atr), Sub the IS_SUB/SUB_PHYSICS
// submarines (ProcessSubmarinePhysics/RollSub), Fly the IS_FLYING ultralights
// (NO_WORLD_COLLISIONS flight) and Sled the IS_SNOWMOBILE snowmobiles
// (ProcessSnowmobilePhysics/AddSnowmobileForces).
enum class PlayerKind { Car, Sub, Fly, Sled };

struct SubmarineWakeSocket {
    Vec3 position{}, direction{};  // world-space position and aft direction
    float deflection = 0.0f;
};

class DriveSession {
public:
    DriveSession(DrivingLevel& level, const std::string& car);
    ~DriveSession();

    PlayerKind kind() const { return kind_; }
    const std::string& car() const { return car_; }

    // Puts the vehicle at `position` (x, z used; height from the track/depth datum) facing `yaw`.
    void place_at_start(const Vec3& position, float yaw);
    // Recovery drop (cars only): places 2 m above the walk node WITHOUT grounding, so the
    // car falls in and settles on its wheels. A grounded placement can balance on marginal
    // support and hover; falling in punches through. Starts use place_at_start instead.
    void place_dropped(const Vec3& position, float yaw);
    // CARP cutscenes use +X as forward; the live car uses +Z.
    void set_scene_car_pose(const Mat4& pose, const Vec3& velocity, bool rejoin = false);

    // One simulation tick with this controller sample.
    void tick(const PadState& pad, bool trim_sub_pitch = false);

    // Player dynamics (kind-dispatched; Mission uses these for weapons/HUD/audio).
    Vec3 player_position() const;
    Vec3 player_forward() const;
    float player_speed() const;
    float player_rpm() const;
    CameraTarget player_camera_target() const;
    Mat4 player_body_matrix() const;
    bool has_wheels() const;
    const VehicleParams& player_params() const { return params_; }
    Submarine& sub();
    Ultralight& fly();
    Snowmobile& sled();
    // Battle damage (car only) + rocket boost (all kinds).
    void set_player_damage(float grip_front, float grip_rear, float drag);
    void trigger_player_boost();

    const Vehicle& vehicle() const { return *vehicle_; }  // valid for Car kind
    Vehicle& vehicle() { return *vehicle_; }
    const CameraPose& camera_pose() const { return camera_pose_; }
    const TrackCollision& collision() const { return collision_; }
    void set_track_instance_enabled(std::size_t instance, bool enabled) {
        collision_.set_instance_enabled(instance, enabled);
    }
    void translate_track_instance(std::size_t instance, const Vec3& displacement) {
        collision_.translate_instance(instance, displacement);
    }
    std::span<const TrackSmackable> track_props() const { return track_props_; }
    std::span<const TrackPropImpact> track_impacts() const { return track_impacts_; }
    std::size_t tick_count() const { return ticks_; }

    // Car meshes in car space (origin at the body box centre) and the shape library of the car.
    const SceneMesh& body_mesh() const { return body_; }
    const SceneMesh& gunner_body_mesh() const { return gunner_body_; }
    const SceneMesh& gun_mount_mesh() const { return gun_mount_; }
    const SceneMesh& mounted_gun_mesh() const { return mounted_gun_; }
    const std::array<SceneMesh, 4>& wheel_meshes() const { return wheels_; }
    const SshFile& car_shapes() const { return car_shapes_; }

    // Model matrices (column-major, model -> world) for the body and each wheel (front left/right, rear
    // left/right), including suspension travel, steering and spin.
    Mat4 body_matrix() const;
    Mat4 wheel_matrix(int wheel) const;
    static constexpr std::size_t kIslandLauncherParts = 5;
    static constexpr int kIslandDeployTicks = 32;
    static constexpr int kIslandReloadTicks = 90;
    static constexpr int kIslandReloadSoundTick = 26;
    bool has_island_launchers() const { return !island_launchers_[0].mesh.batches.empty(); }
    const SceneMesh& island_launcher_mesh(std::size_t part) const { return island_launchers_[part].mesh; }
    Mat4 island_launcher_matrix(std::size_t part, int deploy_ticks, int reload_ticks) const;
    Vec3 island_launcher_muzzle(std::size_t side) const;
    std::size_t sub_part_count() const { return sub_parts_.size(); }
    const SceneMesh& sub_part_mesh(std::size_t part) const { return sub_parts_[part].mesh; }
    Mat4 sub_part_matrix(std::size_t part) const;
    std::array<SubmarineWakeSocket, 4> sub_propeller_wakes() const;
    std::array<SubmarineWakeSocket, 4> sub_fin_wakes() const;

private:
    class Rays;
    void floor_start(Vec3& pos) const;
    void hit_track_props(const Vec3& from, const Vec3& to);
    void build_vanquish_sub(const CarpFile& carp, std::span<const VehiclePart> parts);
    enum class SubPartMotion { DivePlane, Rudder, Propeller };
    struct SubPart {
        SceneMesh mesh;
        Vec3 pivot;
        SubPartMotion motion;
        float spin_direction = 1.0f;
    };
    struct SubWakeBinding {
        Mat4 pose{};
        std::size_t part = SIZE_MAX;   // model-space socket unless attached to a moving surface
        bool present = false;
    };
    std::array<SubmarineWakeSocket, 4> sub_wakes(const std::array<SubWakeBinding, 4>& bindings) const;

    PlayerKind kind_ = PlayerKind::Car;
    std::string car_;
    TrackCollision collision_;
    std::span<const TrackSmackable> track_props_;
    std::vector<TrackPropImpact> track_impacts_;
    std::unique_ptr<Rays> rays_;
    CameraIni camera_ini_;
    std::unique_ptr<ChaseCamera> camera_;
    std::unique_ptr<Vehicle> vehicle_;  // Car kind only
    std::unique_ptr<Submarine> sub_;
    std::unique_ptr<Ultralight> fly_;
    std::unique_ptr<Snowmobile> sled_;
    VehicleParams params_;
    CameraPose camera_pose_;
    PadHistory pad_;
    SceneMesh body_;
    std::array<SceneMesh, 4> wheels_;
    SshFile car_shapes_;
    Vec3 half_{};                    // half extents of the body box
    Vec3 body_center_{};             // model-space centre of the body box
    SceneMesh mounted_gun_, gun_mount_, gunner_body_;
    struct IslandLauncherPart {
        SceneMesh mesh;
        std::vector<TrackAnimatedPiece::Frame> deploy, reload;
        Mat4 bind = identity();
    };
    std::array<IslandLauncherPart, 2 * kIslandLauncherParts> island_launchers_;
    std::vector<SubPart> sub_parts_;
    std::array<SubWakeBinding, 4> sub_propeller_bindings_{}, sub_fin_bindings_{};
    float sub_pitch_input_ = 0.0f, sub_yaw_input_ = 0.0f, sub_propeller_phase_ = 0.0f;
    std::size_t ticks_ = 0;
};

}  // namespace nf::driving

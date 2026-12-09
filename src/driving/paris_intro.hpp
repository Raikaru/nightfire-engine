#pragma once

#include <optional>
#include <vector>

#include "driving/camera_target.hpp"
#include "driving/car_weapons.hpp"
#include "driving/mission_data.hpp"
#include "driving/scene_path.hpp"
#include "game/input.hpp"

namespace nf::driving {

class TrackCollision;

class ParisIntro {
public:
    enum class Result { Running, Complete };
    static constexpr int kFleeingCarSlot = 11;
    struct Actor {
        int roster_slot = -1;
        Mat4 pose{};
        bool visible = false;
        float distance_travelled = 0;
    };
    struct PursuitTracer { Vec3 from; Vec3 to; };

    ParisIntro(const CarpFile& carp, const MissionData& data, const TrackCollision& collision, Vec3 front_wheel);
    Result tick(const PadState& pad, std::vector<SoundEvent>& sfx);

    bool active() const { return result_ == Result::Running; }
    const CameraPose& camera() const { return camera_; }
    const Mat4& helicopter() const { return helicopter_; }
    const std::vector<Actor>& actors() const { return actors_; }
    bool aiming() const;
    bool zooming() const;
    bool auto_aim() const;
    bool fire_prompt() const;
    bool show_rifle() const;
    bool at_handoff() const;
    float shot_seconds() const { return shot_seconds_; }
    float seconds() const { return seconds_; }
    int ammo() const { return ammo_; }
    int shots_fired() const { return kMagazine - ammo_; }
    int targets_hit() const { return shots_fired() - int(chain_released_); }
    const char* objective() const;
    const char* instruction() const;
    std::optional<Vec3> chain_target() const;
    bool chain_released() const { return chain_released_; }
    const std::optional<Mat4>& player_pose() const { return player_pose_; }
    const std::optional<Mat4>& gunman_pose() const { return gunman_pose_; }
    const std::optional<PursuitTracer>& pursuit_tracer() const { return pursuit_tracer_; }
    float crane_ramp_frame() const { return crane_ramp_frame_; }

private:
    static constexpr int kMagazine = 6;
    enum class Phase {
        Wheel, WheelCut, Pursuer, Flyover, StreetCut, OpeningCrash, CanalFlight, TurnCut, Gunman, GunmanFlyover, Construction,
        Chain, ChainRelease, ChainPass, ChainFail, Handoff
    };
    void sample();
    void set_phase(Phase phase);
    void show_actor(int slot, const Mat4& pose);

    struct PursuitRoad {
        struct Key { Vec3 position; float distance; };
        std::vector<Key> keys;
        void add(const Vec3& p);
        Vec3 point(float along) const;
        Mat4 car(float along, float lane, const TrackCollision* collision = nullptr) const;
        float distance_at_x(float x) const;
    };
    void sample_opening_street();

    struct OpeningCar {
        Vec3 start{};
        float speed = 0;
    };

    ScenePath flight_, flight_out_;
    const TrackCollision& collision_;
    ScenePath camera1_, camera2_, camera3_, camera3_seen_from_street_, camera3_seen_from_crane_, camera4_;
    ScenePath hench1_, hench1_second_, hench2_, hench3_, hench3_second_, hench4_, cobra2_, cobra3_;
    PursuitRoad canal_road_, turn_exit_road_;
    CameraPose camera_{};
    CameraPose chain_fail_camera_{};
    CameraPose opening_crash_camera_{};
    CameraPose street_rejoin_camera_{};
    Mat4 helicopter_{};
    std::optional<Mat4> player_pose_;
    std::optional<Mat4> gunman_pose_;
    std::optional<PursuitTracer> pursuit_tracer_;
    Vec3 chain_position_{};
    OpeningCar fleeing_, pursuer_, dominique_, bombvan_;
    Vec3 fleeing_front_wheel_{};
    Vec3 handoff_position_{};
    Vec3 courier_start_{};
    Vec3 opening_crash_position_{};
    std::vector<Actor> actors_;
    float seconds_ = 0;
    float phase_seconds_ = 0;
    float shot_seconds_ = 0;
    float chain_approach_seconds_ = 0;
    float street_seconds_ = 0;
    float gunman_exit_frame_ = 0;
    float gunman_exit_distance_ = 0;
    float next_pursuit_burst_ = 0.55f;
    float pursuit_tracer_time_ = 0.0f;
    float canal_start_frame_ = 0.0f;
    float canal_road_distance_ = 0.0f;
    float crane_ramp_frame_ = 0.0f;
    float wheel_hit_at_ = -1;
    float pursuer_hit_at_ = -1;
    int ammo_ = kMagazine;
    bool chain_released_ = false;
    Phase phase_ = Phase::Wheel;
    Result result_ = Result::Running;
    PadHistory input_{};
};

}  // namespace nf::driving

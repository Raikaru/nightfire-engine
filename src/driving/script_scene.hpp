#pragma once

#include <functional>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "driving/ai_records.hpp"
#include "driving/car_weapons.hpp"
#include "driving/scene_path.hpp"
#include "driving/script_runtime.hpp"

namespace nf::driving {

// The part of a driving mission's script that is the same in every mission: vehicles the script moves along
// authored splines (AI navigate mode 5), the player's own vehicle on a spline (EControlToSpline), the queue
// of camera splines, helicopter rocket orders and the script's audio streams. A mission host hands it every
// script event and one tick a frame, and reads back what to draw and where the player should be. What an
// explosion does, and how the player rejoins free driving, stay with the mission.
//
// Paths are stepped the way RPathHandle::Update (0x1b14b8) steps them: a throttle eases towards the wanted
// one, path time advances by 30 units a second times the throttle, a path that runs out hands over to the
// next one or holds its last pose. Pose = the path's own keys; nothing is snapped to the ground.
class ScriptScene {
public:
    static constexpr float kPathUnitsPerSecond = 30.0f;

    // Time along a spline, as the path events change it.
    struct Path {
        int spline = -1, next = -1;
        float time = 0, throttle = 1, desired = 1, accel = 1;
        int delay = 0;
    };

    struct Actor {
        int element = -1;
        std::string model;
        bool helicopter = false, sleeps = false;   // `sleeps`: put to sleep 220 units from the player (no flag 0x04)
        bool active = false, wrecked = false;
        Path path;
        int command = -1;              // the command in force; a repeat of it is ignored
        Mat4 pose = identity();        // first column = the way it faces
        std::optional<Vec3> goal;      // a point to fly to once ordered off its spline
        int rockets = 0;               // rockets still to fire at `aim` (below zero: no limit)
        float rate = 0.5f, cooldown = 0, ordered_at = -1;
        Vec3 aim{};
    };

    // An EAICommand addressed to the player's own vehicle that sets it down somewhere (teleport byte).
    struct PlayerOrder {
        Vec3 position{}, forward{0, 0, 1};
        float speed = 0;
    };

    // `is_actor` picks the vehicle elements this scene moves; elements the mission models itself (enemy
    // sleds in Alpine Escape) are left out. Only elements whose default command follows a spline qualify.
    ScriptScene(const CarpFile& track, const std::function<bool(const AiElement&)>& is_actor);

    const AiRecords& ai() const { return ai_; }
    int spline_index(std::string_view name) const { return ai_.spline_index(name); }
    const ScenePath* spline(int index) const;

    // A command the mission stages itself; the scene ignores it.
    void skip_command(int command) { skipped_.insert(command); }

    // Returns true when the event was wholly the scene's. Camera and player-spline events are recorded and
    // still returned as not consumed, so the mission can react to them too.
    bool event(const ScriptEvent& event, float clock, std::vector<SoundEvent>* sounds);

    // One tick. Actors cross the script's triggers as AI vehicles; rockets that land are appended to `impacts`.
    void tick(float dt, float clock, const Vec3& player, ScriptRuntime* script, ScriptRuntime::Host& host,
              std::vector<SoundEvent>& sounds, std::vector<Vec3>& impacts);

    const std::vector<Actor>& actors() const { return actors_; }
    std::optional<Vec3> rocket_in_flight(float clock) const;

    // The player's vehicle while the script has it on a spline: the path's key pose.
    std::optional<Mat4> player_pose() const;
    int player_spline() const { return player_ ? player_->spline : -1; }
    bool take_player_release() { return std::exchange(player_released_, false); }
    std::optional<PlayerOrder> take_player_order() { return std::exchange(player_order_, std::nullopt); }

    // The camera spline in force (EPlayCameraSpline; a later one with a latency cuts in after it), or none.
    std::optional<Mat4> camera(float clock) const;

private:
    struct Shot {
        int spline;
        float starts_at;
    };
    struct Rocket {
        Vec3 from, to;
        float fired_at, lands_at;
    };

    Actor* actor(int element);
    void step(Path& path, float dt) const;

    AiRecords ai_;
    std::vector<std::optional<ScenePath>> splines_;   // by AISp index
    std::vector<Actor> actors_;
    std::vector<Rocket> rockets_;
    std::vector<Shot> shots_;
    std::set<int> skipped_;
    std::optional<Path> player_;
    bool player_released_ = false;
    std::optional<PlayerOrder> player_order_;
    std::optional<SoundEvent> held_stream_;   // a prebuffered stream waiting for EReleaseStream
};

}  // namespace nf::driving

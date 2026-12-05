#include "driving/script_scene.hpp"

#include <algorithm>
#include <cmath>

#include "driving/event_names.hpp"

namespace nf::driving {
namespace {

constexpr Vec3 kUp{0, 1, 0};

Vec3 unit_or(const Vec3& v, const Vec3& fallback) {
    const float l = length(v);
    return l > 1e-5f ? v * (1.0f / l) : fallback;
}

}  // namespace

ScriptScene::ScriptScene(const CarpFile& track, const std::function<bool(const AiElement&)>& is_actor)
    : ai_(AiRecords::load(track)) {
    for (const std::string& name : ai_.splines) {
        try {
            splines_.emplace_back(ScenePath::load(track, name));
            if (splines_.back()->positions.empty() || splines_.back()->rotations.empty()) splines_.back().reset();
        } catch (const std::exception&) {
            splines_.emplace_back();
        }
    }
    for (std::size_t i = 0; i < ai_.elements.size(); ++i) {
        const AiElement& e = ai_.elements[i];
        const AiCommand* order = ai_.command(e.default_command);
        if (e.kind != 1 || !order || order->navigate != 5 || !spline(order->spline) || !is_actor(e)) continue;
        Actor a;
        a.element = int(i);
        a.model = e.model;
        a.helicopter = e.helicopter;
        a.sleeps = !(e.flags & 0x04);
        a.path.spline = order->spline;
        a.command = e.default_command;
        actors_.push_back(std::move(a));
    }
}

const ScenePath* ScriptScene::spline(int index) const {
    return index >= 0 && std::size_t(index) < splines_.size() && splines_[std::size_t(index)]
               ? &*splines_[std::size_t(index)] : nullptr;
}

ScriptScene::Actor* ScriptScene::actor(int element) {
    const auto it = std::ranges::find(actors_, element, &Actor::element);
    return it == actors_.end() ? nullptr : &*it;
}

void ScriptScene::step(Path& path, float dt) const {
    const ScenePath* current = spline(path.spline);
    if (!current) return;
    if (path.delay > 0) --path.delay;
    else path.throttle += std::clamp(path.desired - path.throttle, -path.accel, path.accel);
    path.time += dt * kPathUnitsPerSecond * path.throttle;
    float duration = current->end_frame();
    if (path.time > duration) {
        if (path.next != path.spline && spline(path.next)) {
            path.time -= duration;
            path.spline = path.next;
            duration = spline(path.spline)->end_frame();
        }
        path.time = std::min(path.time, duration);
    }
}

bool ScriptScene::event(const ScriptEvent& event, float clock, std::vector<SoundEvent>* sounds) {
    using Kind = ScriptArg::Kind;
    const std::string_view name = event_name(event.id);
    const auto arg = [&](std::size_t i, Kind kind) -> const ScriptArg* {
        return i < event.args.size() && event.args[i].kind == kind ? &event.args[i] : nullptr;
    };
    // The path a path event names: an actor's when its second word is an element, else the player's.
    const auto path_of = [&](std::size_t element_arg) -> Path* {
        if (const ScriptArg* who = arg(element_arg, Kind::AiElement)) {
            Actor* a = actor(who->index);
            return a ? &a->path : nullptr;
        }
        const bool player = element_arg < event.args.size() && event.args[element_arg].word == 0;
        return player && player_ ? &*player_ : nullptr;
    };

    if (name == "EActivateAIElement" || name == "EDeactivateAIElement" || name == "EKillAIElement") {
        const ScriptArg* target = arg(0, Kind::AiElement);
        Actor* a = target ? actor(target->index) : nullptr;
        if (!a) return false;
        if (name == "EActivateAIElement" && !a->active) {
            // Waking queues the default command: the spline from its start, at full throttle.
            a->active = true;
            a->path.time = 0;
            a->path.throttle = a->path.desired = 1;
            if (const ScenePath* p = spline(a->path.spline)) a->pose = p->pose(0);
        } else if (name == "EDeactivateAIElement") {
            a->active = false;   // ForceVehicleToSleep: gone at once
        } else if (name == "EKillAIElement") {
            a->wrecked = true;
        }
        return true;
    }
    if (name == "EStreamEvent") {
        // Speech, cutscene tracks ("NIS") and music. The fourth word is the loop flag; a non-zero last word
        // only prebuffers the stream, and a later EReleaseStream starts it.
        const ScriptArg* kind = arg(0, Kind::Text);
        const ScriptArg* stream = arg(1, Kind::Text);
        if (!kind || !stream) return true;
        // The kind is written "NIS" in one mission and "nis" in another.
        std::string type = kind->text;
        std::ranges::transform(type, type.begin(), [](unsigned char c) { return char(std::tolower(c)); });
        const bool music = type == "music";
        if (!music && type != "speech" && type != "nis") return true;
        std::string file = stream->text + ".asf";
        std::ranges::transform(file, file.begin(), [](unsigned char c) { return char(std::tolower(c)); });
        const bool loop = event.args.size() > 3 && event.args[3].as_int() != 0;
        SoundEvent sound{file, {}, 1.0f, true, music ? (loop ? "music-loop" : "music") : ""};
        if (event.args.size() > 5 && event.args[5].as_int() != 0) held_stream_ = std::move(sound);
        else if (sounds) sounds->push_back(std::move(sound));
        return true;
    }
    if (name == "EReleaseStream") {
        if (held_stream_ && sounds) sounds->push_back(std::move(*held_stream_));
        held_stream_.reset();
        return true;
    }
    if (name == "EAICommand") {
        const ScriptArg* command = arg(0, Kind::AiController);
        if (!command) return false;
        const AiCommand* order = ai_.command(command->index);
        if (!order) return false;
        const ScriptArg* who = arg(2, Kind::AiElement);
        if (!who) {
            // Addressed to the player's own vehicle (words 0, 0): a teleport sets it down for the auto-drive.
            const bool player = event.args.size() > 2 && event.args[1].word == 0 && event.args[2].word == 0;
            if (player && order->teleport) player_order_ = PlayerOrder{order->target, order->forward, order->start_speed};
            return false;
        }
        Actor* a = actor(who->index);
        if (!a || !a->helicopter) return false;
        if (a->command == command->index || skipped_.contains(command->index)) return true;
        a->command = command->index;
        // AIHelicopter::NewState 0x138fa8. Attack mode 10 fires rockets at the command's fixed point (count
        // from +0x68, truncated: none means no limit); navigate 5 moves it to another spline; navigate 1 or
        // 2 flies it to the command's point.
        const int kind = order->attack == 10 ? 0 : order->navigate == 5 && spline(order->spline) ? 1
                       : order->navigate == 1 || order->navigate == 2 ? 2 : -1;
        if (kind < 0) return true;
        // In the original any later command stops the firing. Here a counted rocket still owed is kept when
        // the helicopter is merely sent to a point, because this helicopter reaches its triggers at slightly
        // different times and a scene can depend on that one rocket.
        if (kind != 2 || a->rockets < 0) a->rockets = 0;
        if (kind == 0) {
            a->rockets = int(order->count) > 0 ? int(order->count) : -1;
            a->rate = order->rate_of_fire;
            a->aim = order->target;
            a->ordered_at = clock;
        } else if (kind == 1) {
            a->path.spline = order->spline;
            a->path.next = -1;
            a->path.time = 0;
            a->goal.reset();
            if (a->path.throttle <= 0) a->path.throttle = a->path.desired = 1;
        } else {
            a->goal = order->target;
        }
        return true;
    }
    if (name == "ESetNextAISpline") {
        const ScriptArg* next = arg(1, Kind::AiSpline);
        if (Path* path = next ? path_of(0) : nullptr) {
            path->next = next->index;
            return true;
        }
        return false;
    }
    if (name == "EPathSetDesiredThrottleStatic" || name == "EPathSetTimeStatic") {
        Path* path = event.args.size() >= 3 ? path_of(1) : nullptr;
        if (!path) return false;
        if (name == "EPathSetDesiredThrottleStatic") {
            // Taken to apply at once; the rate the original eases at without EPathChangeThrottle was not read.
            path->throttle = path->desired = event.args[2].as_float();
        } else if (const ScenePath* p = spline(path->spline)) {
            path->time = event.args[2].as_float() * p->end_frame();
        }
        return true;
    }
    if (name == "EPathChangeThrottleStatic") {
        // Wait `delay` updates, then move the throttle by `accel` an update. An instance in the first word
        // means a prop's path (a gate leaf), which is the mission's.
        if (arg(0, Kind::Instance) || event.args.size() < 5) return false;
        Path* path = path_of(1);
        if (!path) return false;
        path->delay = event.args[2].as_int();
        path->accel = event.args[3].as_float();
        path->desired = event.args[4].as_float();
        return true;
    }
    if (name == "EControlToSpline") {
        const ScriptArg* which = arg(1, Kind::AiSpline);
        if (which && event.args[0].word == 0 && spline(which->index)) {
            player_ = Path{.spline = which->index};
            player_released_ = false;
        }
        return false;
    }
    if (name == "EControlToPlayer" && player_) {
        // Hands the car back to the player outright (the car missions' end of a scripted ride).
        player_.reset();
        player_released_ = true;
        return false;
    }
    if (name == "EEndControlToSpline") {
        if (!event.args.empty() && event.args[0].word == 0 && player_) {
            player_.reset();
            player_released_ = true;
        }
        return false;
    }
    if (name == "EPlayCameraSpline") {
        // (spline, smooth transition, latency, fov); latency in 60 Hz ticks. Without a latency the new
        // camera replaces whatever was playing.
        const ScriptArg* which = arg(0, Kind::AiSpline);
        if (which && spline(which->index)) {
            const float latency = event.args.size() > 2 ? float(event.args[2].as_int()) / 60.0f : 0.0f;
            if (latency <= 0) shots_.clear();
            shots_.push_back({which->index, clock + latency});
        }
        return false;
    }
    if (name == "EEndCameraAnim") {
        shots_.clear();
        return false;
    }
    return false;
}

void ScriptScene::tick(float dt, float clock, const Vec3& player, ScriptRuntime* script, ScriptRuntime::Host& host,
                       std::vector<SoundEvent>& sounds, std::vector<Vec3>& impacts) {
    if (player_) step(*player_, dt);
    for (Actor& a : actors_) {
        if (!a.active) continue;
        const Vec3 before{a.pose[12], a.pose[13], a.pose[14]};
        if (a.goal) {
            // Free flight to a point (navigate 2). The original flies a physical helicopter there; here it
            // glides at a speed that is the port's and keeps the attitude it had.
            const Vec3 gap = *a.goal - before;
            const float reach = std::min(length(gap), 20.0f * dt);
            const Vec3 at = reach > 1e-4f ? before + unit_or(gap, kUp) * reach : before;
            a.pose[12] = at[0], a.pose[13] = at[1], a.pose[14] = at[2];
        } else if (const ScenePath* p = spline(a.path.spline)) {
            step(a.path, dt);
            p = spline(a.path.spline);
            a.pose = p->pose(a.path.time);
        }
        const Vec3 at{a.pose[12], a.pose[13], a.pose[14]};
        const Vec3 nose = unit_or(Vec3{a.pose[0], 0, a.pose[2]}, {0, 0, 1});
        if (script && !a.wrecked) {
            // Several of a script's triggers are there for these vehicles to cross. Sizes are the port's: a
            // helicopter is offered as little more than its centre, so it reaches its triggers about when
            // the original's does.
            ScriptToucher body;
            body.pos = at;
            body.velocity = (at - before) * (1.0f / dt);
            body.forward = nose;
            body.right = unit_or(cross(kUp, nose), {1, 0, 0});
            body.up = kUp;
            body.radius = a.helicopter ? 1.0f : 3.0f;
            body.half = a.helicopter ? Vec3{1.0f, 1.0f, 1.0f} : Vec3{1.4f, 1.2f, 3.2f};
            script->touch(body, ScriptRuntime::kToucherAi, host);
        }
        // An element without the "never sleeps" flag is put to sleep 220 units from the player.
        if (a.sleeps && a.helicopter && length(at - player) > 220.0f) a.active = false;
        a.cooldown = std::max(0.0f, a.cooldown - dt);
        if (!a.helicopter || a.rockets == 0 || a.cooldown > 0) continue;
        // AIHelicopter's rocket test 0x138b88: the aim point within about 32.5 degrees of the nose, both
        // flattened, and at least half a second between rockets. The port lets one go regardless once the
        // order is 4 seconds old, so a scene never hangs on the helicopter's heading.
        const Vec3 to_aim = a.aim - at;
        const Vec3 flat = unit_or(Vec3{to_aim[0], 0, to_aim[2]}, nose);
        if (dot(flat, nose) <= 0.8434f && clock - a.ordered_at < 4.0f) continue;
        const Vec3 muzzle = at - kUp * 0.55f;
        // The rocket's speed is taken as 55 a second, a value seen in the weapon code but not tied to it.
        rockets_.push_back({muzzle, a.aim, clock, clock + length(a.aim - muzzle) / 55.0f});
        sounds.push_back({"SFX_RocketFire", muzzle, 1.0f});
        a.cooldown = std::max(0.5f, a.rate);
        if (a.rockets > 0) --a.rockets;
    }
    for (std::size_t i = 0; i < rockets_.size();) {
        if (clock < rockets_[i].lands_at) {
            ++i;
            continue;
        }
        impacts.push_back(rockets_[i].to);
        rockets_.erase(rockets_.begin() + std::ptrdiff_t(i));
    }
}

std::optional<Vec3> ScriptScene::rocket_in_flight(float clock) const {
    if (rockets_.empty()) return std::nullopt;
    const Rocket& r = rockets_.front();
    return r.from + (r.to - r.from) * std::clamp((clock - r.fired_at) / std::max(r.lands_at - r.fired_at, 1e-3f), 0.0f, 1.0f);
}

std::optional<Mat4> ScriptScene::player_pose() const {
    const ScenePath* p = player_ ? spline(player_->spline) : nullptr;
    return p ? std::optional<Mat4>(p->pose(player_->time)) : std::nullopt;
}

std::optional<Mat4> ScriptScene::camera(float clock) const {
    const Shot* current = nullptr;
    for (const Shot& shot : shots_)
        if (shot.starts_at <= clock) current = &shot;
    const ScenePath* p = current ? spline(current->spline) : nullptr;
    return p ? std::optional<Mat4>(p->pose((clock - current->starts_at) * kPathUnitsPerSecond)) : std::nullopt;
}

}  // namespace nf::driving

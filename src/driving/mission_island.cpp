#include "driving/mission.hpp"

#include <algorithm>
#include <cmath>
#include <ranges>

namespace nf::driving {
namespace {

constexpr std::string_view kCompoundObjective = "Download defense system code from compound";
constexpr std::string_view kDefenseObjective = "Disable island defense Sentinels";
constexpr std::array<std::string_view, kIslandSentinelCount> kSentinelObjectives{
    "Disable Sentinel #1", "Disable Sentinel #2", "Disable Sentinel #3",
};
constexpr std::array<std::string_view, kIslandSentinelCount> kSentinelDisabled{
    "Sentinel #1 disabled", "Sentinel #2 disabled", "Sentinel #3 disabled",
};
constexpr float kCanyonUploadSeconds = 3.0f;
constexpr float kCanyonBridgeSeconds = 3.0f;
constexpr float kCanyonRevealSeconds = 2.8f;
constexpr Vec3 kCanyonApproach{-796.92f, 36.88f, 149.44f};
constexpr Vec3 kBridgeExit{-890.76f, 37.17f, 71.12f};
constexpr Vec3 kArenaEntrance{-1014.69f, 36.0f, -53.23f};
constexpr Vec3 kArenaTrigger{-1030.05f, 35.51f, -69.12f};
constexpr Vec3 kCompoundTransmitter{278.398f, 53.942f, 272.505f};
constexpr float kDownloadSeconds = 3.0f;
constexpr float kGateSeconds = 2.0f;
constexpr float kDt = 1.0f / 60.0f;

struct DefenseCue {
    int uplink_element;
    Vec3 gate;
    std::array<std::string_view, 2> paths;
    Vec3 emitter_fallback;
    float upload_seconds;
    float weapon_range;
    std::optional<Vec3> camera_eye;
};
constexpr std::array<DefenseCue, kIslandSentinelCount> kDefenses{{
    {32, {-210.824f, -19.553f, 546.570f}, {"path_(L_gate)", "path_(R_Gate)"},
     {-354.175f, -21.2f, 461.05f}, 2.0f, 150.0f, Vec3{-333.557f, -25.419f, 467.899f}},
    {38, {-403.190f, 9.140f, 188.987f}, {"path_(L_gate)01", "path_(R_Gate)01"},
     {-455.224f, 24.52f, 90.402f}, 3.0f, 100.0f, std::nullopt},
    {-1, {}, {}, {-1060.98f, 44.8f, -98.26f}, 0.0f, 200.0f, std::nullopt},
}};

bool near_compound_transmitter(const Vec3& player) {
    const Vec3 d = player - kCompoundTransmitter;
    return std::abs(d[0]) < 9.0f && std::abs(d[1]) < 2.8f && std::abs(d[2]) < 17.0f;
}

}  // namespace

void Mission::tick_island_recovery() {
    const Vehicle& car = session_.vehicle();
    const Vec3 position = car.body().position();
    const float upright = car.body().axes().up[1];
    const int contact = std::ranges::count_if(car.wheels(), &WheelPose::in_contact);
    if (upright > 0.72f && contact >= 3 && std::abs(car.body().velocity()[1]) < 2.5f) {
        GroundHit support;
        if (session_.collision().ground_below(position, support) && support.normal[1] > 0.72f) {
            island_safe_position_ = position;
            const Vec3 forward = session_.player_forward();
            island_safe_yaw_ = std::atan2(forward[0], forward[2]);
        }
    }
    const bool overturned = upright < 0.22f && car.speed() < 5.5f;
    island_rollover_time_ = overturned ? island_rollover_time_ + kDt : 0.0f;
    const bool falling = position[1] < island_safe_position_[1] - 13.0f && contact == 0 &&
                         car.body().velocity()[1] < -5.0f;
    if (recover_cool_ > 0.0f || (!falling && island_rollover_time_ < 1.1f)) return;
    const Vec3 last_good = island_safe_position_;
    session_.place_at_start(last_good, island_safe_yaw_);
    island_rollover_time_ = 0.0f;
    recover_cool_ = 1.8f;
    message("Vehicle recovered", 2.0f);
}

void Mission::load_island_objectives() {
    objective_ = kCompoundObjective;
    hud_.objective_timer = 5.0f;
    if (session_.car() != level_.desc().player_car) return;

    for (std::size_t i = 0; i < island_defenses_.size(); ++i) {
        IslandDefense& defense = island_defenses_[i];
        const auto& cue = kDefenses[i];
        for (std::size_t leaf = 0; leaf < defense.paths.size(); ++leaf) {
            if (cue.paths[leaf].empty()) continue;
            try {
                defense.paths[leaf] = ScenePath::load(level_.carp(), cue.paths[leaf]);
            } catch (const FormatError&) {
                // The gate drops below the road if the swing animation is unavailable.
            }
        }
        defense.pivot = cue.emitter_fallback;
        const auto& pieces = level_.render_extras().island_sentinels[i];
        const auto emitter = std::ranges::find(pieces, 5, &TrackAnimatedPiece::model_part);
        if (emitter != pieces.end()) {
            const Vec3 muzzle = emitter->frames.back().position + Vec3{0, 0.75f, 0};
            defense.pivot = transform_point(emitter->placement, muzzle);
        }
    }
    island_defenses_.back().health = 200.0f;
    constexpr std::string_view bridge_paths[] = {"path_(JA_BridgeRoad)", "path_(JA_BridgeRoad_Underside)"};
    for (std::size_t piece = 0; piece < island_bridge_paths_.size(); ++piece) {
        try {
            island_bridge_paths_[piece] = ScenePath::load(level_.carp(), bridge_paths[piece]);
            session_.set_track_instance_enabled(kIslandCanyonMeshes[piece], false);
        } catch (const FormatError&) {
            // Leave the authored geometry in place if its path is missing.
        }
    }
    session_.set_track_instance_enabled(kIslandCanyonMeshes.back(), false);
}

std::vector<std::pair<std::string_view, bool>> Mission::island_objectives() const {
    if (island_finale_) {
        const auto& targets = island_finale_->targets;
        std::vector<std::pair<std::string_view, bool>> objectives{{kCompoundObjective, true}, {kDefenseObjective, true}};
        objectives.emplace_back("Disable primary access route", !island_flight() || targets.front().health <= 0.0f);
        if (island_flight()) objectives.emplace_back("Destroy the final Sentinel", targets[9].health <= 0.0f);
        else objectives.emplace_back("Protect Alura", targets[1].health <= 0.0f);
        return objectives;
    }
    const bool downloaded = island_stage_ == IslandStage::Defenses;
    std::vector<std::pair<std::string_view, bool>> objectives{{kCompoundObjective, downloaded}};
    if (!downloaded) return objectives;
    const bool defenses_clear = island_canyon_ == IslandCanyonStage::Clear;
    objectives.emplace_back(kDefenseObjective, defenses_clear);
    for (std::size_t i = 0; i < island_defenses_.size(); ++i)
        if (island_defenses_[i].gate >= IslandGateStage::Opening ||
            (i > 0 && island_defenses_[i - 1].health <= 0.0f))
            objectives.emplace_back(kSentinelObjectives[i], island_defenses_[i].health <= 0.0f);

    return objectives;
}

void Mission::update_island_objective() {
    for (const auto& [title, complete] : island_objectives() | std::views::drop(2)) {
        if (complete) continue;
        objective_ = title;
        hud_.objective_timer = 5.0f;
        return;
    }
}

void Mission::tick_island_objectives() {
    hud_.island_interaction = {};
    hud_.island_transfer = -1.0f;
    island_camera_.reset();
    const Vec3 player = session_.player_position();
    const float elapsed = clock_ - island_stage_since_;
    const auto start_stage = [&](IslandStage stage) {
        island_stage_ = stage;
        island_stage_since_ = clock_;
    };
    const auto activate_objective = [&](std::string_view objective) {
        objective_ = objective;
        hud_.objective_timer = 5.0f;
    };

    switch (island_stage_) {
        case IslandStage::Compound:
            if (!near_compound_transmitter(player)) break;
            hud_.island_interaction = "Gadget (Q / L1) to download access code";
            if (fire_pad_.pressed(kPadL1)) {
                start_stage(IslandStage::Download);
                sfx_.push_back({"SFX_jex1_downloadcode.ptc", kCompoundTransmitter, 1.0f});
                hud_.island_interaction = "Downloading access code";
                hud_.island_transfer = 0.0f;
            }
            break;
        case IslandStage::Download:
            hud_.island_interaction = "Downloading access code";
            hud_.island_transfer = std::clamp(elapsed / kDownloadSeconds, 0.0f, 1.0f);
            if (elapsed >= kDownloadSeconds - 1.4f && elapsed < kDownloadSeconds) {
                island_camera_ = CameraPose{{273.2f, 58.3f, 284.5f}, {278.4f, 56.8f, 274.7f}};
            } else if (elapsed >= kDownloadSeconds) {
                start_stage(IslandStage::Defenses);
                activate_objective(kDefenseObjective);
                hud_.island_interaction = {};
                hud_.island_transfer = -1.0f;
                message("Download complete", 2.2f);
                sfx_.push_back({"jex1_r_car_4.asf", player, 1.0f, true});
            }
            break;
        case IslandStage::Defenses:
            tick_island_canyon(player);
            tick_island_defenses(player);
            break;
    }
}

void Mission::tick_island_defenses(const Vec3& player) {
    for (std::size_t i = 0; i < island_defenses_.size(); ++i) {
        IslandDefense& defense = island_defenses_[i];
        const auto& cue = kDefenses[i];
        const float elapsed = clock_ - defense.changed_at;
        const auto enter = [&](IslandGateStage stage) {
            defense.gate = stage;
            defense.changed_at = clock_;
        };
        const auto raise = [&] {
            defense.raised_at = clock_;
            sfx_.push_back({"SFX_jex1_SALInit.ptc", defense.pivot, 1.0f});
        };

        switch (defense.gate) {
            case IslandGateStage::Closed: {
                if (cue.uplink_element < 0) continue;
                if (i > 0 && island_defenses_[i - 1].gate != IslandGateStage::Open) continue;
                const auto trigger = std::ranges::find(data_.triggers, cue.uplink_element, &Trigger::element);
                if (trigger == data_.triggers.end() || length(player - trigger->pos) > trigger->radius) continue;
                hud_.island_interaction = "Gadget (Q / L1) to upload access code";
                if (fire_pad_.pressed(kPadL1)) {
                    enter(IslandGateStage::Upload);
                    hud_.island_interaction = "Uploading access code";
                    hud_.island_transfer = 0.0f;
                    sfx_.push_back({"SFX_jex1_uploadcode.ptc", player, 1.0f});
                    if (i == 1) {
                        // The village script raises the gun as the upload starts.
                        raise();
                        sfx_.push_back({"jex1_r_car_5.asf", player, 1.0f, true});
                    }
                }
                continue;
            }
            case IslandGateStage::Upload:
                if (elapsed < cue.upload_seconds) {
                    hud_.island_interaction = "Uploading access code";
                    hud_.island_transfer = elapsed / cue.upload_seconds;
                    continue;
                }
                enter(IslandGateStage::Opening);
                update_island_objective();
                if (defense.raised_at < 0.0f) raise();
                sfx_.push_back({"SFX_jex1_biggate.ptc", cue.gate, 1.0f});
                if (i == 1) sfx_.push_back({"jex1_r_car_8.asf", player, 1.0f, true});
                if (cue.camera_eye) island_camera_ = CameraPose{*cue.camera_eye, defense.pivot};
                continue;
            case IslandGateStage::Opening:
                if (elapsed < kGateSeconds) {
                    if (cue.camera_eye) island_camera_ = CameraPose{*cue.camera_eye, defense.pivot};
                    continue;
                }
                enter(IslandGateStage::Open);
                for (std::size_t leaf = 0; leaf < defense.paths.size(); ++leaf)
                    session_.set_track_instance_enabled(kIslandGates[1 + 2 * i + leaf], false);
                if (i == 0) apply_actor_activations(162);
                break;
            case IslandGateStage::Open:
                break;
        }
        if (defense.health <= 0.0f || island_camera_) continue;

        const Vec3 aim = player + Vec3{0, 0.7f, 0};
        const Vec3 offset = aim - defense.pivot;
        if (length(offset) > cue.weapon_range) continue;
        const float yaw = std::atan2(offset[0], offset[2]);
        const float delta = std::remainder(yaw - defense.yaw, 6.2831853f);
        defense.yaw += std::clamp(delta, -kDt * 1.35f, kDt * 1.35f);
        SegmentHit hit;
        if (std::abs(delta) < 0.15f && clock_ - defense.last_shot > 2.5f &&
            !session_.collision().segment_hit(defense.pivot, aim, hit)) {
            defense.last_shot = clock_;
            defense.beam_end = aim;
            sfx_.push_back({"SFX_jex1_SALFire.ptc", defense.pivot, 1.0f});
            damage_player(7.0f, 0, "Sentinel laser");
        }
    }
}

void Mission::tick_island_canyon(const Vec3& player) {
    const float elapsed = clock_ - island_canyon_since_;
    const auto enter = [&](IslandCanyonStage stage) {
        island_canyon_ = stage;
        island_canyon_since_ = clock_;
    };
    const auto activate = [&](int slot) {
        const auto actor = std::ranges::find(ai_, slot, &AiCar::roster_slot);
        if (actor != ai_.end()) {
            actor->active = true;
            actor->driver->set_fire_delay(1.8f);
        }
    };

    switch (island_canyon_) {
        case IslandCanyonStage::Approach:
            if (length(player - kCanyonApproach) > 20.0f) break;
            if (island_defenses_[0].health > 0.0f || island_defenses_[1].health > 0.0f) {
                hud_.island_interaction = "Disable the first two Sentinels to extend the bridge";
                break;
            }
            hud_.island_interaction = "Gadget (Q / L1) to extend the bridge";
            if (fire_pad_.pressed(kPadL1)) {
                enter(IslandCanyonStage::Upload);
                hud_.island_interaction = "Uploading bridge access code";
                hud_.island_transfer = 0.0f;
                sfx_.push_back({"SFX_jex1_uploadcode.ptc", player, 1.0f});
                sfx_.push_back({"jex1_r_car_5.asf", player, 1.0f, true});
            }
            break;
        case IslandCanyonStage::Upload:
            if (elapsed < kCanyonUploadSeconds) {
                hud_.island_interaction = "Uploading bridge access code";
                hud_.island_transfer = elapsed / kCanyonUploadSeconds;
            } else {
                enter(IslandCanyonStage::Extending);
                sfx_.push_back({"jex1_r_car_8.asf", player, 1.0f, true});
                sfx_.push_back({"SFX_jex1_biggate.ptc", kBridgeExit, 1.0f});
            }
            break;
        case IslandCanyonStage::Extending:
            if (elapsed < kCanyonBridgeSeconds) break;
            enter(IslandCanyonStage::Bridge);
            for (std::size_t piece = 0; piece < island_bridge_paths_.size(); ++piece)
                if (const auto& path = island_bridge_paths_[piece]) {
                    const Mat4 pose = path->relative_pose(path->end_frame());
                    session_.translate_track_instance(kIslandCanyonMeshes[piece], {pose[12], pose[13], pose[14]});
                    session_.set_track_instance_enabled(kIslandCanyonMeshes[piece], true);
                }
            session_.set_track_instance_enabled(kIslandCanyonMeshes[2], false);
            activate(13);
            activate(14);
            message("Canyon bridge extended", 2.0f);
            break;
        case IslandCanyonStage::Bridge:
            if (length(player - kArenaEntrance) > 44.0f) break;
            activate(15);
            activate(16);
            enter(IslandCanyonStage::Arena);
            break;
        case IslandCanyonStage::Arena: {
            const auto chasing = [](const AiCar& actor) {
                return (actor.roster_slot == 15 || actor.roster_slot == 16) && actor.live();
            };
            constexpr Vec3 into_arena{-0.719f, 0.0f, -0.695f};
            if (std::ranges::any_of(ai_, chasing) || length(player - kArenaTrigger) > 36.0f ||
                dot(player - kArenaEntrance, into_arena) < 6.0f) break;
            enter(IslandCanyonStage::Reveal);
            island_defenses_.back().raised_at = clock_;
            sfx_.push_back({"SFX_jex1_SALInit.ptc", island_defenses_.back().pivot, 1.0f});
            sfx_.push_back({"SFX_jex1_archcollapse.ptc", kArenaEntrance, 1.0f});
            island_camera_ = CameraPose{{-1048.58f, 36.347f, -77.186f}, island_defenses_.back().pivot};
            break;
        }
        case IslandCanyonStage::Reveal:
            if (elapsed < kCanyonRevealSeconds) {
                island_camera_ = CameraPose{{-1048.58f, 36.347f, -77.186f}, island_defenses_.back().pivot};
                break;
            }
            enter(IslandCanyonStage::Fight);
            island_defenses_.back().gate = IslandGateStage::Open;
            session_.translate_track_instance(kIslandCanyonMeshes.back(), {0, -12.3f, 0});
            session_.set_track_instance_enabled(kIslandCanyonMeshes.back(), true);
            break;
        case IslandCanyonStage::Fight:
        case IslandCanyonStage::Clear:
            break;
    }
}

bool Mission::island_canyon_piece_visible(std::size_t piece) const {
    return piece != 3 || island_canyon_ >= IslandCanyonStage::Reveal;
}

Mat4 Mission::island_canyon_matrix(std::size_t piece) const {
    if (piece == 3) {
        const float fraction = island_canyon_ > IslandCanyonStage::Reveal ? 1.0f
            : std::clamp((clock_ - island_canyon_since_ - 0.6f) / 0.65f, 0.0f, 1.0f);
        return quat_trans_to_mat({}, {0, -12.3f * fraction * fraction, 0});
    }
    if (island_canyon_ < IslandCanyonStage::Extending) return identity();
    const float fraction = island_canyon_ > IslandCanyonStage::Extending ? 1.0f
        : std::clamp((clock_ - island_canyon_since_) / kCanyonBridgeSeconds, 0.0f, 1.0f);
    if (piece == 2) return quat_trans_to_mat({}, {0, -4.8f * fraction, 0});
    if (const auto& path = island_bridge_paths_[piece])
        return path->relative_pose(std::lerp(path->positions.front().frame, path->end_frame(), fraction));
    return identity();
}

Mat4 Mission::island_gate_matrix(std::size_t i) const {
    if (i == 0) return island_compound_gate_matrix();
    const IslandDefense& defense = island_defenses_[(i - 1) / 2];
    if (defense.gate < IslandGateStage::Opening) return identity();
    const float fraction = defense.gate == IslandGateStage::Open ? 1.0f
        : std::clamp((clock_ - defense.changed_at) / kGateSeconds, 0.0f, 1.0f);
    if (const auto& path = defense.paths[(i - 1) % 2])
        return path->relative_pose(std::lerp(path->positions.front().frame, path->end_frame(), fraction));
    return quat_trans_to_mat({}, {0, -5 * fraction, 0});
}

bool Mission::island_sentinel_raised(std::size_t tower) const {
    return tower < island_defenses_.size() && island_defenses_[tower].raised_at >= 0.0f &&
           island_defenses_[tower].health > 0.0f;
}

bool Mission::island_sentinel_piece_visible(std::size_t tower, std::size_t piece) const {
    return island_sentinel_raised(tower) || level_.render_extras().island_sentinels[tower][piece].model_part == 0;
}

Mat4 Mission::island_sentinel_piece_matrix(std::size_t tower, std::size_t piece) const {
    const auto& part = level_.render_extras().island_sentinels[tower][piece];
    float progress = 0.0f;
    if (island_sentinel_raised(tower)) {
        const IslandDefense& defense = island_defenses_[tower];
        progress = std::clamp((clock_ - defense.raised_at) / kGateSeconds, 0.0f, 1.0f);
    }
    const float frame = progress * float(part.frames.size() - 1);
    const std::size_t index = std::size_t(frame);
    const auto& a = part.frames[index];
    const auto& b = part.frames[std::min(index + 1, part.frames.size() - 1)];
    const float fraction = frame - float(index);
    Mat4 pose = mul(part.placement,
                    quat_trans_to_mat(slerp(a.rotation, b.rotation, fraction),
                                       a.position + (b.position - a.position) * fraction));
    if (progress >= 1.0f && island_defenses_[tower].gate == IslandGateStage::Open && part.model_part == 5) {
        const float half_yaw = (island_defenses_[tower].yaw - std::atan2(pose[8], pose[10])) * 0.5f;
        const Vec3 pivot{pose[12], pose[13], pose[14]};
        pose = mul(quat_trans_to_mat({0, std::sin(half_yaw), 0, std::cos(half_yaw)}, pivot),
                   mul(quat_trans_to_mat({}, pivot * -1.0f), pose));
    }
    return pose;
}

void Mission::update_island_missile_lock() {
    const Vec3 from = session_.player_position() + Vec3{0, 1.4f, 0};
    const Vec3 launcher = session_.has_island_launchers() ? session_.island_launcher_muzzle(island_next_launcher_) : from;
    const Vec3 forward = session_.player_forward();
    int best_index = -1;
    int best_tower = -1;
    float best_score = 1e9f;
    const auto consider = [&](const Vec3& target, int index, int tower) {
        const bool held = tower >= 0 ? island_sentinel_lock_ == tower : island_lock_ == index;
        const Vec3 toward = target - from;
        const float distance = length(toward);
        if (distance < 0.1f || distance > (held ? 210.0f : 190.0f)) return;
        const float alignment = dot(toward, forward) / distance;
        if (alignment < (held ? 0.5f : 0.65f)) return;
        const float score = distance + 65.0f * (1.0f - alignment) - (held ? 12.0f : 0.0f);
        SegmentHit hit;
        const Vec3 sight = tower >= 0 ? launcher : from;
        if (score >= best_score || session_.collision().segment_hit(sight, target, hit)) return;
        best_score = score;
        best_index = index;
        best_tower = tower;
    };
    if (!island_camera_) {
        for (std::size_t i = 0; i < island_defenses_.size(); ++i)
            if (island_defenses_[i].gate == IslandGateStage::Open && island_sentinel_raised(i))
                consider(island_defenses_[i].pivot, -1, int(i));
        for (std::size_t i = 0; i < ai_.size(); ++i) {
            const AiCar& actor = ai_[i];
            if (!actor.live()) continue;
            const bool air_target = actor.driver->role() == AiRole::Heli &&
                                    actor.roster_slot >= 10 && actor.roster_slot <= 12;
            if (!air_target && actor.driver->role() != AiRole::Pursuer) continue;
            consider(actor.driver->position() + Vec3{0, 0.65f, 0}, int(i), -1);
        }
    }
    island_lock_ = best_index;
    island_sentinel_lock_ = best_tower;
}

std::optional<Vec3> Mission::island_missile_target() const {
    if (island_camera_ || state_ != MissionState::Running) return std::nullopt;
    if (island_sentinel_lock_ >= 0 && island_sentinel_raised(std::size_t(island_sentinel_lock_)))
        return island_defenses_[std::size_t(island_sentinel_lock_)].pivot;
    if (island_lock_ >= 0 && ai_[std::size_t(island_lock_)].live())
        return ai_[std::size_t(island_lock_)].driver->position() + Vec3{0, 0.65f, 0};
    return std::nullopt;
}

std::optional<std::array<Vec3, 2>> Mission::island_sentinel_beam() const {
    for (std::size_t i = 0; i < island_defenses_.size(); ++i) {
        const IslandDefense& defense = island_defenses_[i];
        if (island_sentinel_raised(i) && clock_ - defense.last_shot <= 0.22f)
            return std::array{defense.pivot, defense.beam_end};
    }
    return std::nullopt;
}

bool Mission::hit_island_sentinel(const Vec3& impact, float blast, float damage) {
    if (island_stage_ != IslandStage::Defenses || island_camera_) return false;
    constexpr float hit_radius = 2.2f;
    for (std::size_t i = 0; i < island_defenses_.size(); ++i) {
        IslandDefense& defense = island_defenses_[i];
        if (defense.gate != IslandGateStage::Open || !island_sentinel_raised(i)) continue;
        const float distance = length(impact - defense.pivot);
        if (distance > hit_radius + blast) continue;
        SegmentHit hit;
        if (distance > hit_radius &&
            session_.collision().segment_hit(defense.pivot, impact, hit) && hit.t < 0.97f) continue;
        const float scale = distance <= hit_radius ? 1.0f : 1.0f - (distance - hit_radius) / blast;
        defense.health -= damage * scale;
        if (defense.health <= 0.0f) {
            session_.set_track_instance_enabled(kIslandFirstSentinel + i, false);
            sfx_.push_back({"SFX_ExplosionTrans", defense.pivot, 1.0f});
            if (i == island_defenses_.size() - 1) {
                island_canyon_ = IslandCanyonStage::Clear;
                island_truck_end_ = clock_;
                objective_ = "Island defenses disabled";
                hud_.objective_timer = 5.0f;
            } else update_island_objective();
            message(std::string(kSentinelDisabled[i]), 2.6f);
        }
        return true;
    }
    return false;
}

}  // namespace nf::driving

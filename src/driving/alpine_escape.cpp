#include "driving/alpine_escape.hpp"
#include "driving/car_weapons.hpp"
#include "driving/event_names.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>

namespace nf::driving {
namespace {

constexpr float kStep = 1.0f / kTickHz;
constexpr Vec3 kUp{0, 1, 0};
constexpr Vec3 kGarageStart{223.631f, 10.998f, -411.058f};
constexpr Vec3 kGarageDoor{219.885f, 12.234f, -413.024f};
constexpr Vec3 kBombPosition{225.626f, -0.154f, -413.033f};
constexpr Vec3 kGarageBlast{224.3f, 13.0f, -410.36f};
constexpr float kBarrelRadius = 0.61f;
constexpr Vec3 kExitDoor{228.831f, 12.234f, -407.854f};
constexpr Vec3 kDoorOut{-0.866f, 0, -0.5f};
constexpr Vec3 kDoorRight{0.5f, 0, -0.866f};
constexpr float kAimRange = 120.0f;
constexpr float kGateCloseSeconds = 12.0f;
constexpr float kBlastTriggerRadius = 1.0f;
constexpr int kRidePursuit = 0, kRideOncoming = 1, kRideChalet = 2;
constexpr float kSledGain = 10.0f;
constexpr float kBodyRest = 0.12f;
constexpr float kRiderSeat = 0.45f, kRiderHeight = 1.2f, kRiderHead = 0.3f;
constexpr std::size_t kGrateShotTrigger = 123;
constexpr std::size_t kPropaneTankInstance = 3387;
constexpr Vec3 kPropaneTank{204.6f, 11.4f, -430.6f};
// The assist moves the sight, never the view. The cone sizes are the port's, not read from the original.
constexpr float kAcquireDot = 0.978f;  // about twelve degrees
constexpr float kReleaseDot = 0.961f;  // about sixteen
// The sled as the script's triggers see it. The original reads the radius and box from the vehicle's
// physics data, which is not decoded; these are the port's measurements of the model.
constexpr float kSledTriggerRadius = 1.5f;
constexpr Vec3 kSledTriggerHalf{0.6f, 0.6f, 1.5f};
constexpr float kSoldierHealthScale = 12.0f / 30.0f;
constexpr float kSoldierRange = 75.0f;          // sqrt of the range-squared base 5625
constexpr float kSoldierFireInterval = 1.0f;    // 60 ticks
constexpr float kHeadOnSeconds = 3.4f;
constexpr float kGateCutSeconds = 3.8f;
constexpr float kSceneFps = 30.0f;
constexpr float kChaletInteriorFps = 15.0f;
constexpr float kChaletExitFrame = 72.0f;
constexpr float kChaletReverseFrame = 200.0f;
constexpr float kChaletReverseSeconds = 3.8f;
constexpr int kChaletSpeechElement = 178;
constexpr int kChaletMixElement = 179;
constexpr Vec3 kChaletRails[] = {{1861.463f, -236.707f, 24.018f}, {1882.946f, -241.196f, 1.224f}};
constexpr float kBridgeFireFrame = 188.0f;
constexpr float kBridgeBlastFrame = 214.0f;
constexpr float kStrafeTravel = 0.25f;
constexpr Vec3 kRavineArmor{1733.407f, -203.659f, 166.816f};

Vec3 unit(const Vec3& v) {
    const float n = length(v);
    return n > 0.0001f ? v * (1.0f / n) : Vec3{};
}

Vec3 direction(float yaw, float pitch) {
    const float cp = std::cos(pitch);
    return {std::sin(yaw) * cp, std::sin(pitch), std::cos(yaw) * cp};
}

float yaw_to(const Vec3& v) { return std::atan2(v[0], v[2]); }
float wrap(float a) { return std::remainder(a, 2.0f * std::numbers::pi_v<float>); }

void turn_sled(float target, float& heading, float& rate) {
    const float error = wrap(target - heading);
    const float target_rate = std::clamp(error * 5.0f, -1.85f, 1.85f);
    rate += (target_rate - rate) * (kStep / 0.15f);
    heading = wrap(heading + rate * kStep);
}

Vec3 path_ahead(const std::vector<Vec3>& path, std::size_t waypoint, Vec3 position, float distance) {
    for (; waypoint < path.size(); ++waypoint) {
        const Vec3 delta{path[waypoint][0] - position[0], 0, path[waypoint][2] - position[2]};
        const float span = length(delta);
        if (distance < span) return position + delta * (distance / span);
        position += delta;
        distance -= span;
    }
    return position;
}

Vec3 aim_point(const AlpineEscape::Guard& g) { return g.position + Vec3{0, g.sled ? 0.95f : 1.25f, 0}; }

std::vector<Vec3> path_positions(const CarpFile& carp, std::string_view name) {
    for (const CarpEntry* entry : carp.find("pt")) {
        const Bytes bytes = carp.payload(*entry);
        if (bytes.size() < 0x70 || load_cstr(bytes, 0x18) != name) continue;
        // The second path channel contains float4 position keys. The header
        // gives the relative key offset and count from the start of the record.
        const auto offset = load<std::uint32_t>(bytes, 0x5c);
        const auto count = load<std::uint32_t>(bytes, 0x60);
        if (offset > bytes.size() || count > (bytes.size() - offset) / 16) return {};
        std::vector<Vec3> path;
        for (std::uint32_t i = 0; i < count; ++i) {
            const std::size_t p = offset + i * 16;
            const Vec3 point{load<float>(bytes, p), load<float>(bytes, p + 4), load<float>(bytes, p + 8)};
            if (path.empty() || length(point - path.back()) > 0.05f) path.push_back(point);
        }
        return path;
    }
    return {};
}

}  // namespace

AlpineEscape::AlpineEscape(DriveSession& session, const CarpFile& carp, const MissionData& data,
                           const TrackRenderExtras& extras, DrivingCheckpoint checkpoint, int difficulty)
    : course_y_(kGarageStart[1] - Snowmobile::kRideHeight) {
    if (data.route.size() < 256) throw FormatError("MIS3 snowmobile route is incomplete");
    session.sled().set_scripted_pose(kGarageStart, heading_, 0);
    // rn 128 onward runs out through the garage and across the compound. The
    // stock road cut takes over at the first collision path, before rn 143.
    escape_path_.assign(data.route.begin() + 128, data.route.begin() + 142);
    if (data.route.size() >= 148) {
        // rn 145..147 form the branch next to the authored 007 pickup.
        pickup_path_.assign(data.route.begin() + 128, data.route.begin() + 135);
        pickup_path_.insert(pickup_path_.end(), data.route.begin() + 145, data.route.begin() + 148);
        pickup_path_.insert(pickup_path_.end(), data.route.begin() + 136, data.route.begin() + 142);
    }
    chase_path_ = path_positions(carp, "path_CollisionSnowMobile");
    if (chase_path_.size() < 2) throw FormatError("MIS3 snowmobile chase path is missing");
    chase_path_.insert(chase_path_.end(), data.route.begin(), data.route.begin() + 11);
    opening_end_ = chase_path_.size();
    chase_path_.insert(chase_path_.end(), data.route.begin() + 11, data.route.begin() + 26);
    // rn 26..38 is the parallel line through the forest. The main course
    // joins the culvert and head-on scene at rn 39.
    chase_path_.insert(chase_path_.end(), data.route.begin() + 39, data.route.begin() + 60);
    forest_checkpoint_ = chase_path_.size() - 1;  // rn 59
    chase_path_.insert(chase_path_.end(), data.route.begin() + 60, data.route.begin() + 84);
    gate_stop_ = chase_path_.size();
    chase_path_.push_back({1629.70f, -172.83f, 278.43f});
    chase_path_.insert(chase_path_.end(), data.route.begin() + 84, data.route.begin() + 85);
    bridge_camera_ = ScenePath::load(carp, "path_BridgeExpCamera");
    bridge_sled_ = ScenePath::load(carp, "path_SnowMobileBridgePath");
    bridge_heli_ = ScenePath::load(carp, "path_HeliPath");
    ravine_heli_ = ScenePath::load(carp, "path_PostBridgeHeli");
    const auto& takeoff = bridge_sled_.positions.front().value;
    chase_path_.push_back({takeoff[0], takeoff[1] - 1.05f, takeoff[2]});
    bridge_entry_ = chase_path_.size();
    // The map's rn route skips the gully. Trace the stock gunner run to the
    // chalet entrance, accounting for the camera offset.
    chase_path_.insert(chase_path_.end(), {
        {1717.0f, -197.0f, 200.6f}, {1725.6f, -200.5f, 180.5f},
        {1734.2f, -203.9f, 166.4f}, {1746.2f, -207.0f, 155.2f},
        {1759.0f, -209.6f, 146.5f}, {1773.0f, -212.8f, 139.1f},
        {1787.6f, -215.4f, 133.6f}, {1802.7f, -217.2f, 128.6f},
        {1813.6f, -217.8f, 120.3f}, {1814.9f, -217.7f, 109.6f},
        {1814.8f, -219.3f, 98.0f}, {1819.4f, -222.9f, 89.5f},
        {1822.4f, -229.4f, 78.2f}, {1827.4f, -236.2f, 64.6f},
    });
    chalet_interior_ = ScenePath::load(carp, "path_chalet");
    chalet_exit_sled_ = ScenePath::load(carp, "path_SnowMobileChalet");
    chalet_exit_camera_ = ScenePath::load(carp, "path_ChaletExitCamera");
    chalet_reverse_camera_ = ScenePath::load(carp, "path_ChaletExitCamera2");
    chalet_pursuer_path_ = ScenePath::load(carp, "path_EnemyPathChalet");
    chalet_heli_ = ScenePath::load(carp, "path_HeliChalet");
    if (const auto event = std::ranges::find(data.triggers, kChaletSpeechElement, &Trigger::element);
        event != data.triggers.end())
        chalet_speech_ = *event;
    if (const auto event = std::ranges::find(data.triggers, kChaletMixElement, &Trigger::element);
        event != data.triggers.end())
        chalet_mix_ = *event;
    post_chalet_heli_ = ScenePath::load(carp, "path_PostChaletHeli");
    cave_sled_ = ScenePath::load(carp, "path_cavejump");
    cave_camera_ = ScenePath::load(carp, "path_CaveJumpCamera");
    cave_heli_ = ScenePath::load(carp, "path_HeliCaveJump");
    const Vec3 entry = chalet_interior_.positions.front().value;
    chase_path_.push_back(entry - kUp * (0.48f + Snowmobile::kRideHeight));
    chalet_entry_ = chase_path_.size();

    // The cut leaves the sled on the first bend beyond the lodge. Keep the
    // preceding route points so the pursuing sled can follow the same trail.
    chalet_runout_ = chase_path_.size();
    chase_path_.push_back(chalet_exit_sled_.positions.back().value - kUp * (0.48f + Snowmobile::kRideHeight));
    chase_path_.push_back(data.route[92]);
    chase_path_.insert(chase_path_.end(), data.route.begin() + 94, data.route.begin() + 98);
    chase_path_.push_back({1928.2f, -251.0f, -39.5f});
    chalet_rejoin_ = chase_path_.size() - 1;
    chase_path_.insert(chase_path_.end(), data.route.begin() + 98, data.route.begin() + 109);
    // Join the separately indexed road branch below the lodge.
    chase_path_.insert(chase_path_.end(), {
        {1992.0f, -274.4f, -215.2f}, {2001.7f, -277.2f, -229.2f},
        {2013.4f, -279.4f, -241.9f}, {2025.6f, -281.1f, -253.4f},
        {2039.2f, -284.6f, -261.7f}, {2059.9f, -288.8f, -267.6f},
    });
    lower_forest_ = chase_path_.size() - 2;
    chase_path_.insert(chase_path_.end(), data.route.begin() + 241, data.route.begin() + 255);
    chase_path_.push_back(cave_sled_.positions.front().value - kUp * Snowmobile::kRideHeight);
    chase_distances_.push_back(0.0f);
    for (std::size_t i = 1; i < chase_path_.size(); ++i) {
        const Vec3 delta = chase_path_[i] - chase_path_[i - 1];
        chase_distances_.push_back(chase_distances_.back() + std::hypot(delta[0], delta[2]));
    }
    head_on_camera_ = path_positions(carp, "path_ChickenCamera");
    gate_camera_ = path_positions(carp, "path_GateCamera");
    bomb_camera_ = path_positions(carp, "path_BombCamera");
    barrels_.reserve(extras.barrels.size());
    for (const auto& barrel : extras.barrels)
        barrels_.push_back({barrel.position});

    // Staging positions and timings approximate the visible waves at the garage
    // and the start of the ridge. The snowmobile's motion uses the disc course.
    guards_ = {
        {.position={212.3f,10.61f,-419.3f}, .destination={217.5f,10.61f,-415.8f}, .appears_at=3.0f},
        {.position={209.4f,10.61f,-416.6f}, .destination={215.9f,10.61f,-414.0f}, .appears_at=4.2f},
        {.position={210.0f,10.61f,-422.1f}, .destination={216.7f,10.61f,-417.3f}, .appears_at=5.0f},
        {.position={250.0f,10.61f,-398.3f}, .destination={249.0f,10.61f,-398.3f}, .appears_at=10.0f},
        {.position={273.0f,10.61f,-378.0f}, .destination={268.0f,10.61f,-381.0f}, .appears_at=12.0f},
        {.position={290.0f,10.61f,-374.0f}, .destination={286.0f,10.61f,-374.0f}, .appears_at=13.0f},
        {.position={565.0f,-41.0f,-33.0f}, .destination={565.0f,-41.0f,-33.0f}, .appears_at=16.0f},
        {.position={606.0f,-46.0f,1.0f}, .destination={606.0f,-46.0f,1.0f}, .appears_at=18.0f},
        {.position={1632.0f,-172.8f,285.2f}, .destination={1630.0f,-172.8f,283.4f}, .health=30},
        {.position={1631.3f,-172.8f,272.8f}, .destination={1633.0f,-172.8f,274.1f}, .health=30},
        {.position={1637.0f,-164.4f,283.7f}, .destination={1637.0f,-164.4f,281.7f}, .health=36},
    };
    // A fresh start runs the disc's mission script, which places and wakes its own soldiers all along the
    // course. Checkpoint starts cannot restore the script's state yet and keep the staged waves.
    const bool scripted = checkpoint == DrivingCheckpoint::Garage;
    if (scripted) guards_.clear();
    if (!scripted) {
        // The pursuit sleds enter from different sides of the trail and trade
        // positions as the player reaches the culvert.
        guards_.push_back({.health=60, .sled=true, .lane=-3.1f, .lead=12.0f});
        guards_.push_back({.health=60, .sled=true, .lane=3.9f, .lead=27.0f});
        guards_.push_back({.health=60, .sled=true, .lane=1.3f, .lead=-14.0f});
        oncoming_rider_ = guards_.size();
        guards_.push_back({.health=60, .sled=true, .lane=-0.8f});
        guards_.push_back({.health=60, .sled=true, .lane=-4.4f, .lead=14.0f, .forest=true});
        guards_.push_back({.health=48, .sled=true, .lane=4.1f, .lead=-4.0f, .forest=true});
        chalet_pursuer_ = guards_.size();
        guards_.push_back({.health=60, .sled=true, .lane=0.45f, .lead=-11.5f});
    }
    // The stock gunner camera starts looking out the rear shutter while
    // the sled points the other way, toward the escape route.
    yaw_ = std::numbers::pi_v<float>;
    shutter_opened_at_.fill(-1.0f);
    // The chalet's guests (WRoadNetwork::GetSpecialRoads 0x221528): road segments with flag 0x100 and an id
    // in byte +89. Each is a vertical marker; the guest sits at its second node and faces along +64.
    for (const CarpEntry* entry : carp.find("rs")) {
        const Bytes bytes = carp.payload(*entry, entry->size ? entry->size : 100);
        if (bytes.size() < 92 || !(load<std::uint16_t>(bytes, 80) & 0x100) || !load<std::uint8_t>(bytes, 89)) continue;
        const std::size_t node = load<std::uint16_t>(bytes, 14);
        if (node >= data.route.size()) continue;
        chalet_guests_.push_back({.position = data.route[node],
                                  .yaw = std::atan2(load<float>(bytes, 64), load<float>(bytes, 72)),
                                  .id = load<std::uint8_t>(bytes, 89)});
    }
    if (scripted) {
        script_ = std::make_unique<ScriptRuntime>(carp);
        script_->set_difficulty(std::clamp(difficulty, 0, 2));
        difficulty_ = std::clamp(difficulty, 0, 2);
        script_yaw_ = yaw_;
        for (const CarpEntry* entry : carp.find("AISp")) {
            const Bytes bytes = carp.payload(*entry, entry->size);
            for (std::size_t k = 0; k + 112 <= bytes.size(); k += 112)
                spline_names_.emplace_back(load_cstr(bytes.subspan(k, 112), 68));
        }
        for (const std::string& name : spline_names_) {
            try {
                splines_.emplace_back(ScenePath::load(carp, name));
                if (splines_.back()->positions.empty() || splines_.back()->rotations.empty()) splines_.back().reset();
            } catch (const std::exception&) {
                splines_.emplace_back();
            }
        }
        // The elements whose default command is "follow a spline" (navigate 5), with that spline: commands
        // 59, 34, 8 and 46. Element 3, a third helicopter record, is named by no event.
        scene_actors_ = {
            {.element = 21, .model = "paris_bombvan", .spline = spline_index("path_CollisionTruck")},
            {.element = 4, .model = "junglesnow", .spline = spline_index("path_CollisionSUV")},
            {.element = 29, .model = "openheli", .helicopter = true, .spline = spline_index("path_HeliPath")},
            {.element = 48, .model = "openheli", .helicopter = true, .spline = spline_index("path_STDHeliPreGate")},
        };
        // Road segments join two `rn` nodes (word +12: low half, high half), which `data.route` holds in order.
        for (const CarpEntry* entry : carp.find("rs")) {
            const Bytes bytes = carp.payload(*entry, entry->size ? entry->size : 100);
            if (bytes.size() < 80) continue;
            const auto nodes = load<std::uint32_t>(bytes, 12);
            const std::size_t a = nodes & 0xffff, b = nodes >> 16;
            if (a < data.route.size() && b < data.route.size())
                road_speeds_.push_back({data.route[a], data.route[b], load<float>(bytes, 76)});
        }
        // Tagged routes: segments with flag 0x8 (+80) belong to the route in byte +90, in the order of the
        // halfword at +84. Each enemy sled's command names the route it drives.
        std::map<int, std::map<int, std::pair<std::size_t, std::size_t>>> tagged;
        for (const CarpEntry* entry : carp.find("rs")) {
            const Bytes bytes = carp.payload(*entry, entry->size ? entry->size : 100);
            if (bytes.size() < 92 || !(load<std::uint32_t>(bytes, 80) & 8)) continue;
            const auto nodes = load<std::uint32_t>(bytes, 12);
            if ((nodes & 0xffff) < data.route.size() && (nodes >> 16) < data.route.size())
                tagged[load<std::uint8_t>(bytes, 90)][load<std::uint16_t>(bytes, 84)] = {nodes & 0xffff, nodes >> 16};
        }
        for (const auto& [id, segments] : tagged) {
            if (id == 0) continue;   // the player's own road
            Route& route = routes_[id];
            for (const auto& [order, ends] : segments) {
                if (route.points.empty()) route.points.push_back(data.route[ends.first]);
                route.points.push_back(data.route[ends.second]);
            }
            route.distances.push_back(0);
            for (std::size_t k = 1; k < route.points.size(); ++k)
                route.distances.push_back(route.distances.back() + length(route.points[k] - route.points[k - 1]));
        }
        // AIEl records of kind 0 are the soldiers on foot. Each waits where it was placed until the script
        // activates it. They go after the sleds so the indices above stay valid.
        int element = 0;
        for (const CarpEntry* entry : carp.find("AIEl")) {
            const Bytes bytes = carp.payload(*entry, entry->size);
            for (std::size_t k = 0; k + 256 <= bytes.size(); k += 256, ++element) {
                const Vec3 position{load<float>(bytes, k + 0x30), load<float>(bytes, k + 0x34),
                                    load<float>(bytes, k + 0x38)};
                if (load<std::uint32_t>(bytes, k + 0x44) == 1) {
                    // The enemy sleds. Which of them the script wakes depends on the difficulty: the
                    // first wave is three single-seat sleds on easy and two-seaters as it gets harder.
                    // Where each rides is still the port's pattern, chosen here by element; the
                    // original's vehicle AI (AICo commands, wake distance) is not decoded.
                    // `command` is the element's default AICo command (AIEl +0xF8), which sets its turret gun.
                    struct Ride { int element, role; float lane, lead; int command; };
                    constexpr Ride rides[] = {
                        {0, kRidePursuit, -3.1f, 12.0f, 23}, {55, kRidePursuit, -3.1f, 12.0f, 51},
                        {22, kRidePursuit, 3.9f, 27.0f, 4}, {58, kRidePursuit, 3.9f, 27.0f, 53},
                        {46, kRidePursuit, 1.3f, -14.0f, 41}, {57, kRidePursuit, 1.3f, -14.0f, 52},
                        {1, kRideOncoming, -0.8f, 0.0f, 2},
                        {25, kRidePursuit, -4.4f, 14.0f, 6}, {26, kRidePursuit, 4.1f, -4.0f, 7},
                        {59, kRidePursuit, 4.1f, -4.0f, 54},
                        {2, kRideChalet, 0.45f, -11.5f, 16},
                        {47, kRidePursuit, -2.2f, -12.0f, 42}, {36, kRidePursuit, 2.4f, -9.0f, 17},
                    };
                    const auto ride = std::ranges::find(rides, element, &Ride::element);
                    if (ride == std::end(rides)) continue;
                    if (ride->role == kRideOncoming) oncoming_rider_ = guards_.size();
                    if (ride->role == kRideChalet) chalet_pursuer_ = guards_.size();
                    const std::string_view model = load_cstr(bytes.subspan(k, 256), 0x54);
                    guards_.push_back({.position = position, .health = load<float>(bytes, k + 0x4C) * kSoldierHealthScale,
                                       .sled = true, .lane = ride->lane, .lead = ride->lead,
                                       .forest = element == 25 || element == 26 || element == 59,
                                       .element = element, .dormant = true,
                                       .accuracy = int(load<std::int32_t>(bytes, k + 0x68)),
                                       .damage_modifier = int(load<std::int32_t>(bytes, k + 0x64)),
                                       .range = kSoldierRange, .two_seat = model == "supersnow",
                                       .role = ride->role});
                    Guard& sled = guards_.back();
                    sled.rider_count = int(std::min<std::uint32_t>(load<std::uint32_t>(bytes, k + 0x7C), 2));
                    for (int r = 0; r < sled.rider_count; ++r) {
                        const std::size_t at = k + 0x80 + std::size_t(r) * 0x20;
                        const auto range_class = load<std::uint32_t>(bytes, at + 0x1C);
                        // Rider health is on the same scale as the soldiers': the gun's 30 is 12 here.
                        sled.riders[std::size_t(r)] = {
                            .type = int(load<std::uint32_t>(bytes, at)),
                            .health = load<float>(bytes, at + 0x14) * kSoldierHealthScale,
                            .accuracy = int(load<std::int32_t>(bytes, at + 0x10)),
                            .damage_modifier = int(load<std::int32_t>(bytes, at + 0x0C)),
                            .range = kSoldierRange * (range_class == 2 || range_class == 4 ? 2.0f : 1.0f),
                            .armed = load<std::uint32_t>(bytes, at + 0x08) == 1};
                    }
                    sled.command = ride->command;
                    continue;
                }
                if (load<std::uint32_t>(bytes, k + 0x44) != 0) continue;
                // Health is the float at +0x4C (75, 150 or 300 here). The port's gun does 12 a hit where the
                // snowmobile gun's table entry reads 30, so health is scaled by the same 12 / 30.
                const auto range_class = load<std::uint32_t>(bytes, k + 0x74);
                guards_.push_back({.position = position, .destination = position,
                                   .health = load<float>(bytes, k + 0x4C) * kSoldierHealthScale,
                                   .element = element, .dormant = true,
                                   .accuracy = int(load<std::int32_t>(bytes, k + 0x68)),
                                   .damage_modifier = int(load<std::int32_t>(bytes, k + 0x64)),
                                   .range = kSoldierRange * (range_class == 2 || range_class == 4 ? 2.0f : 1.0f)});
                // The record starts with the soldier's matrix: its forward axis is at +0x20.
                Guard& soldier = guards_.back();
                soldier.facing = soldier.yaw = std::atan2(load<float>(bytes, k + 0x20), load<float>(bytes, k + 0x28));
                soldier.look = int(load<std::uint32_t>(bytes, k + 0x5C));
                soldier.kind = int(load<std::uint32_t>(bytes, k + 0x58));
                soldier.weapon = load<std::uint32_t>(bytes, k + 0x60) == 2 ? 2 : 1;
                soldier.entry = int(load<std::uint32_t>(bytes, k + 0x70));
                soldier.claustrophobic = range_class == 1 || range_class == 4 || range_class == 5;
            }
        }
    }
    if (checkpoint != DrivingCheckpoint::Garage) start_at(session, checkpoint);
    update_camera(session);
}

// One soldier shot at the sled (EFireWeapon, AI branch 0x14d214). A roll under the soldier's accuracy is aimed
// exactly; otherwise the aim wanders by up to 0.03 rad on each axis and may still land on the sled. A hit is
// 10 points (weapon table entry 0) of the player's 8000, here on the port's scale of 100.
float AlpineEscape::soldier_shot(const Guard& guard, float distance) {
    return soldier_shot(guard.accuracy, guard.damage_modifier, distance);
}

// The AICo commands Alpine Escape gives its sleds: route id (byte +0x7F), attack mode (+0x7A), speed limit
// (+0x60), start speed (+0x70), min distance (+0x4C), speed scaler (+0x5C), and the turret gun's seconds
// between shots (+0x64, below zero = off) and damage modifier (+0x94). Read from the level's records; a
// table here until the host reads them itself.
void AlpineEscape::set_command(Guard& g, int command) {
    struct Order { int command, route, attack; float limit, start, reach, scaler, interval; int modifier; };
    constexpr Order orders[] = {
        {23, 2, 13, 25, 0, 12, 1.1f, -1, 0},   {41, 7, 13, 25, 2, 12, 1.1f, -1, 0},
        {4, 17, 13, 25, 0, 12, 1.1f, -1, 0},   {51, 2, 13, 25, 10, 12, 1.1f, 0.2f, -50},
        {52, 7, 13, 25, 10, 12, 1.1f, 0.2f, -50}, {53, 17, 13, 25, 10, 12, 1.1f, 0.2f, -40},
        {3, 14, 15, 14, 5, 15, 1.1f, -1, 0},   {6, 13, 14, 25, 8, 15, 1.1f, 0.1f, -50},
        {7, 28, 13, 25, 8, 15, 1.1f, -1, 0},   {54, 28, 13, 25, 12, 15, 1.1f, 0.1f, -30},
        {42, 12, 13, 17, 0, 15, 1.0f, -1, 0},  {44, 12, 13, 19, 0, 15, 1.0f, 0.1f, -25},
        {17, 6, 14, 30, 10, 15, 1.1f, 0.8f, 0}, {26, 11, 13, 18, 5, 15, 1.0f, 0.1f, -50},
    };
    const auto order = std::ranges::find(orders, command, &Order::command);
    if (order == std::end(orders)) return;   // a hold, or a command for another kind of vehicle
    if (g.order == command) return;          // already running it (the original ignores a repeat)
    g.order = command;
    g.attack = order->attack;
    g.limit = order->limit;
    g.min_distance = order->reach;
    g.scaler = order->scaler;
    g.drive_speed = order->start;
    g.turret_interval = g.two_seat ? order->interval : -1.0f;
    g.turret_modifier = order->modifier;
    if (g.route == order->route) return;
    g.route = order->route;
    // Join the route at the point nearest the sled.
    g.route_s = 0;
    if (const auto route = routes_.find(g.route); route != routes_.end()) {
        float best = std::numeric_limits<float>::max();
        for (std::size_t k = 0; k < route->second.points.size(); ++k)
            if (const float d = length(route->second.points[k] - g.position); d < best) {
                best = d;
                g.route_s = route->second.distances[k];
            }
    }
}

float AlpineEscape::soldier_shot(int accuracy, int damage_modifier, float distance) {
    const auto roll = [&] {
        soldier_random_ = soldier_random_ * 1664525u + 1013904223u;
        return float(soldier_random_ >> 8) / 16777216.0f;
    };
    bool hit = roll() * 100.0f < float(std::clamp(accuracy, 0, 100));
    if (!hit) {
        const float spread = 2.0f * 0.015f * distance;
        hit = std::abs((roll() * 2.0f - 1.0f) * spread) < kSledTriggerHalf[0] &&
              std::abs((roll() * 2.0f - 1.0f) * spread) < kSledTriggerHalf[1];
    }
    const float modifier = float(std::clamp(damage_modifier + 100, 0, 200)) / 100.0f;
    return hit ? 10.0f * modifier * (100.0f / 8000.0f) : 0.0f;
}

// An enemy sled under its AICo command: it follows its own tagged route through the road data (navigate
// mode 4) at the speed its attack mode asks for (AIGroundVehicle::DoAttackMode 0x12e808), and shoots.
// The original steers a physical sled at a point kept ahead on the route; here the sled is moved along the
// route's centre line, and how fast it gains speed is the port's.
float AlpineEscape::drive_script_sled(Guard& g, const DriveSession& session, std::vector<SoundEvent>& sounds) {
    float damage = 0;
    const Vec3 to_player = session.player_position() - g.position;
    const float distance = length(to_player);
    const auto route = routes_.find(g.route);
    if (route != routes_.end() && route->second.points.size() >= 2) {
        const Route& path = route->second;
        const bool ahead = dot(to_player, direction(g.yaw, 0)) > 0;
        const float target = speed_, reach = g.min_distance;
        float want = 0;
        if (g.attack == 13) {          // pursue
            // On a route, a sled pointing more than 45 degrees away from its target (it has got ahead)
            // drops to 0.6 of the target's speed and lets it catch up (0x12eb60..0x12ebb0).
            if (distance > 0.01f && dot(direction(g.yaw, 0), to_player * (1.0f / distance)) < 0.7071f)
                want = 0.6f * target;
            else if (distance < reach) want = ahead ? 0.8f * target : std::max(30.0f, target * g.scaler);
            else want = std::max(30.0f, target * std::min(g.scaler, 0.75f * distance / std::max(reach, 1.0f))) *
                        (distance > 2.0f * reach ? g.scaler : 1.0f);
            want = std::min(want, g.limit);
        } else if (g.attack == 14) {   // pace the target
            want = std::clamp(ahead || distance < reach ? target * g.scaler : 0.8f * target, 10.0f, g.limit);
        } else if (g.attack == 15) {   // the road's recorded speed, banded to the target
            const float base = road_speed(g.position);
            want = distance < reach || ahead ? std::max(base, 1.1f * target)
                 : distance >= 2.0f * reach ? 0.75f * base : std::max(0.85f * base, 0.85f * target);
            want = std::min(want, g.limit);
        } else if (g.attack == 12) {
            want = 7.5f;
        }
        if (g.route_s >= path.distances.back()) want = 0;
        g.drive_speed += std::clamp(want - g.drive_speed, -kSledGain * kStep, kSledGain * kStep);
        g.route_s = std::min(g.route_s + g.drive_speed * kStep, path.distances.back());
        const auto sample = [&](float s) {
            s = std::clamp(s, 0.0f, path.distances.back());
            const auto it = std::ranges::upper_bound(path.distances, s);
            const std::size_t k = std::clamp<std::size_t>(std::size_t(it - path.distances.begin()), 1, path.points.size() - 1);
            const float span = std::max(0.01f, path.distances[k] - path.distances[k - 1]);
            return path.points[k - 1] + (path.points[k] - path.points[k - 1]) * ((s - path.distances[k - 1]) / span);
        };
        const Vec3 delta = sample(g.route_s + 4.0f) - sample(g.route_s - 4.0f);
        const Vec3 forward = unit(Vec3{delta[0], 0, delta[2]});
        g.position = sample(g.route_s);
        GroundHit ground;
        if (session.collision().ground_below(g.position + kUp * 1.6f, ground) &&
            std::abs(ground.point[1] - g.position[1]) <= 2.4f)
            g.position[1] = ground.point[1];
        turn_sled(yaw_to(forward), g.yaw, g.turn_rate);
    }
    if (g.two_seat && distance > 0.01f &&
        std::ranges::any_of(g.riders, [](const Guard::Rider& r) { return r.type == 15 && r.health > 0; })) {
        // TurnTurret 0x12f170: the angle between the sled's heading and the line to the target, in turns,
        // counted the way that puts a target on the sled's +x side at 0.75. The turret steps 0.005 of a turn
        // a tick the short way round and is "on target" only once it sits exactly there. supersnow sets no
        // TURRET_RANGE, so the arc is the whole circle.
        const Vec3 forward = direction(g.yaw, 0), aim = to_player * (1.0f / distance);
        float want = std::acos(std::clamp(dot(aim, forward), -1.0f, 1.0f)) / (2.0f * std::numbers::pi_v<float>);
        if (aim[2] * forward[0] - aim[0] * forward[2] < 0) want = 1.0f - want;
        constexpr float kTurretStep = 0.005f;
        const float gap = std::remainder(want - g.turret, 1.0f);
        if (std::abs(gap) > kTurretStep) g.turret += gap > 0 ? kTurretStep : -kTurretStep;
        else g.turret = want;
        g.turret -= std::floor(g.turret);
        g.turret_on = g.turret == want - std::floor(want);
    }
    if (g.hold_fire || !visible(session, aim_point(g))) return 0;
    if (g.two_seat) {
        // The vehicle's turret fires single shots at the command's interval while the rear
        // gunner lives and the turret is on its target (AIGroundVehicle::FireBullets 0x12f730).
        // Accuracy is the difficulty bonus alone; a miss wanders like a soldier's and can still land.
        const bool gunner = std::ranges::any_of(g.riders, [](const Guard::Rider& r) {
            return r.type == 15 && r.health > 0; });
        if (gunner && g.turret_interval >= 0 && g.turret_on && clock_ >= g.fire_at && distance < kSoldierRange) {
            g.fire_at = clock_ + std::max(g.turret_interval, kStep);
            constexpr int bonus[] = {0, 12, 25};
            damage += soldier_shot(bonus[difficulty_], g.turret_modifier, distance);
            if (clock_ >= g.turret_sound_at) {
                g.turret_sound_at = clock_ + 0.25f;
                sounds.push_back({"SFX_par_hmachgun1", g.position, 0.43f});
            }
        }
    } else if (const Guard::Rider& rider = g.riders[0];
               !g.puppet && rider.armed && rider.health > 0 && clock_ >= g.fire_at && distance < rider.range) {
        // The rider of a single-seat sled shoots like a soldier on foot: one fire animation
        // every 60 ticks, his own accuracy, 10 points (AICharacterEnemySnow::DoArmed
        // 0x11e9a0). The +-120 degree arc and shots per animation are not modelled.
        g.fire_at = clock_ + kSoldierFireInterval;
        sounds.push_back({"SFX_par_hmachgun1", g.position, 0.43f});
        damage += soldier_shot(rider.accuracy, rider.damage_modifier, distance);
    }
    return damage;
}

float AlpineEscape::road_speed(const Vec3& position) const {
    float best = std::numeric_limits<float>::max(), speed = 0;
    for (const RoadSpeed& road : road_speeds_) {
        const Vec3 along = road.b - road.a;
        const float span = dot(along, along);
        const float t = span > 0 ? std::clamp(dot(position - road.a, along) / span, 0.0f, 1.0f) : 0.0f;
        const Vec3 offset = position - (road.a + along * t);
        const float distance = dot(offset, offset);
        if (distance < best) {
            best = distance;
            speed = road.speed;
        }
    }
    return speed;
}

void AlpineEscape::reset_aim() {
    // After a cut the script says where the gunner looks (ESetAutoDriveCamOnMovie): back over the tail
    // (180) early on, ahead (0) later. The staged opening always looked ahead.
    yaw_ = script_ ? script_yaw_ : 0.0f;
    pitch_ = 0;
}

float AlpineEscape::prop_frame(std::size_t instance) const {
    if (const auto played = prop_played_at_.find(instance); played != prop_played_at_.end())
        return (clock_ - played->second) * 15.0f;
    // Without the script only the hill shack is staged; show it settled.
    return !script_ && instance == kHillShackInstance && token_revealed_ ? 1000.0f : -1.0f;
}

float AlpineEscape::shutter_frame(std::size_t shutter) const {
    // The roll-up animation is 16 frames at 15 per second.
    constexpr float kLast = 15.0f;
    if (!script_) return kLast * (shutter == 0 ? door_lift_ / 2.42f : shutter == 1 ? exit_door_lift_ / 3.2f : 0.0f);
    if (shutter >= shutter_opened_at_.size() || shutter_opened_at_[shutter] < 0) return 0.0f;
    return std::min((clock_ - shutter_opened_at_[shutter]) * 15.0f, kLast);
}

AlpineEscape::Guard* AlpineEscape::soldier(int element) {
    const auto it = std::ranges::find_if(guards_, [&](const Guard& g) { return element >= 0 && g.element == element; });
    return it == guards_.end() ? nullptr : &*it;
}

void AlpineEscape::event(const ScriptEvent& event, bool) {
    using Kind = ScriptArg::Kind;
    const std::string_view name = event_name(event.id);
    const auto arg = [&](std::size_t i, Kind kind) -> const ScriptArg* {
        return i < event.args.size() && event.args[i].kind == kind ? &event.args[i] : nullptr;
    };
    if (name == "EActivateAIElement" || name == "EDeactivateAIElement" || name == "EKillAIElement") {
        const ScriptArg* target = arg(0, Kind::AiElement);
        if (SceneActor* actor = target ? scene_actor(target->index) : nullptr) {
            if (name == "EActivateAIElement" && !actor->active) {
                // Waking queues the default command: the spline from its start, at full throttle.
                actor->active = true;
                actor->time = 0;
                actor->throttle = actor->desired = 1;
                if (actor->spline >= 0 && splines_[std::size_t(actor->spline)])
                    actor->pose = splines_[std::size_t(actor->spline)]->pose(0);
            } else if (name == "EDeactivateAIElement") {
                actor->active = false;   // ForceVehicleToSleep: gone at once
            } else if (name == "EKillAIElement") {
                actor->wrecked = true;
            }
            return;
        }
        Guard* guard = target ? soldier(target->index) : nullptr;
        if (!guard) return;
        if (name == "EActivateAIElement") {
            if (guard->dormant) guard->fire_at = clock_ + 1.2f;
            // Waking queues the element's default command (AIEl +0xF8).
            if (guard->dormant && guard->sled) set_command(*guard, guard->command);
            if (guard->dormant) guard->activated_at = clock_;
            guard->dormant = false;
        } else if (name == "EDeactivateAIElement") {
            guard->dormant = true;
        } else if (guard->dormant) {
            guard->health = 0;   // killed before it ever appeared: nothing to see or hear
        } else if (script_sounds_) {
            damage_guard(*guard, guard->health, {}, *script_sounds_);
        }
    } else if (name == "ESetAvoidZone") {
        // The zone itself (the firing trigger's centre and radius) is not kept: see the soldier's
        // side-step in the renderer.
        const ScriptArg* target = arg(0, Kind::AiElement);
        if (Guard* guard = target ? soldier(target->index) : nullptr) guard->avoids = true;
    } else if (name == "EAIElementFireOff" || name == "EAIElementFireOn") {
        const ScriptArg* target = arg(0, Kind::AiElement);
        if (Guard* guard = target ? soldier(target->index) : nullptr) guard->hold_fire = name == "EAIElementFireOff";
    } else if (name == "EPlayerSetImmunity") {
        if (!event.args.empty()) immune_ = event.args[0].as_int() != 0;
    } else if (name == "EPlaySystemAnim") {
        // The instance reference ends in the record's byte offset; records are 64 bytes.
        const ScriptArg* target = arg(2, Kind::Instance);
        if (!target) return;
        const std::size_t instance = std::strtoul(target->text.substr(target->text.rfind(':') + 1).c_str(), nullptr, 10) / 64;
        // The fourth argument names a particle system, which is not read. The propane tank is given the
        // port's fireball in its place; the tower and shacks go up with the barrels or grenade that set them off.
        if (instance == kPropaneTankInstance && prop_played_at_.try_emplace(instance, clock_).second) {
            blasts_.push_back({kPropaneTank, 1.6f});
            if (script_sounds_) script_sounds_->push_back({"SFX_sno_LrgExp", kPropaneTank, 1.0f});
        }
        // Type 4 is a smack: the original hands the pieces to its physics. Here they are thrown along the
        // sled's travel (see the renderer), so the push is remembered.
        if (event.args.size() > 1 && event.args[1].as_int() == 4) prop_push_.try_emplace(instance, player_velocity_);
        prop_played_at_.try_emplace(instance, clock_);
        if (instance == kHillShackInstance) token_revealed_ = true;
        const auto it = std::ranges::find(kShutters, instance);
        if (it == std::end(kShutters)) return;
        float& opened = shutter_opened_at_[std::size_t(it - std::begin(kShutters))];
        if (opened < 0) opened = clock_;
    } else if (name == "EPlaySoundPos") {
        const ScriptArg* where = arg(0, Kind::Trigger);
        const ScriptArg* bank = arg(1, Kind::Text);
        const ScriptArg* sound = arg(2, Kind::Text);
        if (!where || !bank || !sound || !script_sounds_ || std::size_t(where->index) >= script_->triggers().size()) return;
        // The fourth argument is set only on the looping klaxon. Looping positional voices are not handled yet.
        if (event.args.size() > 3 && event.args[3].as_int() != 0) return;
        if (sound->text == "SFX_hugeexp" && !garage_destroyed()) script_garage_blast_ = true;
        script_sounds_->push_back({sound->text, script_->triggers()[std::size_t(where->index)].pos, 0.85f, false,
                                   bank->text});
    } else if (name == "EStreamEvent") {
        // Speech lines, the cutscene tracks ("NIS": garagedeux is the whole garage scene, with Zoe hot-wiring
        // the sled) and the music (`nointro`, queued as the garage blows up). The fourth word is the loop
        // flag; a non-zero last word only prebuffers the stream, and a later EReleaseStream starts it.
        const ScriptArg* kind = arg(0, Kind::Text);
        const ScriptArg* stream = arg(1, Kind::Text);
        if (!kind || !stream || !script_sounds_) return;
        const bool music = kind->text == "music";
        if (!music && kind->text != "speech" && kind->text != "NIS") return;
        std::string file = stream->text + ".asf";
        std::ranges::transform(file, file.begin(), [](unsigned char c) { return char(std::tolower(c)); });
        const bool loop = event.args.size() > 3 && event.args[3].as_int() != 0;
        SoundEvent sound{file, {}, 1.0f, true, music ? (loop ? "music-loop" : "music") : ""};
        if (event.args.size() > 5 && event.args[5].as_int() != 0) held_stream_ = std::move(sound);
        else script_sounds_->push_back(std::move(sound));
    } else if (name == "EReleaseStream") {
        if (held_stream_ && script_sounds_) script_sounds_->push_back(std::move(*held_stream_));
        held_stream_.reset();
    } else if (name == "EAICommand") {
        // Thirty seconds into the gate hold the helicopter (element 48) is ordered to fire at the gate
        // (command 49, easy and medium). The helicopter and its rocket are not drawn or flown yet; the
        // strike lands after a flight time that is the port's.
        const ScriptArg* command = arg(0, Kind::AiController);
        const ScriptArg* who = arg(2, Kind::AiElement);
        if (SceneActor* actor = command && who ? scene_actor(who->index) : nullptr; actor && actor->helicopter) {
            if (actor->command == command->index) return;   // a repeat of the command in force is ignored
            actor->command = command->index;
            // AIHelicopter::NewState 0x138fa8. Attack mode 10 fires rockets at the command's fixed point
            // (count from +0x68: 1, or without limit when 0); navigate 5 moves it to another spline;
            // navigate 1 or 2 flies it to the command's point. Any command replaces the rocket order.
            struct Order {
                int command;
                int kind;   // 0 rockets, 1 spline, 2 fly to a point
                Vec3 point;
                int rockets;
                std::string_view spline;
            };
            static constexpr Order orders[] = {
                {18, 0, {1726.2f, -195.6f, 196.4f}, 1, {}}, {19, 0, {1717.5f, -198.4f, 176.8f}, 1, {}},
                {20, 0, {1728.5f, -202.5f, 155.6f}, 1, {}}, {21, 0, {1753.4f, -205.4f, 156.9f}, 1, {}},
                {22, 0, {1761.3f, -209.4f, 131.8f}, 1, {}}, {30, 0, {1794.9f, -214.9f, 140.4f}, 1, {}},
                {31, 0, {1800.5f, -218.6f, 138.6f}, 1, {}}, {32, 0, {1806.6f, -219.5f, 134.9f}, 1, {}},
                {33, 0, {1822.5f, -236.6f, 53.6f}, 1, {}},  {35, 0, {1817.5f, -235.7f, 55.9f}, 1, {}},
                {37, 0, {2214.3f, -309.2f, -255.6f}, 1, {}}, {38, 0, {2203.6f, -309.4f, -261.3f}, 1, {}},
                {49, 0, {1640.2f, -169.7f, 278.0f}, 1, {}}, {50, 0, {1633.0f, -172.9f, 278.6f}, -1, {}},
                {25, 1, {}, 0, "path_HeliChalet"}, {39, 1, {}, 0, "path_HeliCaveJump"},
                {36, 2, {2234.9f, -302.2f, -246.1f}, 0, {}}, {57, 2, {2361.5f, -296.3f, -112.5f}, 0, {}},
                {48, 2, {1581.6f, -158.4f, 284.5f}, 0, {}},
            };
            // Command 9, the rocket at the bridge, is left to the port's staged bridge scene.
            const auto order = std::ranges::find(orders, command->index, &Order::command);
            if (order == std::end(orders)) return;
            // In the original any later command stops the firing. Here a counted rocket still owed is kept
            // when the helicopter is merely sent to a point, because the port's helicopter reaches its
            // triggers at slightly different times and the gate scene depends on that one rocket.
            if (order->kind != 2 || actor->rockets < 0) actor->rockets = 0;
            if (order->kind == 0) {
                actor->rockets = order->rockets;
                actor->aim = order->point;
                actor->ordered_at = clock_;
            } else if (order->kind == 1) {
                actor->spline = spline_index(order->spline);
                actor->next = -1;
                actor->time = 0;
                actor->goal.reset();
                if (actor->throttle <= 0) actor->throttle = actor->desired = 1;
            } else {
                actor->goal = order->point;
            }
            return;
        }
        // A new command replaces a sled's route, speed rule and turret settings.
        if (Guard* sled = command && who ? soldier(who->index) : nullptr; sled && sled->sled)
            set_command(*sled, command->index);
    } else if (name == "EDamagePlayer") {
        // Points of the player's 8000, on the port's scale of 100 (driving into the drain grate: 800).
        if (!event.args.empty()) script_damage_ += event.args[0].as_float() * (100.0f / 8000.0f);
    } else if (name == "EPlayerWin") {
        script_won_ = true;
    } else if (name == "ESpawnExplosionStatic") {
        // A fireball and its sound at a trigger's position. It harms nothing here and fires no trigger; the
        // other arguments (0, 2, 2, 20, 9 or 0, 0) are not decoded.
        const ScriptArg* where = arg(0, Kind::Trigger);
        if (!where || std::size_t(where->index) >= script_->triggers().size()) return;
        const Vec3 pos = script_->triggers()[std::size_t(where->index)].pos;
        // The sixth argument is the kind: 9 draws `snowspecificexplosion`, 0 one of the `Ex_Small` set
        // (ESpawnExplosion 0x15a098).
        const bool snow = event.args.size() > 5 && event.args[5].as_int() == 9;
        blasts_.push_back({pos, 0.72f, snow ? "snowspecificexplosion" : "Ex_Small"});
        if (script_sounds_) script_sounds_->push_back({"SFX_sno_MedExp", pos, 1.0f});
    } else if (name == "ESetNextAISpline") {
        // The path to carry on along when the current one runs out.
        const ScriptArg* who = arg(0, Kind::AiElement);
        const ScriptArg* spline = arg(1, Kind::AiSpline);
        if (SceneActor* actor = who && spline ? scene_actor(who->index) : nullptr) actor->next = spline->index;
    } else if (name == "EPathSetDesiredThrottleStatic" || name == "EPathSetTimeStatic") {
        const ScriptArg* who = arg(1, Kind::AiElement);
        SceneActor* actor = who ? scene_actor(who->index) : nullptr;
        if (!actor || event.args.size() < 3) return;
        if (name == "EPathSetDesiredThrottleStatic") {
            // Taken to apply at once; the rate the original eases at without EPathChangeThrottle was not read.
            actor->throttle = actor->desired = event.args[2].as_float();
        } else if (actor->spline >= 0 && splines_[std::size_t(actor->spline)]) {
            actor->time = event.args[2].as_float() * splines_[std::size_t(actor->spline)]->end_frame();
        }
    } else if (name == "EControlToSpline") {
        // The player's sled handed to a spline. Only the road collision is taken from here; the bridge, the
        // chalet and the cave jump are still started by the port's own stages at the same places.
        const ScriptArg* spline = arg(1, Kind::AiSpline);
        if (!spline || std::size_t(spline->index) >= spline_names_.size()) return;
        if (spline_names_[std::size_t(spline->index)] != "path_CollisionSnowMobile") return;
        stage_ = Stage::RoadCut;
        stage_time_ = 0;
        road_scripted_ = true;
        road_released_ = cut_over_ = false;
        lock_.reset();
    } else if (name == "EEndControlToSpline") {
        if (stage_ == Stage::RoadCut && road_scripted_ && !road_released_) road_release_pending_ = true;
    } else if (name == "EPathChangeThrottleStatic") {
        // A spline vehicle eases to a new throttle: wait `delay` updates, then move by `accel` an update.
        if (const ScriptArg* who = arg(1, Kind::AiElement); who && event.args.size() >= 5)
            if (SceneActor* actor = scene_actor(who->index)) {
                actor->delay = event.args[2].as_int();
                actor->accel = event.args[3].as_float();
                actor->desired = event.args[4].as_float();
                return;
            }
        // The castle gate's leaves swing shut along a path. The cut starts them (target throttle 0.12) and
        // shooting the gate control (trigger 104) sets the throttle to zero, which stops them part open.
        const ScriptArg* target = arg(0, Kind::Instance);
        if (!target || event.args.size() < 5) return;
        const std::size_t instance = std::strtoul(target->text.substr(target->text.rfind(':') + 1).c_str(), nullptr, 10) / 64;
        if (std::ranges::find(kGateLeaves, instance) == std::end(kGateLeaves)) return;
        if (event.args[4].as_float() > 0) gate_closing_since_ = clock_;
        else if (gate_closing_since_ >= 0 && gate_closure_ < 1) gate_stopped_ = true;
    } else if (name == "EAutoDriveSpeedChange") {
        if (event.args.empty()) return;
        drive_factor_ = event.args[0].as_float();
        if (drive_factor_ > 0) leave_garage_ = true;
    } else if (name == "EPlayCameraSpline") {
        const ScriptArg* spline = arg(0, Kind::AiSpline);
        if (!spline || std::size_t(spline->index) >= spline_names_.size()) return;
        const std::string& path = spline_names_[std::size_t(spline->index)];
        if (path == "path_BombCamera") {
            bomb_cut_ = true;
            return;
        }
        if (path == "path_ChickenCamera") head_on_cut_ = true;
        else if (path == "path_GateCamera") gate_cut_ = true;
        else return;
        cut_over_ = false;
    } else if (name == "EEndCameraAnim") {
        bomb_cut_ = false;
        cut_over_ = true;
    } else if (name == "ESetAutoDriveCamOn" || name == "ESetAutoDriveCamOnMovie") {
        // Start yaw in degrees (the second argument is pitch). Taken as relative to the sled, like the port's
        // aim; the original's reference frame was not confirmed.
        if (event.args.empty()) return;
        script_yaw_ = wrap(event.args[0].as_float() * std::numbers::pi_v<float> / 180.0f);
        if (!exterior()) reset_aim();
    }
}

float AlpineEscape::target_health(int kind, int ai_element) {
    if (kind != 4) return 1;
    const Guard* guard = soldier(ai_element);
    return guard ? guard->health / kSoldierHealthScale : 1;
}

void AlpineEscape::start_at(DriveSession& session, DrivingCheckpoint checkpoint) {
    // Seed the completed scenery and pickups on a fresh mission, without
    // running the skipped encounters or queuing their audio and effects.
    clock_ = 30.0f;
    departure_ = kDepartureCutEnd;
    garage_detonated_at_ = clock_ - 10.0f;
    door_lift_ = 2.42f;
    exit_door_lift_ = 3.2f;
    for (Barrel& barrel : barrels_)
        barrel.destroyed = length(barrel.center - kGarageBlast) < 12.0f;
    grate_broken_ = passed_opening_ = armor_ = true;
    armor_points_ = 50.0f;

    collected_grenades_ = checkpoint != DrivingCheckpoint::Forest;
    grenade_ammo_ = collected_grenades_ ? 21 : 0;
    gate_destroyed_ = collected_grenades_ && checkpoint != DrivingCheckpoint::Gate;
    gate_closure_ = collected_grenades_ ? 1.0f : 0.0f;
    if (gate_destroyed_) grenade_ammo_ = 20;

    std::size_t point = forest_checkpoint_;
    stage_ = Stage::ForestRun;
    stage_time_ = 0;
    reset_aim();
    speed_ = 19.0f;
    if (checkpoint == DrivingCheckpoint::Gate) {
        point = gate_stop_;
        stage_ = Stage::GateHold;
        speed_ = 0.0f;
        grenade_selected_ = true;
    } else if (checkpoint == DrivingCheckpoint::Bridge) {
        point = gate_stop_ + 1;
        stage_ = Stage::GateClear;
        speed_ = 8.0f;
    } else if (checkpoint == DrivingCheckpoint::Chalet) {
        point = chalet_entry_ - 2;
        stage_ = Stage::Ravine;
        speed_ = 4.0f;
        stage_time_ = (chase_distances_[point] - chase_distances_[bridge_entry_]) / 23.0f;
        helicopter_attack_at_ = clock_ + 1.2f;
    } else if (checkpoint == DrivingCheckpoint::Pursuit || checkpoint == DrivingCheckpoint::LowerForest) {
        point = checkpoint == DrivingCheckpoint::Pursuit ? chalet_rejoin_ : lower_forest_;
        begin_chalet_chase(point);
        stage_time_ = (chase_distances_[point] - chase_distances_[chalet_rejoin_]) / 23.0f;
        chalet_door_at_ = chalet_window_at_ = clock_ - 10.0f;
    }
    if (chalet_chase())
        std::ranges::fill(chalet_rail_at_, clock_ - 10.0f);
    if (checkpoint == DrivingCheckpoint::Chalet || chalet_chase()) {
        bridge_destroyed_at_ = clock_ - 10.0f;
        ravine_armor_collected_ = true;
    }

    waypoint_ = point + 1;
    chase_distance_ = chase_distances_[point];
    heading_ = yaw_to(chase_path_[waypoint_] - chase_path_[point]);
    turn_rate_ = 0;
    course_y_ = chase_path_[point][1];
    follow_ground(session, chase_path_[point] + kUp * Snowmobile::kRideHeight);
    update_helicopter();
}

int AlpineEscape::timer_digit() const {
    // The script's timer 3 runs from 1 to 6 over the cut, with a beep each second and then each quarter.
    // Which digit the display shows at each beep is not decoded. The sled reaches the end of the cut near
    // 4.8 here, so the display is set to reach zero then.
    if (script_) return std::clamp(int(std::ceil(4.75f - script_->timer_seconds(3))), 0, 3);
    return std::clamp(int(std::ceil((kTimerZero - departure_) / 0.5f)), 0, 3);
}

const char* AlpineEscape::objective() const {
    if (gate_waiting()) return "Blast the gate with the JL-7C";
    if (pursuing_helicopter() || in_chalet() || chalet_chase() || trail_end()) return "Evade Drake's pursuing forces";
    return stage_ == Stage::Garage || stage_ == Stage::Escape
        ? "Escape from Drake's castle compound" : "Cover Zoe as she drives";
}

void AlpineEscape::advance_driver(DriveSession& session) {
    if (stage_ == Stage::Garage) {
        if (script_) {
            // The script opens the shutters and releases the sled (EAutoDriveSpeedChange) on its own clock.
            door_lift_ = 2.42f * shutter_frame(0) / 15.0f;
            exit_door_lift_ = 3.2f * shutter_frame(1) / 15.0f;
            if (!leave_garage_) return;
            if (shutter_opened_at_[1] < 0) shutter_opened_at_[1] = clock_;
        } else {
            door_lift_ = 2.42f * std::clamp((stage_time_ - 0.6f) / 2.2f, 0.0f, 1.0f);
            const bool cleared = std::none_of(guards_.begin(), guards_.begin() + 3,
                                              [](const Guard& guard) { return guard.health > 0; });
            if (stage_time_ < 5.5f || (!cleared && stage_time_ < 11.0f)) return;
        }
        stage_ = Stage::Escape;
        stage_time_ = 0;
        reset_aim();
        lock_.reset();
    }
    if (stage_ == Stage::Escape && exit_door_lift_ < 3.2f) {
        exit_door_lift_ = script_ ? 3.2f * shutter_frame(1) / 15.0f : 3.2f * std::clamp(stage_time_ / 1.4f, 0.0f, 1.0f);
        if (exit_door_lift_ < 3.2f) return;
    }
    if (stage_ == Stage::RoadCut && road_scripted_) {
        // The road collision: the sled rides path_CollisionSnowMobile on the path's own keys until the
        // script ends it (EEndControlToSpline, 9.7 s in), is put back on the trail where command 43 sets it
        // down, and the outside view lasts until EEndCameraAnim a little farther on.
        const int spline = spline_index("path_CollisionSnowMobile");
        if (road_release_pending_) {
            road_release_pending_ = false;
            road_released_ = true;
            // Command 43 for the player: at (525.7, -35.1, -42.2), which is the spline's last key, 15 a second.
            const std::size_t point = opening_end_ - 12;
            waypoint_ = point + 1;
            chase_distance_ = chase_distances_[point];
            heading_ = yaw_to(chase_path_[waypoint_] - chase_path_[point]);
            turn_rate_ = 0;
            course_y_ = chase_path_[point][1];
            heave_speed_ = 0;
            sled_up_ = kUp;
            speed_ = 15.0f;
            follow_ground(session, chase_path_[point] + kUp * Snowmobile::kRideHeight);
        }
        if (!road_released_ && spline >= 0 && splines_[std::size_t(spline)]) {
            follow_scene_sled(session, splines_[std::size_t(spline)]->pose(stage_time_ * kSceneFps), 0.70f);
            // A backstop only: the script ends the ride well before this.
            if (stage_time_ > 14.0f) road_release_pending_ = true;
            return;
        }
        if (cut_over_ || stage_time_ > 16.0f) {
            stage_ = Stage::Chase;
            stage_time_ = 0;
            road_scripted_ = false;
            reset_aim();
        }
    } else if (stage_ == Stage::RoadCut) {
        if (stage_time_ >= 2.5f) {
            stage_ = Stage::Chase;
            stage_time_ = 0;
            reset_aim();
        }
    }
    if (stage_ == Stage::TrailEnd) return;
    if (stage_ == Stage::CaveJump) {
        const float frame = stage_time_ * kSceneFps;
        follow_scene_sled(session, cave_sled_.pose(frame), 0.0f);
        if (frame >= cave_camera_.end_frame()) {
            stage_ = Stage::TrailEnd;
            speed_ = 0;
        }
        return;
    }
    if (stage_ == Stage::BridgeCut) {
        advance_bridge(session);
        return;
    }
    if (stage_ == Stage::ChaletInterior || stage_ == Stage::ChaletExit) {
        advance_chalet(session);
        return;
    }
    // With the script the leaves close slowly through the approach, until the control is shot. The time
    // to close is the port's: the leaves' path speed has not been read.
    if (script_ && gate_closing_since_ >= 0 && !gate_stopped_)
        gate_closure_ = std::clamp((clock_ - gate_closing_since_) / kGateCloseSeconds, 0.0f, 1.0f);
    if (stage_ == Stage::GateHold) {
        if (!gate_destroyed_ && !gate_stopped_) return;
        stage_ = Stage::GateClear;
        stage_time_ = 0;
    }
    if (stage_ == Stage::GateCut) {
        if (!script_) gate_closure_ = std::clamp(stage_time_ / 1.8f, 0.0f, 1.0f);
        // The staged length stands when the script is absent; with it, a generous limit is only a backstop.
        if (script_ ? cut_over_ || stage_time_ >= 2.0f * kGateCutSeconds : stage_time_ >= kGateCutSeconds) {
            stage_ = Stage::GateApproach;
            stage_time_ = 0;
            reset_aim();
        }
    }
    if (stage_ == Stage::HeadOn &&
        (script_ ? cut_over_ || stage_time_ >= 2.0f * kHeadOnSeconds : stage_time_ >= kHeadOnSeconds)) {
        stage_ = Stage::ForestRun;
        stage_time_ = 0;
        reset_aim();
    }
    if (stage_ == Stage::Escape && token_revealed_ && !pickup_path_.empty() &&
        waypoint_ <= 7 && session.player_position()[2] < -296.0f) {
        escape_path_ = std::move(pickup_path_);
        pickup_path_.clear();
    }
    const auto& path = stage_ == Stage::Escape ? escape_path_ : chase_path_;
    Vec3 p = session.player_position();
    const bool cut = stage_ == Stage::Escape && waypoint_ + 2 >= path.size();
    const bool approach = stage_ == Stage::GateApproach || stage_ == Stage::GateCut;
    float target_speed = (stage_ == Stage::Ravine || chalet_chase()) ? 23.0f
        : stage_ == Stage::HeadOn || approach ? 8.0f
        : stage_ == Stage::Escape && !cut ? 15.0f : 19.0f;
    const bool stopping = approach && waypoint_ == gate_stop_;
    // On the script, the factor sets the pace. A factor of zero is a scripted halt (the sled stops a second
    // before the head-on cut). It is honoured on the open course; inside the staged cuts and after the gate,
    // where the script is not driving the stages yet, the staged speed stands in for it, as it does if a
    // halt outlasts five seconds.
    if (script_) {
        const bool open_course = stage_ == Stage::Escape || stage_ == Stage::Chase || stage_ == Stage::Pursuit ||
                                 stage_ == Stage::ForestRun;
        halted_ = drive_factor_ <= 0 && open_course ? halted_ + kStep : 0.0f;
        if (const float limit = road_speed(p); limit > 0 && (drive_factor_ > 0 || (open_course && halted_ < 5.0f)))
            target_speed = drive_factor_ * limit;
    }
    const float brake_speed = stopping ? std::max(2.0f, std::sqrt(15.0f * length(path[waypoint_] - p))) : target_speed;
    const float desired_speed = std::min(target_speed, brake_speed);
    speed_ += std::clamp(desired_speed - speed_, -9.0f * kStep, 8.0f * kStep);
    const Vec3 ahead = path_ahead(path, waypoint_, p, 3.0f + speed_ * 0.32f) - p;
    if (length(ahead) > 0.05f) turn_sled(yaw_to(ahead), heading_, turn_rate_);
    float budget = speed_ * kStep;
    while (waypoint_ < path.size() && budget > 0) {
        Vec3 target = path[waypoint_];
        Vec3 delta{target[0] - p[0], 0, target[2] - p[2]};
        const float distance = length(delta);
        const float travel = std::min(distance, budget);
        if (distance > 0.0001f) {
            const float fraction = travel / distance;
            p += delta * fraction;
            course_y_ += (target[1] - course_y_) * fraction;
            budget -= travel;
            if (stage_ != Stage::Escape) chase_distance_ += travel;
        }
        if (travel >= distance) {
            ++waypoint_;
            if ((stage_ == Stage::GateClear && waypoint_ == bridge_entry_) ||
                (stage_ == Stage::Ravine && waypoint_ == chalet_entry_)) break;
            if (approach && waypoint_ == gate_stop_ + 1) {
                stage_ = Stage::GateHold;
                stage_time_ = 0;
                if (!gate_stopped_) speed_ = 0;
                break;
            }
        }
    }
    follow_ground(session, p);
    if (stage_ == Stage::GateClear && waypoint_ == bridge_entry_) {
        stage_ = Stage::BridgeCut;
        stage_time_ = 0;
        lock_.reset();
        return;
    }
    if (stage_ == Stage::Ravine && waypoint_ == chalet_entry_) {
        stage_ = Stage::ChaletInterior;
        stage_time_ = 0;
        reset_aim();
        lock_.reset();
        return;
    }
    if (!armor_ && stage_ == Stage::Chase && waypoint_ + 15 >= opening_end_) {
        armor_ = true;
        armor_points_ = 50;
    }
    if (stage_ == Stage::Chase && waypoint_ >= opening_end_) {
        stage_ = Stage::Pursuit;
        stage_time_ = 0;
        passed_opening_ = true;
    }
    // The sled clears the grate before its camera reaches the drain mouth.
    if (stage_ == Stage::Pursuit && p[0] >= kGratePosition[0] - 1.8f) grate_broken_ = true;
    // The cuts start where the script plays their camera. The staged positions remain for checkpoint starts
    // and, a little further on, as a backstop should a trigger be missed.
    if (stage_ == Stage::Pursuit && (script_ ? head_on_cut_ || p[0] >= 1000.0f : p[0] >= 963.5f)) {
        head_on_cut_ = false;
        stage_ = Stage::HeadOn;
        stage_time_ = 0;
        lock_.reset();
    }
    if (stage_ == Stage::ForestRun && (script_ ? gate_cut_ || p[0] >= 1545.0f : p[0] >= 1508.5f)) {
        gate_cut_ = false;
        stage_ = Stage::GateCut;
        stage_time_ = 0;
        lock_.reset();
    }
    if (waypoint_ < path.size()) return;
    if (stage_ == Stage::Escape) {
        stage_ = Stage::RoadCut;
        stage_time_ = 0;
        // Start the scripted roadside track where it meets the escape route.
        waypoint_ = 1;
        const auto& first = chase_path_[0];
        heading_ = yaw_to(chase_path_[1] - first);
        turn_rate_ = 0;
        course_y_ = first[1];
        heave_speed_ = 0;
        sled_up_ = kUp;
        follow_ground(session, first + kUp * Snowmobile::kRideHeight);
        lock_.reset();
    } else {
        stage_ = Stage::CaveJump;
        stage_time_ = 0;
        lock_.reset();
    }
}

void AlpineEscape::advance_bridge(DriveSession& session) {
    const float frame = stage_time_ * kSceneFps;
    follow_scene_sled(session, bridge_sled_.pose(frame), 0.70f);
    if (frame < bridge_sled_.end_frame()) return;
    const Vec3 position = session.player_position();
    GroundHit ground;
    course_y_ = position[1] - Snowmobile::kRideHeight;
    if (session.collision().ground_below(position + kUp, ground) &&
        std::abs(ground.point[1] - course_y_) < 2.0f) course_y_ = ground.point[1];
    heave_speed_ = 0;
    speed_ = 22.0f;
    waypoint_ = bridge_entry_;
    stage_ = Stage::Ravine;
    stage_time_ = 0;
    reset_aim();
    helicopter_attack_at_ = clock_ + 0.75f;
}

void AlpineEscape::follow_scene_sled(DriveSession& session, const Mat4& pose, float height_offset) {
    const Vec3 position{pose[12], pose[13] - height_offset, pose[14]};
    speed_ = std::min(34.0f, length(position - session.player_position()) / kStep);
    heading_ = yaw_to({pose[0], pose[1], pose[2]});
    turn_rate_ = 0;
    sled_up_ = {pose[4], pose[5], pose[6]};
    session.sled().set_scripted_pose(position, heading_, speed_, sled_up_);
}

void AlpineEscape::advance_chalet(DriveSession& session) {
    if (in_chalet()) {
        const float frame = std::min(stage_time_ * kChaletInteriorFps, kChaletExitFrame);
        Mat4 pose = chalet_interior_.pose(frame);
        // Join the independent tracks during the last part of the drop.
        // Their endpoints are a little over a metre apart.
        if (frame > kChaletExitFrame - 6.0f) {
            const float t = (frame - (kChaletExitFrame - 6.0f)) / 6.0f;
            const Mat4 end = chalet_interior_.pose(kChaletExitFrame);
            const Vec3& start = chalet_exit_sled_.positions.front().value;
            for (int axis = 0; axis < 3; ++axis)
                pose[12 + axis] += (start[axis] - end[12 + axis]) * t * t * (3.0f - 2.0f * t);
        }
        follow_scene_sled(session, pose, 0.48f);
        if (frame >= kChaletExitFrame) {
            stage_ = Stage::ChaletExit;
            stage_time_ = 0;
            lock_.reset();
        }
        return;
    }

    const float reverse_shot = kChaletReverseFrame / kSceneFps;
    const float frame = stage_time_ * kSceneFps;
    if (frame <= kChaletReverseFrame) {
        follow_scene_sled(session, chalet_exit_sled_.pose(frame), 0.48f);
        return;
    }

    // Accelerate from the landed pose along the adjoining road branch while
    // the reverse angle watches the pursuit.
    const float elapsed = stage_time_ - reverse_shot;
    const float t = std::clamp(elapsed / kChaletReverseSeconds, 0.0f, 1.0f);
    const float start = chase_distances_[chalet_runout_], end = chase_distances_[chalet_rejoin_];
    const float distance = start + (end - start) * t * t;
    const Vec3 position = sample_chase(distance);
    const Vec3 tangent = sample_chase(distance + 3.0f) - sample_chase(std::max(start, distance - 2.0f));
    turn_sled(yaw_to(tangent), heading_, turn_rate_);
    speed_ = 2.0f * t * (end - start) / kChaletReverseSeconds;
    course_y_ = position[1];
    follow_ground(session, {position[0], session.player_position()[1], position[2]});
    if (t < 1.0f) return;

    begin_chalet_chase(chalet_rejoin_);
}

void AlpineEscape::update_chalet(const DriveSession& session, std::vector<SoundEvent>& sounds) {
    const Vec3 sled = session.player_position();
    if (in_chalet()) {
        if (!chalet_door_broken()) {
            chalet_door_at_ = clock_;
            sounds.push_back({"SFX_WoodStruct2", kChaletDoor, 1.0f});
        }
        if (!chalet_spoke_ && length(sled - chalet_speech_.pos) < chalet_speech_.radius) {
            chalet_spoke_ = true;
            if (!script_) sounds.push_back({std::string(kSpeech[9]), {}, 1.0f, true});
        }
        if (!chalet_mix_started_ && length(sled - chalet_mix_.pos) < chalet_mix_.radius) {
            chalet_mix_started_ = true;
            if (!script_) sounds.push_back({std::string(kSpeech[7]), {}, 0.93f, true});
        }
    }
    if (stage_ == Stage::ChaletExit && !chalet_window_broken() && sled[0] > kChaletWindow[0]) {
        chalet_window_at_ = clock_;
        sounds.push_back({"SFX_GlassShatter2", kChaletWindow, 1.0f});
    }
    for (std::size_t i = 0; i < std::size(kChaletRails); ++i) {
        if ((i == 0 ? in_chalet() : stage_ == Stage::ChaletExit) && !chalet_rail_broken(i) &&
            sled[0] - sled[2] >= kChaletRails[i][0] - kChaletRails[i][2] - 0.8f) {
            chalet_rail_at_[i] = clock_;
            sounds.push_back({"SFX_WoodStruct1", kChaletRails[i], 0.85f});
        }
    }
    // AICharacterPedestrian::CheckVehicleThreat (0x129d80), for the player's sled and every live enemy sled:
    // a guest reacts when the vehicle is within 35 units and 5 of its height, the guest is inside the
    // vehicle's corridor (its half width, widening by up to 2.5 inside 15 units ahead), no farther than
    // speed x 1.1 + 2.5, and either within 45 degrees ahead of it or inside half that reach. An enemy sled is
    // given the player's half width; its own was not read.
    const auto threatens = [&](const Vec3& at, const Vec3& forward, float speed, const ChaletGuest& guest) {
        const Vec3 right = unit(cross(kUp, forward));
        const Vec3 offset = guest.position - at;
        const float distance = length(offset);
        if (std::abs(offset[1]) > 5.0f || distance > 35.0f) return false;
        const float ahead = dot(forward, offset);
        const float corridor = kSledTriggerHalf[0] +
            (std::abs(ahead) < 15.0f ? std::min((15.0f - std::abs(ahead)) * 0.175f, 2.5f) : 0.0f);
        if (std::abs(dot(right, offset)) > corridor && speed > 1.0f) return false;
        const float reach = speed * 1.1f + 2.5f;
        if (distance > reach) return false;
        return (ahead > 0 && ahead > 0.707f * distance) || distance < reach * 0.5f;
    };
    for (auto& guest : chalet_guests_) {
        if (guest.reacted_at >= 0) continue;
        if (threatens(sled, session.player_forward(), std::abs(speed_), guest)) guest.reacted_at = clock_;
        for (const Guard& g : guards_)
            if (guest.reacted_at < 0 && g.sled && g.active && g.health > 0 &&
                threatens(g.position, direction(g.yaw, 0), std::abs(g.drive_speed), guest))
                guest.reacted_at = clock_;
    }
}

// A noise the guests can hear (noise records at 0x32b768, range test 0x140218): heard when the distance
// squared less 1 is within the kind's range squared, 625 for kind 2 and 1225 for kind 3. That kind 2 is
// gunfire and kind 3 an explosion, and that a shot's noise is at the gun, are inferred.
void AlpineEscape::startle_guests(const Vec3& source, float range_squared) {
    for (auto& guest : chalet_guests_) {
        const Vec3 offset = guest.position - source;
        if (guest.reacted_at < 0 && dot(offset, offset) - 1.0f <= range_squared) guest.reacted_at = clock_;
    }
}

void AlpineEscape::guard_puppet(std::size_t guard, const Vec3& position, float yaw) {
    if (guard >= guards_.size() || guards_[guard].sled || guards_[guard].health <= 0) return;
    Guard& g = guards_[guard];
    g.puppet = true;
    g.position = {position[0], g.position[1], position[2]};
    g.yaw = yaw;
}

// One Fire event of a soldier's clip (EFireWeapon, AI branch 0x14d214): an accuracy roll and 10 points.
// The original has no line-of-sight test before the animation; that a shot through a wall does no harm
// here is the port's.
void AlpineEscape::guard_shot(std::size_t guard, const DriveSession& session) {
    if (guard >= guards_.size() || guards_[guard].health <= 0) return;
    const Guard& g = guards_[guard];
    puppet_shots_.push_back(g.position);
    if (exterior()) return;
    if (!visible(session, aim_point(g))) return;
    const float distance = length(session.player_position() - g.position);
    // A single-seat sled's rider rolls with his own record (AICharacterEnemySnow shares the soldiers' branch).
    puppet_damage_ += g.sled ? soldier_shot(g.riders[0].accuracy, g.riders[0].damage_modifier, distance)
                             : soldier_shot(g, distance);
}

void AlpineEscape::rider_puppet(std::size_t guard) {
    if (guard < guards_.size() && guards_[guard].sled) guards_[guard].puppet = true;
}

void AlpineEscape::begin_chalet_chase(std::size_t route_point) {
    stage_ = Stage::ChaletChase;
    stage_time_ = 0;
    waypoint_ = route_point + 1;
    chase_distance_ = chase_distances_[route_point];
    speed_ = 19.0f;
    yaw_ = std::numbers::pi_v<float>;
    pitch_ = 0;
    helicopter_attack_at_ = clock_ + 1.2f;
}

AlpineEscape::SceneActor* AlpineEscape::scene_actor(int element) {
    const auto it = std::ranges::find(scene_actors_, element, &SceneActor::element);
    return it == scene_actors_.end() ? nullptr : &*it;
}

int AlpineEscape::spline_index(std::string_view name) const {
    const auto it = std::ranges::find(spline_names_, name);
    return it == spline_names_.end() ? -1 : int(it - spline_names_.begin());
}

// The script's spline vehicles, stepped the way RPathHandle::Update (0x1b14b8) steps a path: the throttle
// eases towards the wanted one, path time advances by 30 units a second times the throttle, a path that
// runs out hands over to the next one or holds its last pose. Position and orientation are the path's
// keys; nothing is snapped to the ground.
float AlpineEscape::tick_scene_actors(const DriveSession& session, std::vector<SoundEvent>& sounds) {
    float damage = 0;
    const Vec3 player = session.player_position();
    for (SceneActor& actor : scene_actors_) {
        if (!actor.active) continue;
        const Vec3 before{actor.pose[12], actor.pose[13], actor.pose[14]};
        if (actor.goal) {
            // Free flight to a point (navigate 2). The original flies a physical helicopter there; here it
            // glides at a speed that is the port's and keeps the attitude it had.
            const Vec3 gap = *actor.goal - before;
            const float step = std::min(length(gap), 20.0f * kStep);
            const Vec3 at = step > 1e-4f ? before + unit(gap) * step : before;
            actor.pose[12] = at[0], actor.pose[13] = at[1], actor.pose[14] = at[2];
        } else if (actor.spline >= 0 && splines_[std::size_t(actor.spline)]) {
            if (actor.delay > 0) --actor.delay;
            else actor.throttle += std::clamp(actor.desired - actor.throttle, -actor.accel, actor.accel);
            actor.time += kStep * kSceneFps * actor.throttle;
            float duration = splines_[std::size_t(actor.spline)]->end_frame();
            if (actor.time > duration) {
                if (actor.next >= 0 && actor.next != actor.spline && splines_[std::size_t(actor.next)]) {
                    actor.time -= duration;
                    actor.spline = actor.next;
                    duration = splines_[std::size_t(actor.spline)]->end_frame();
                }
                actor.time = std::min(actor.time, duration);
            }
            actor.pose = splines_[std::size_t(actor.spline)]->pose(actor.time);
        }
        const Vec3 at{actor.pose[12], actor.pose[13], actor.pose[14]};
        const Vec3 nose = unit(Vec3{actor.pose[0], 0, actor.pose[2]});
        if (script_ && !actor.wrecked) {
            // Several of the script's triggers are there for these vehicles to cross.
            ScriptToucher body;
            body.pos = at;
            body.velocity = (at - before) * (1.0f / kStep);
            body.forward = nose;
            body.right = unit(cross(kUp, nose));
            body.up = kUp;
            // Sizes are the port's: a helicopter is offered as little more than its centre, so it reaches
            // its triggers about when the original's does.
            body.radius = actor.helicopter ? 1.0f : 3.0f;
            body.half = actor.helicopter ? Vec3{1.0f, 1.0f, 1.0f} : Vec3{1.4f, 1.2f, 3.2f};
            script_->touch(body, ScriptRuntime::kToucherAi, *this);
        }
        // The gate helicopter has no "never sleeps" flag: it is put to sleep 220 units from the player.
        if (actor.element == 48 && length(at - player) > 220.0f) actor.active = false;
        actor.cooldown = std::max(0.0f, actor.cooldown - kStep);
        if (!actor.helicopter || actor.rockets == 0 || actor.cooldown > 0) continue;
        // AIHelicopter's rocket test 0x138b88: the aim point within about 32.5 degrees of the nose, both
        // flattened, and at least half a second between rockets. The port lets one go regardless once the
        // order is 4 seconds old, so a scene never hangs on the helicopter's heading.
        const Vec3 to_aim = actor.aim - at;
        const Vec3 flat = unit(Vec3{to_aim[0], 0, to_aim[2]});
        if (dot(flat, nose) <= 0.8434f && clock_ - actor.ordered_at < 4.0f) continue;
        const Vec3 muzzle = at - kUp * 0.55f;
        // The rocket's speed is taken as 55 a second, a value seen in the weapon code but not tied to it.
        rockets_.push_back({muzzle, actor.aim, clock_, clock_ + length(actor.aim - muzzle) / 55.0f});
        sounds.push_back({"SFX_RocketFire", muzzle, 1.0f});
        actor.cooldown = std::max(0.5f, actor.rate);
        if (actor.rockets > 0) --actor.rockets;
    }
    for (std::size_t i = 0; i < rockets_.size();) {
        if (clock_ < rockets_[i].lands_at) {
            ++i;
            continue;
        }
        const Vec3 impact = rockets_[i].to;
        rockets_.erase(rockets_.begin() + std::ptrdiff_t(i));
        if (length(impact - kGateCenter) < 4.0f && !gate_destroyed_ && !gate_stopped_) {
            gate_destroyed_ = true;
            explode(kGateCenter, 1.0f, 6.6f, "SFX_sno_LrgExp", session, sounds);
            if (script_) script_->call_stage(16, *this);
            continue;
        }
        // The blast triggers at the rockets' aim points spawn the snow bursts. What a rocket does to the
        // sled was not read; the port's helicopter round did 4 points inside 3.2 units and that is kept.
        explode(impact, 0.72f, 6.6f, "SFX_sno_MedExp", session, sounds);
        if (script_) script_->blast(impact, kBlastTriggerRadius, *this);
        if (length(impact - player) < 3.2f) damage += 4.0f;
    }
    return damage;
}

void AlpineEscape::update_helicopter() {
    if (script_ && std::ranges::any_of(scene_actors_, [](const SceneActor& a) { return a.helicopter && a.active; })) {
        // With the script running, the helicopter on screen is the script's own: element 29 from the bridge
        // on, element 48 at the gate before that.
        const SceneActor* shown = nullptr;
        for (const SceneActor& actor : scene_actors_)
            if (actor.helicopter && actor.active && (!shown || actor.element == 29)) shown = &actor;
        helicopter_ = shown->pose;
        return;
    }
    if (stage_ == Stage::BridgeCut) {
        const float frame = stage_time_ * kSceneFps;
        helicopter_ = frame <= bridge_heli_.end_frame() ? bridge_heli_.pose(frame)
                                                       : ravine_heli_.pose(frame - bridge_heli_.end_frame());
    } else if (stage_ == Stage::Ravine) {
        helicopter_ = ravine_heli_.pose(bridge_sled_.end_frame() - bridge_heli_.end_frame() + stage_time_ * kSceneFps);
    } else if (in_chalet() || stage_ == Stage::ChaletExit) {
        helicopter_ = chalet_heli_.pose(stage_ == Stage::ChaletExit ? stage_time_ * kSceneFps : 0.0f);
    } else if (chalet_chase()) {
        helicopter_ = post_chalet_heli_.pose(stage_time_ * kSceneFps);
    } else if (stage_ == Stage::CaveJump || trail_end()) {
        helicopter_ = cave_heli_.pose(stage_time_ * kSceneFps);
    } else {
        helicopter_.reset();
    }
}

std::optional<Vec3> AlpineEscape::bridge_rocket() const {
    const float frame = stage_time_ * kSceneFps;
    if (stage_ != Stage::BridgeCut || frame < kBridgeFireFrame || frame >= kBridgeBlastFrame) return std::nullopt;
    const Mat4 firing_pose = bridge_heli_.pose(kBridgeFireFrame);
    const Vec3 muzzle{firing_pose[12], firing_pose[13] - 0.45f, firing_pose[14]};
    return muzzle + (kBridgeCenter - muzzle) * ((frame - kBridgeFireFrame) / (kBridgeBlastFrame - kBridgeFireFrame));
}

std::optional<Vec3> AlpineEscape::helicopter_round() const {
    if (!rockets_.empty()) {
        const Rocket& r = rockets_.front();
        return r.from + (r.to - r.from) * std::clamp((clock_ - r.fired_at) / std::max(r.lands_at - r.fired_at, 1e-3f), 0.0f, 1.0f);
    }
    if (!strafe_) return std::nullopt;
    const float progress = std::clamp((clock_ - strafe_->starts_at) / kStrafeTravel, 0.0f, 1.0f);
    return strafe_->muzzle + (strafe_->impact - strafe_->muzzle) * progress;
}

float AlpineEscape::tick_helicopter_attack(const DriveSession& session, std::vector<SoundEvent>& sounds) {
    // With the script running the helicopter fires only the rockets the script orders (tick_scene_actors).
    if (script_) {
        strafe_.reset();
        return tick_scene_actors(session, sounds);
    }
    if ((!pursuing_helicopter() && !chalet_chase()) || !helicopter_) {
        strafe_.reset();
        return 0.0f;
    }
    const Vec3 sled = session.player_position();
    if (strafe_ && clock_ >= strafe_->starts_at + kStrafeTravel) {
        const Vec3 impact = strafe_->impact;
        strafe_.reset();
        blasts_.push_back({impact, 0.23f});
        return length(impact - sled) < 3.2f ? 4.0f : 0.0f;
    }
    if (clock_ < helicopter_attack_at_ || strafe_) return 0.0f;

    const Mat4& aircraft = *helicopter_;
    const Vec3 muzzle{aircraft[12], aircraft[13] - 0.55f, aircraft[14]};
    if (length(muzzle - sled) > 78.0f) return 0.0f;
    const Vec3 forward = session.player_forward();
    Vec3 impact = sled + forward * (session.player_speed() * kStrafeTravel) - kUp * 0.25f;
    SegmentHit hit;
    if (session.collision().segment_hit(muzzle, impact, hit)) impact = hit.point;
    strafe_ = Strafe{muzzle, impact, clock_};
    helicopter_attack_at_ = clock_ + 2.25f;
    sounds.push_back({"SFX_sno_HmntmachFire", muzzle, 0.82f});
    return 0.0f;
}

void AlpineEscape::follow_ground(DriveSession& session, Vec3 position) {
    const Vec3 forward = direction(heading_, 0);
    const Vec3 right = cross(kUp, forward);
    // Sample beneath the two front skis and the rear track. Use the course
    // elevation to reject overhead decks and ground on another elevation.
    const bool ravine = pursuing_helicopter() || chalet_chase();
    const float drop_limit = ravine ? 6.0f : 1.65f;
    const auto contact = [&](const Vec3& offset, GroundHit& hit) {
        return session.collision().ground_below({position[0] + offset[0], course_y_ + 1.5f,
                                                  position[2] + offset[2]}, hit) &&
               course_y_ - hit.point[1] < drop_limit && hit.normal[1] > 0.52f;
    };
    GroundHit left, right_ski, rear, center;
    float height = course_y_;
    Vec3 normal = kUp;
    if (contact(forward * 1.05f - right * 0.8f, left) &&
        contact(forward * 1.05f + right * 0.8f, right_ski) && contact(forward * -1.25f, rear)) {
        const Vec3 axle = (left.point + right_ski.point) * 0.5f;
        normal = unit(cross(axle - rear.point, right_ski.point - left.point));
        height = (axle[1] * 1.25f + rear.point[1] * 1.05f) / 2.3f;
    } else if (contact({}, center)) {
        height = center.point[1];
        normal = center.normal;
    }
    sled_up_ = unit(sled_up_ * 0.80f + normal * 0.20f);
    // A damped vertical response filters individual terrain triangles while
    // keeping the skis from sinking through a rising surface.
    const float target = std::min(height + Snowmobile::kRideHeight, position[1] + 0.16f);
    const float suspension = ravine ? 345.0f : 260.0f;
    heave_speed_ += ((target - position[1]) * suspension - 26.0f * heave_speed_) * kStep;
    heave_speed_ = std::clamp(heave_speed_, ravine ? -17.0f : -9.0f, 9.0f);
    position[1] += heave_speed_ * kStep;
    if (position[1] < target - 0.045f) {
        position[1] = target - 0.045f;
        heave_speed_ = std::max(0.0f, heave_speed_);
    }
    session.sled().set_scripted_pose(position, heading_, speed_, sled_up_);
}

void AlpineEscape::update_camera(const DriveSession& session) {
    const Vec3 pos = session.player_position();
    camera_.up = kUp;
    camera_.fovy = 0.88f;
    camera_.znear = 0.06f;
    if (timer_cut()) {
        const float t = script_ ? std::clamp((script_->timer_seconds(3) - 1.0f) / 5.0f, 0.0f, 1.0f)
            : std::clamp((departure_ - kTimerCutStart) / (kTimerZero - kTimerCutStart), 0.0f, 1.0f);
        camera_.eye = bomb_camera_.empty() ? kBombPosition + Vec3{0.5f, 0.12f, 0.8f}
            : bomb_camera_.front() + (bomb_camera_.back() - bomb_camera_.front()) * (t * 0.42f);
        camera_.target = kBombPosition + Vec3{0, 0.015f, 0};
        camera_.fovy = 0.46f;
        camera_.znear = 0.025f;
        return;
    }
    if (garage_blast_cut()) {
        const Vec3 forward = session.player_forward();
        camera_.eye = pos + Vec3{0, 4.4f, 0} + forward * 3.3f;
        camera_.target = pos * 0.16f + kGarageBlast * 0.84f;
        return;
    }
    if (stage_ == Stage::CaveJump || trail_end()) {
        const Mat4 pose = cave_camera_.pose(stage_time_ * kSceneFps);
        camera_.eye = {pose[12], pose[13], pose[14]};
        camera_.target = camera_.eye + Vec3{pose[0], pose[1], pose[2]};
        camera_.up = {pose[4], pose[5], pose[6]};
        return;
    }
    if (stage_ == Stage::ChaletExit) {
        const float frame = stage_time_ * kSceneFps;
        const Mat4 pose = frame <= kChaletReverseFrame ? chalet_exit_camera_.pose(frame)
            : chalet_reverse_camera_.pose(frame - kChaletReverseFrame);
        camera_.eye = {pose[12], pose[13], pose[14]};
        camera_.target = camera_.eye + Vec3{pose[0], pose[1], pose[2]};
        camera_.up = {pose[4], pose[5], pose[6]};
        return;
    }
    if (road_scene()) {
        // EPlayCameraSpline twice: path_CollisionCamera1 at once and path_CollisionCamera2 with a latency
        // of 504 ticks (8.4 s, the first path's whole length), held until EEndCameraAnim.
        const int first = spline_index("path_CollisionCamera1"), second = spline_index("path_CollisionCamera2");
        if (first >= 0 && second >= 0 && splines_[std::size_t(first)] && splines_[std::size_t(second)]) {
            const float frame = stage_time_ * kSceneFps, cut = 504.0f / 60.0f * kSceneFps;
            const Mat4 pose = frame < cut ? splines_[std::size_t(first)]->pose(frame)
                                          : splines_[std::size_t(second)]->pose(frame - cut);
            camera_.eye = {pose[12], pose[13], pose[14]};
            camera_.target = camera_.eye + Vec3{pose[0], pose[1], pose[2]};
            camera_.up = {pose[4], pose[5], pose[6]};
            return;
        }
    }
    if (stage_ == Stage::BridgeCut) {
        const float frame = stage_time_ * kSceneFps;
        if (frame <= bridge_camera_.end_frame()) {
            const Mat4 pose = bridge_camera_.pose(frame);
            camera_.eye = {pose[12], pose[13], pose[14]};
            camera_.target = camera_.eye + Vec3{pose[0], pose[1], pose[2]};
            camera_.up = {pose[4], pose[5], pose[6]};
        } else {
            // After the exterior cut the camera comes back down with the sled.
            const Vec3 forward = session.player_forward();
            camera_.eye = pos + kUp * 2.05f - forward * 4.75f;
            camera_.target = pos + forward * 1.65f + kUp * 0.45f;
            camera_.up = unit(kUp + sled_up_);
        }
        return;
    }
    if (exterior()) {
        const Vec3 rt = cross(kUp, session.player_forward());
        camera_.eye = pos + rt * 7.5f + kUp * 4.0f + session.player_forward() * 3.0f;
        camera_.target = pos;
        if (stage_ == Stage::GateCut && !gate_camera_.empty()) {
            const float t = std::clamp(stage_time_ / kGateCutSeconds, 0.0f, 1.0f);
            camera_.eye = gate_camera_.front() + (gate_camera_.back() - gate_camera_.front()) * t;
            camera_.target = kGateCenter - Vec3{3, 0, 0};
        } else if (stage_ == Stage::HeadOn) {
            const Vec3 forward = session.player_forward();
            camera_.eye = pos - rt * 4.4f + kUp * 1.9f - forward * 3.0f;
            const Guard& opponent = guards_[oncoming_rider_];
            if (stage_time_ >= 1.45f && opponent.active) {
                camera_.eye = opponent.position - rt * 3.1f + kUp * 1.1f - forward * 3.8f;
                camera_.target = aim_point(opponent);
            } else if (!head_on_camera_.empty()) {
                camera_.target = pos + kUp * 0.65f + unit(head_on_camera_.back() - head_on_camera_.front()) * 1.2f;
            }
        }
        return;
    }
    camera_.up = unit(kUp * 0.70f + sled_up_ * 0.30f);
    camera_.eye = pos + camera_.up * 1.53f - session.player_forward() * 1.093f;
    camera_.target = camera_.eye + direction(heading_ + yaw_, pitch_);
}

bool AlpineEscape::visible(const DriveSession& session, const Vec3& target) const {
    const float from_door = dot(camera_.eye - kGarageDoor, kDoorOut);
    const float past_door = dot(target - kGarageDoor, kDoorOut);
    if (stage_ == Stage::Garage && from_door < 0 && past_door > 0) {
        // The track collision does not include the animated leaf or both
        // stone jambs. Limit garage shots to the visible door opening.
        const Vec3 at_door = camera_.eye + (target - camera_.eye) * (-from_door / (past_door - from_door));
        // Only the main shutter's own bay is tested. Soldiers also come through the side shutters, and a
        // line crossing this wall plane well to one side is left to the track collision.
        const float aside = std::abs(dot(at_door - kGarageDoor, kDoorRight));
        if (script_ ? aside <= 2.6f && at_door[1] > 10.65f + door_lift_
                    : aside > 2.0f || at_door[1] > 10.65f + door_lift_) return false;
    }
    SegmentHit hit;
    return !session.collision().segment_hit(camera_.eye, target, hit) || hit.t > 0.985f;
}

Vec3 AlpineEscape::sample_chase(float distance) const {
    distance = std::clamp(distance, 0.0f, chase_distances_.back());
    const auto it = std::ranges::upper_bound(chase_distances_, distance);
    const std::size_t i = std::clamp<std::size_t>(it - chase_distances_.begin(), 1, chase_path_.size() - 1);
    const float span = std::max(0.01f, chase_distances_[i] - chase_distances_[i - 1]);
    return chase_path_[i - 1] + (chase_path_[i] - chase_path_[i - 1]) * ((distance - chase_distances_[i - 1]) / span);
}

void AlpineEscape::place_sled(Guard& guard, const DriveSession& session, float distance, float lane,
                              bool oncoming, bool was_active) {
    distance = std::clamp(distance, 0.0f, chase_distances_.back());
    const Vec3 delta = sample_chase(distance + 4.0f) - sample_chase(distance - 4.0f);
    const Vec3 forward = unit(Vec3{delta[0], 0, delta[2]});
    guard.position = sample_chase(distance) + cross(kUp, forward) * lane;
    GroundHit ground;
    if (session.collision().ground_below(guard.position + kUp * 1.6f, ground) &&
        std::abs(ground.point[1] - guard.position[1]) <= 2.4f)
        guard.position[1] = ground.point[1];
    const float target = yaw_to(forward * (oncoming ? -1.0f : 1.0f));
    if (was_active) turn_sled(target, guard.yaw, guard.turn_rate);
    else {
        guard.yaw = target;
        guard.turn_rate = 0;
    }
}

void AlpineEscape::damage_guard(Guard& guard, float damage, const Vec3& impulse,
                               std::vector<SoundEvent>& sounds) {
    if (guard.health <= 0) return;
    guard.health = std::max(0.0f, guard.health - damage);
    if (guard.health > 0) return;

    guard.fall_velocity = impulse;
    const Vec3 forward = direction(guard.yaw, 0);
    if (guard.sled && guard.element >= 0) {
        // AICharacterEnemySnow's death (0x11f9a8): the body keeps the sled's facing and is thrown with a
        // quarter of the sled's velocity, up to 1 sideways and 6 up when the rider was shot, or the sled's
        // whole velocity, up to 2.5 sideways and 10 up when the sled was destroyed under him.
        const bool shot = std::ranges::any_of(guard.riders, [](const Guard::Rider& r) {
            return r.type != 0 && r.type != 15 && r.health <= 0; });
        const auto roll = [&] {
            soldier_random_ = soldier_random_ * 1664525u + 1013904223u;
            return float(soldier_random_ >> 8) / 8388608.0f - 1.0f;
        };
        const Vec3 velocity = forward * guard.drive_speed, right = cross(kUp, forward);
        guard.blown_off = !shot;
        guard.died_at = clock_;
        guard.body = guard.position;
        guard.body_yaw = guard.yaw;
        guard.body_velocity = shot ? velocity * 0.25f + right * roll() + kUp * 6.0f
                                   : velocity + right * (2.5f * roll()) + kUp * 10.0f;
    }
    if (!guard.sled) {
        // A soldier on foot dies in a canned animation where he stands (PlayZoneInjuryAnim 0x11d9f0); the
        // renderer picks it from the zone last hit, or the blast.
        guard.died_at = clock_;
        guard.landed = true;
        if (lock_ && &guards_[*lock_] == &guard) lock_.reset();
        sounds.push_back({"SFX_HDeath1", guard.position, 0.85f});
        return;
    }
    if (guard.sled) {
        guard.sled_wreck = guard.position;
        guard.sled_drift = 10.0f;
        guard.fall_velocity += forward * 6.0f;
    }
    guard.position += kUp * (guard.sled ? 1.20f : 0.88f);
    guard.fall_spin = std::copysign(1.0f, dot(impulse, forward)) *
                      (guard.sled ? 5.2f : 4.6f);
    if (lock_ && &guards_[*lock_] == &guard) lock_.reset();
    sounds.push_back({guard.sled ? "SFX_sno_Med1" : "SFX_HDeath1", guard.position, 0.85f});
}

void AlpineEscape::advance_fall(Guard& guard, const DriveSession& session) {
    if (guard.sled && guard.sled_drift > 0.0f) {
        const Vec3 advance = direction(guard.yaw, 0) * (guard.sled_drift * kStep);
        const Vec3 next = guard.sled_wreck + advance;
        GroundHit ground;
        if (session.collision().ground_below(next + kUp * 0.65f, ground) &&
            std::abs(ground.point[1] - guard.sled_wreck[1]) < 0.68f)
            guard.sled_wreck = ground.point;
        guard.sled_drift = std::max(0.0f, guard.sled_drift - 12.0f * kStep);
        guard.sled_roll = 0.68f * (1.0f - guard.sled_drift / 10.0f);
    }
    if (guard.sled && guard.element >= 0 && guard.died_at >= 0 && !guard.two_seat) {
        // The thrown rider: gravity 13, horizontal drag 0.5 a second, and a bounce that keeps a quarter of
        // the horizontal speed and 0.3 of the vertical. The height the body comes to rest at is the port's.
        guard.body_velocity[1] -= 13.0f * kStep;
        guard.body_velocity[0] *= 1.0f - 0.5f * kStep;
        guard.body_velocity[2] *= 1.0f - 0.5f * kStep;
        guard.body = guard.body + guard.body_velocity * kStep;
        GroundHit ground;
        if (guard.body_velocity[1] < 0 && session.collision().ground_below(guard.body + kUp * 1.0f, ground) &&
            guard.body[1] <= ground.point[1] + kBodyRest) {
            guard.body[1] = ground.point[1] + kBodyRest;
            guard.body_velocity = {guard.body_velocity[0] * 0.25f, guard.body_velocity[1] * -0.3f,
                                   guard.body_velocity[2] * 0.25f};
            if (guard.body_velocity[1] < 0.6f) guard.body_velocity = {};
        }
    }
    if (guard.landed) return;
    guard.fall_velocity[1] -= 9.8f * kStep;
    guard.fall_angle += guard.fall_spin * kStep;
    const float laid_out = std::copysign(1.48f, guard.fall_spin);
    const Vec3 next = guard.position + guard.fall_velocity * kStep;
    SegmentHit wall;
    if (session.collision().segment_hit(guard.position, next, wall)) {
        guard.position = wall.point + wall.normal * 0.09f;
        guard.fall_velocity = (guard.fall_velocity - wall.normal * dot(guard.fall_velocity, wall.normal)) * 0.40f;
    } else {
        guard.position = next;
    }
    const float floor_offset = 0.21f + 0.59f * std::max(0.0f, std::cos(guard.fall_angle));
    GroundHit ground;
    if (guard.fall_velocity[1] <= 0 &&
        session.collision().ground_below(guard.position + kUp * 0.35f, ground) &&
        guard.position[1] <= ground.point[1] + floor_offset) {
        guard.position[1] = ground.point[1] + floor_offset;
        guard.fall_velocity = {guard.fall_velocity[0] * 0.93f, 0, guard.fall_velocity[2] * 0.93f};
        guard.fall_angle = laid_out + (guard.fall_angle - laid_out) * 0.91f;
        guard.fall_spin *= 0.77f;
        guard.landed = length(guard.fall_velocity) < 0.10f && std::abs(guard.fall_angle - laid_out) < 0.06f;
    }
}

AlpineEscape::Barrel* AlpineEscape::barrel_hit(const Vec3& origin, const Vec3& direction, float& nearest) {
    Barrel* target = nullptr;
    for (auto& barrel : barrels_) {
        if (barrel.destroyed) continue;
        const Vec3 offset = barrel.center - origin;
        const float along = dot(offset, direction);
        const Vec3 lateral = offset - direction * along;
        const float radius_squared = kBarrelRadius * kBarrelRadius - dot(lateral, lateral);
        if (along <= 0 || radius_squared <= 0) continue;
        const float distance = std::max(0.0f, along - std::sqrt(radius_squared));
        if (distance < nearest) {
            nearest = distance;
            target = &barrel;
        }
    }
    return target;
}

void AlpineEscape::explode(const Vec3& center, float scale, float radius, std::string_view sound,
                           const DriveSession& session, std::vector<SoundEvent>& sounds) {
    blasts_.push_back({center, scale});
    startle_guests(center, 1225.0f);
    if (!sound.empty()) sounds.push_back({std::string(sound), center, 1.0f});
    for (Guard& guard : guards_) {
        const Vec3 offset = aim_point(guard) - center;
        const float distance = length(offset);
        if (!guard.active || guard.health <= 0 || distance >= radius) continue;
        SegmentHit obstruction;
        if (session.collision().segment_hit(center, aim_point(guard), obstruction) && obstruction.t < 0.98f) continue;
        const float force = 1.0f - distance / radius;
        if (!guard.sled) guard.blown_off = true, guard.hurt_at = clock_, guard.hit_zone = 0;
        damage_guard(guard, 84.0f * force, unit(offset) * (2.5f + 7.0f * force) + kUp * 2.0f, sounds);
    }
    for (auto& barrel : barrels_) {
        if (barrel.destroyed || length(center - barrel.center) > std::min(3.0f * scale, radius)) continue;
        SegmentHit obstruction;
        if (!session.collision().segment_hit(center, barrel.center, obstruction) || obstruction.t > 0.98f)
            detonate(barrel, session, sounds);
    }
}

void AlpineEscape::detonate(Barrel& barrel, const DriveSession& session, std::vector<SoundEvent>& sounds) {
    barrel.destroyed = true;
    if (length(kHillToken - barrel.center) < 6.8f) token_revealed_ = true;
    explode(barrel.center, 0.72f, 6.6f, "SFX_sno_MedExp", session, sounds);
    // The player's explosions fire the script's blast triggers. The reach is the port's.
    if (script_) script_->blast(barrel.center, kBlastTriggerRadius, *this);
}

float AlpineEscape::tick_guards(const DriveSession& session, std::vector<SoundEvent>& sounds) {
    float damage = puppet_damage_;
    puppet_damage_ = 0;
    // A burst's shots come two frames apart; one sound a tick is enough.
    if (!puppet_shots_.empty()) sounds.push_back({"SFX_par_hmachgun1", puppet_shots_.front(), 0.37f});
    puppet_shots_.clear();
    for (std::size_t i = 0; i < guards_.size(); ++i) {
        Guard& g = guards_[i];
        if (g.dormant) {
            g.active = false;
            continue;
        }
        if (g.health <= 0) {
            advance_fall(g, session);
            continue;
        }
        if (clock_ < g.appears_at) continue;
        if (g.sled && g.element >= 0 && g.active && script_) {
            // Enemy vehicles fire the script's AI-vehicle triggers (type 0x8), which is how the script
            // retires them: the first wave is killed when one of them reaches the drain grate.
            ScriptToucher sled;
            sled.pos = g.position;
            sled.forward = direction(g.yaw, 0);
            sled.velocity = sled.forward * 10.0f;
            sled.radius = kSledTriggerRadius;
            sled.right = unit(cross(kUp, sled.forward));
            sled.up = cross(sled.forward, sled.right);
            sled.half = kSledTriggerHalf;
            script_->touch(sled, ScriptRuntime::kToucherAi, *this);
            if (g.health <= 0) continue;
        }
        if (g.sled && g.element >= 0 && g.role != kRideChalet) {
            g.active = true;
            damage += drive_script_sled(g, session, sounds);
            continue;
        }
        if (g.sled) {
            const bool was_active = g.active;
            if (i == chalet_pursuer_) {
                g.active = stage_ == Stage::ChaletExit || chalet_chase();
                if (stage_ == Stage::ChaletExit) {
                    const Mat4 pose = chalet_pursuer_path_.pose(stage_time_ * kSceneFps);
                    g.position = {pose[12], pose[13] - 0.7f, pose[14]};
                    g.yaw = yaw_to({pose[0], pose[1], pose[2]});
                    g.turn_rate = 0;
                } else if (chalet_chase()) {
                    const float lane = g.lane + 0.65f * std::cos(stage_time_ * 1.3f);
                    place_sled(g, session, chase_distance_ + g.lead, lane, false, was_active);
                    if (clock_ >= g.fire_at && visible(session, aim_point(g))) {
                        g.fire_at = clock_ + 0.95f;
                        sounds.push_back({"SFX_sno_HmntmachFire", g.position, 0.56f});
                        damage += 1.1f;
                    }
                }
                continue;
            }
            const bool oncoming = i == oncoming_rider_;
            // A script sled rides from the moment the script wakes it until the script or the player kills it.
            // The forest pair leave on routes of their own in the original and are killed by triggers out
            // there (251, 252). They ride the player's trail here, so they are retired when the forest ends.
            if (g.element >= 0 && g.forest && stage_ != Stage::ForestRun && stage_ != Stage::HeadOn &&
                stage_ != Stage::Pursuit) {
                g.dormant = true;
                g.active = false;
                continue;
            }
            g.active = g.element >= 0 ? true
                : oncoming ? stage_ == Stage::HeadOn
                : g.forest ? stage_ == Stage::ForestRun && session.player_position()[0] > 1215.0f
                : stage_ == Stage::Pursuit && !grate_broken_;
            if (!g.active) continue;
            if (oncoming) {
                // A separate opposing line keeps the two sleds clear when they pass.
                const float gap = 36.0f - 16.0f * stage_time_;
                place_sled(g, session, chase_distance_ + gap,
                           g.lane - 2.8f * std::clamp(stage_time_ - 0.9f, 0.0f, 1.0f), true, was_active);
            } else {
                const float wave = stage_time_ * 0.7f + float(i) * 1.9f;
                const float lead = g.lead + std::sin(wave) * (g.forest ? 9.0f : 13.0f);
                place_sled(g, session, chase_distance_ + lead, g.lane + std::cos(wave) * 1.3f, false, was_active);
                const float distance = length(session.player_position() - g.position);
                if (clock_ >= g.fire_at && distance < 38.0f && visible(session, aim_point(g))) {
                    g.fire_at = clock_ + 1.45f;
                    sounds.push_back({"SFX_par_hmachgun1", g.position, 0.43f});
                    damage += g.forest ? 0.55f : distance < 16.0f ? 1.6f : 0.6f;
                }
            }
            continue;
        }
        const Vec3 to_bond = session.player_position() - g.position;
        const float distance = length(to_bond);
        g.active = distance < 95.0f;
        if (!g.active) continue;
        if (g.puppet) {
            GroundHit under;
            if (session.collision().ground_below(g.position + kUp * 0.8f, under) &&
                std::abs(under.point[1] - g.position[1]) < 1.8f) g.position[1] = under.point[1];
            continue;
        }
        if (distance > 0.0001f) g.yaw = yaw_to(to_bond);
        Vec3 travel = g.destination - g.position;
        travel[1] = 0;
        const float remaining = length(travel);
        g.step_distance = std::min(remaining, 2.4f * kStep);
        if (g.step_distance > 0.0001f) {
            g.position += unit(travel) * g.step_distance;
            g.yaw = yaw_to(travel);
        }
        GroundHit ground;
        if (session.collision().ground_below(g.position + kUp * 0.8f, ground) &&
            std::abs(ground.point[1] - g.position[1]) < 1.8f) g.position[1] = ground.point[1];
        if (g.element >= 0) {
            // AICharacterEnemyGround (state chooser 0x11bbf0): in range and allowed to fire, it starts a fire
            // animation every 60 ticks.
            if (clock_ >= g.fire_at && !g.hold_fire && distance < g.range && !exterior() &&
                visible(session, aim_point(g))) {
                g.fire_at = clock_ + kSoldierFireInterval;
                g.fired_at = clock_;
                sounds.push_back({"SFX_par_hmachgun1", g.position, 0.37f});
                damage += soldier_shot(g, distance);
            }
        } else if (clock_ >= g.fire_at && distance < 48.0f && !exterior() && visible(session, aim_point(g))) {
            g.fire_at = clock_ + 1.2f;
            g.fired_at = clock_;
            sounds.push_back({"SFX_par_hmachgun1", g.position, 0.37f});
            damage += gate_waiting() ? 0.95f : distance < 24.0f ? 2.2f : 0.75f;
        }
    }
    return damage;
}

void AlpineEscape::tick_gun(const PadState& pad, const DriveSession& session, std::vector<SoundEvent>& sounds) {
    const bool manual = pad.held(kPadL1);
    const float aim_rate = manual ? 0.65f : 1.0f;
    const float stick_yaw = pad_stick_axis(pad.lx) + pad_stick_axis(pad.rx);
    const float stick_pitch = pad_stick_axis(pad.ly) + pad_stick_axis(pad.ry);
    const float delta_yaw = (std::clamp(stick_yaw, -1.0f, 1.0f) * 1.8f * kStep - pad.mouse.yaw) * aim_rate;
    const float delta_pitch = (-std::clamp(stick_pitch, -1.0f, 1.0f) * 1.55f * kStep + pad.mouse.pitch) * aim_rate;
    yaw_ = wrap(yaw_ + delta_yaw);
    pitch_ = std::clamp(pitch_ + delta_pitch, -0.63f, 0.72f);
    const Vec3 raw_aim = direction(heading_ + yaw_, pitch_);
    auto score = [&](const Guard& g) {
        const Vec3 delta = aim_point(g) - camera_.eye;
        const float distance = length(delta);
        if (!g.active || g.health <= 0 || distance < 0.01f || distance > kAimRange) return -1.0f;
        return dot(delta * (1.0f / distance), raw_aim);
    };
    if (grenade_selected_ || manual || (lock_ && (score(guards_[*lock_]) < kReleaseDot ||
                             !visible(session, aim_point(guards_[*lock_]))))) lock_.reset();
    if (!grenade_selected_ && !manual && !lock_) {
        float best = kAcquireDot;
        for (std::size_t i = 0; i < guards_.size(); ++i) {
            const float alignment = score(guards_[i]);
            if (alignment <= best || !visible(session, aim_point(guards_[i]))) continue;
            best = alignment;
            lock_ = i;
        }
    }

    update_camera(session);
    if (manual) camera_.fovy *= 0.76f;
    Vec3 firing = raw_aim;
    if (lock_) firing = unit(aim_point(guards_[*lock_]) - camera_.eye);
    // The sight slides off the screen centre onto the target and back; the view stays where the player aims.
    sight_offset_ = sight_offset_ + (firing - raw_aim - sight_offset_) * 0.3f;
    sight_ = camera_.eye + unit(raw_aim + sight_offset_) * 20.0f;
    if (!pad.held(kPadR1) || clock_ < next_shot_) return;
    startle_guests(camera_.eye, 625.0f);
    if (grenade_selected_) {
        if (grenade_.life > 0) return;
        next_shot_ = clock_ + 0.55f;
        if (grenade_ammo_ == 0) {
            sounds.push_back({"SFX_DryFire", camera_.eye, 0.5f});
            return;
        }
        --grenade_ammo_;
        ++shots_fired_;
        grenade_ = {.pos=camera_.eye + firing * 1.25f, .vel=firing * 36.0f + kUp * 1.7f, .life=2.0f};
        sounds.push_back({"SFX_grenadefire", camera_.eye, 0.85f});
        return;
    }
    next_shot_ = clock_ + 0.083f;
    if (ammo_ == 0) {
        sounds.push_back({"SFX_DryFire", camera_.eye, 0.5f});
        return;
    }
    --ammo_;
    ++shots_fired_;
    shot_seconds_ = 0.055f;
    sounds.push_back({"SFX_sno_snomachFire", camera_.eye, 0.85f});
    shot_end_ = camera_.eye + firing * kAimRange;
    SegmentHit hit;
    if (session.collision().segment_hit(camera_.eye, shot_end_, hit)) shot_end_ = hit.point;
    if (stage_ == Stage::Garage && door_lift_ < 2.0f) return;
    // Shots fire the script's shot triggers (the gate control, the grate). The segment runs a little past
    // the impact so a trigger box that sits on a solid surface is still crossed.
    if (script_) script_->shoot(camera_.eye, shot_end_ + firing * 0.5f, ScriptRuntime::kShotPlayer, *this);
    // Resolve direct hits in manual aim too. Select the closest visible hit
    // along the ray before the background impact.
    float nearest = length(shot_end_ - camera_.eye) + 0.10f;
    Guard* victim = nullptr;
    int victim_rider = -1;   // a rider of `victim`, or -1 for the soldier or the sled itself
    bool head = false;
    int foot_zone = 0;
    // The closest approach of the shot to an upright capsule: distance along the shot, and height up it.
    const auto capsule = [&](const Vec3& base, float height, float radius, float& along, float& up) {
        const Vec3 feet = base - camera_.eye;
        const float fy = firing[1];
        const float denom = 1.0f - fy * fy;
        const float df = dot(feet, firing);
        up = denom > 1e-4f ? std::clamp((df * fy - feet[1]) / denom, 0.0f, height) : 0.0f;
        const Vec3 point = feet + kUp * up;
        along = dot(point, firing);
        return length(point - firing * along) < radius;
    };
    for (Guard& g : guards_) {
        if (!g.active || g.health <= 0) continue;
        float along = 0, up = 0;
        bool struck = false;
        int rider = -1;
        bool rider_head = false;
        if (g.sled) {
            const Vec3 offset = aim_point(g) - camera_.eye;
            along = dot(offset, firing);
            struck = length(offset - firing * along) < 0.75f;
            // A shot that crosses a rider goes to the rider, even when the sled is nearer
            // (RayShell::ConsiderVictim 0x19a548). A rider is an upright capsule of radius 0.35; where it
            // sits and its seated height are the port's. The top of it is the head zone.
            const Vec3 back = direction(g.yaw, 0) * -0.8f;
            for (int r = 0; r < g.rider_count; ++r) {
                const Guard::Rider& crew = g.riders[std::size_t(r)];
                if (crew.health <= 0) continue;
                float rider_along = 0;
                const Vec3 seat = g.position + kUp * kRiderSeat + (crew.type == 15 ? back : Vec3{});
                if (!capsule(seat, kRiderHeight, 0.35f, rider_along, up) || rider_along <= 0) continue;
                if (rider >= 0 && rider_along >= along) continue;
                struck = true;
                rider = r;
                along = rider_along;
                rider_head = up > kRiderHeight - kRiderHead;
            }
        } else {
            // A standing figure: the closest approach of the shot to the line from shins to head.
            struck = capsule(g.position + kUp * 0.25f, 1.45f, 0.42f, along, up);
        }
        if (struck && along > 0 && along < nearest && visible(session, aim_point(g))) {
            nearest = along;
            victim = &g;
            victim_rider = rider;
            head = rider_head;
            if (!g.sled) {
                // The body zone hit, from how far up the figure the shot passed and on which side of it.
                // Where the zones divide is the port's.
                const Vec3 point = camera_.eye + firing * along - g.position;
                const bool left = dot(point, cross(kUp, direction(g.yaw, 0))) < 0;
                foot_zone = up > 1.15f ? 1 : up > 0.80f ? (left ? 3 : 2) : up > 0.50f ? 5 : left ? 7 : 6;
            }
        }
    }
    const float guard_distance = nearest;
    if (Barrel* barrel = barrel_hit(camera_.eye, firing, nearest);
        barrel && visible(session, camera_.eye + firing * nearest)) {
        shot_end_ = camera_.eye + firing * nearest;
        detonate(*barrel, session, sounds);
    } else if (victim) {
        ++weapon_hits_;
        shot_end_ = camera_.eye + firing * guard_distance;
        const Vec3 impulse = firing * 2.5f + kUp * 0.85f;
        if (victim_rider < 0 && !victim->sled) {
            // A soldier on foot: the head zone's damage is multiplied by 1000 (GetZoneHitPointScale
            // 0x11d9b0), and every hit that leaves him standing starts an injury animation.
            victim->hit_zone = foot_zone;
            victim->hurt_at = clock_;
            victim->blown_off = false;
            damage_guard(*victim, foot_zone == 1 ? 12000.0f : 12.0f, impulse, sounds);
        } else if (victim_rider < 0) {
            damage_guard(*victim, 12.0f, impulse, sounds);
        } else {
            // Human::ApplyDamage (0x17f6c0): the head zone takes six times the damage. A hit restarts the
            // rider's injury animation, which the renderer does not play yet.
            Guard::Rider& crew = victim->riders[std::size_t(victim_rider)];
            crew.health -= 12.0f * (head ? 6.0f : 1.0f);
            crew.hurt_at = clock_;
            if (crew.health <= 0) {
                // The rear gunner's death only silences the turret. Losing its rider or driver disables
                // the sled: in the original it coasts to a stop; here it goes through the sled's own
                // wreck sequence, and the script sees it dead.
                if (crew.type != 15) damage_guard(*victim, victim->health, impulse, sounds);
                else sounds.push_back({"SFX_HDeath1", victim->position, 0.85f});
            }
        }
    }
}

void AlpineEscape::update_grenade(const DriveSession& session, std::vector<SoundEvent>& sounds) {
    if (grenade_.life <= 0) return;
    grenade_.life -= kStep;
    grenade_.vel[1] -= 9.8f * kStep;
    const Vec3 previous = grenade_.pos;
    const Vec3 destination = previous + grenade_.vel * kStep;
    SegmentHit hit;
    const bool impact = session.collision().segment_hit(previous, destination, hit);
    const Vec3 travel = destination - previous;
    if (script_) script_->shoot(previous, destination, ScriptRuntime::kShotPlayer, *this);
    float distance = length(impact ? hit.point - previous : travel);
    if (Barrel* barrel = barrel_hit(previous, unit(travel), distance)) {
        grenade_.pos = previous + unit(travel) * distance;
        grenade_.life = 0;
        detonate(*barrel, session, sounds);
        return;
    }
    grenade_.pos = impact ? hit.point : destination;
    const float gate_plane = kGateCenter[0] - 0.7f;
    if (stage_ == Stage::GateHold && !gate_destroyed_ && previous[0] < gate_plane && destination[0] >= gate_plane &&
        std::abs(grenade_.pos[2] - kGateCenter[2]) < 5.7f && std::abs(grenade_.pos[1] - kGateCenter[1]) < 2.7f) {
        gate_destroyed_ = true;
        grenade_.life = 0;
        explode(kGateCenter, 1.0f, 6.6f, "SFX_sno_LrgExp", session, sounds);
        // The door's own event list calls stage 16 when it is destroyed (Castle_Door_Left el#4).
        if (script_) script_->call_stage(16, *this);
    } else if (impact || grenade_.life <= 0) {
        grenade_.life = 0;
        explode(grenade_.pos + kUp * 0.1f, 0.6f, 4.5f, "SFX_sno_SmallExp", session, sounds);
        if (script_) script_->blast(grenade_.pos, kBlastTriggerRadius, *this);
    }
}

float AlpineEscape::tick(const PadState& pad, DriveSession& session, std::vector<SoundEvent>& sounds) {
    const bool starting = clock_ == 0;
    const Stage previous_stage = stage_;
    clock_ += kStep;
    stage_time_ += kStep;
    shot_seconds_ = std::max(0.0f, shot_seconds_ - kStep);
    const bool door_was_closed = door_lift_ == 0;
    const bool exit_was_closed = exit_door_lift_ == 0;
    const bool grate_was_intact = !grate_broken_;
    blasts_.clear();
    token_notice_ = std::max(0.0f, token_notice_ - kStep);
    if (script_) {
        script_sounds_ = &sounds;
        if (starting) script_->start(*this);
        const Vec3 forward = session.player_forward();
        ScriptToucher sled;
        sled.pos = session.player_position();
        sled.velocity = forward * speed_;
        player_velocity_ = sled.velocity;
        sled.radius = kSledTriggerRadius;
        sled.forward = forward;
        sled.right = unit(cross(kUp, forward));
        sled.up = cross(sled.forward, sled.right);
        sled.half = kSledTriggerHalf;
        script_->touch(sled, ScriptRuntime::kToucherPlayer, *this);
        script_->tick(kStep, *this);
        // The drain grate is a pair of fire-once triggers: shot (123: 20000 points, and the sled passes
        // unharmed) or driven into (124: EDamagePlayer 800). Either way trigger 123 ends up disabled.
        if (!script_->triggers()[kGrateShotTrigger].enabled()) grate_broken_ = true;
    }
    advance_driver(session);
    update_helicopter();
    update_chalet(session, sounds);
    if (stage_ == Stage::BridgeCut && stage_time_ * kSceneFps >= kBridgeFireFrame &&
        (stage_time_ - kStep) * kSceneFps < kBridgeFireFrame) {
        if (const auto rocket = bridge_rocket()) sounds.push_back({"SFX_RocketFire", *rocket, 1.0f});
    }
    if (stage_ == Stage::BridgeCut && !bridge_destroyed() && stage_time_ * kSceneFps >= kBridgeBlastFrame) {
        bridge_destroyed_at_ = clock_;
        explode(kBridgeCenter, 4.1f, 13.0f, "SFX_sno_HugeExp", session, sounds);
    }
    if (!script_ && stage_ == Stage::Escape && exit_door_lift_ >= 3.2f && departure_ < kDepartureCutEnd) {
        const bool had_timer_cut = timer_cut();
        const int digit = timer_digit();
        departure_ += kStep;
        if (timer_cut() && (!had_timer_cut || digit != timer_digit()))
            sounds.push_back({"SFX_sno_timerbeep", kBombPosition, 0.92f});
        if (garage_blast_cut() && !garage_destroyed()) {
            garage_detonated_at_ = clock_;
            explode(kGarageBlast, 4.6f, 12.0f, "SFX_sno_HugeExp", session, sounds);
        }
    }
    // The script's explosion sound is the detonation, and the only blast heard. Leaving the compound is a
    // backstop.
    if (script_ && !garage_destroyed() && (script_garage_blast_ || (stage_ != Stage::Garage && stage_ != Stage::Escape))) {
        garage_detonated_at_ = clock_;
        explode(kGarageBlast, 4.6f, 12.0f, "", session, sounds);
    }
    const Vec3 token_delta = session.player_position() - kHillToken;
    if (token_visible() && std::abs(token_delta[1]) < 3.0f && std::hypot(token_delta[0], token_delta[2]) < 3.4f) {
        token_collected_ = true;
        token_notice_ = 2.4f;
        sounds.push_back({std::string(kSpeech[5]), {}, 1.0f, true});
    }
    if (stage_ == Stage::ForestRun && !collected_grenades_ && session.player_position()[0] >= 1430.0f) {
        collected_grenades_ = true;
        grenade_ammo_ = 21;
        sounds.push_back({"SFX_PowerupWeap", session.player_position(), 0.85f});
    }
    if (starting)
        if (!script_) sounds.push_back({std::string(kSpeech[0]), {}, 1.0f, true});
    if (door_was_closed && door_lift_ > 0)
        sounds.push_back({"SFX_sno_garagedoor", kGarageDoor, 0.85f});
    if (grate_was_intact && grate_broken_)
        sounds.push_back({"SFX_MetalGate1", kGratePosition, 1.0f});
    if (script_ && exit_was_closed && exit_door_lift_ > 0)
        sounds.push_back({"SFX_sno_garagedoor", kExitDoor, 0.85f});
    if (previous_stage != stage_) {
        // With the script, speech and cutscene audio come from its EStreamEvent lines instead.
        if (stage_ == Stage::CaveJump) {
            sounds.push_back({std::string(kSpeech[8]), {}, 0.93f, true});
        } else if (!script_) {
            if (stage_ == Stage::Escape) {
                sounds.push_back({"SFX_sno_garagedoor", kExitDoor, 0.85f});
                sounds.push_back({std::string(kSpeech[1]), {}, 1.0f, true});
            } else if (stage_ == Stage::Chase) {
                sounds.push_back({std::string(kSpeech[2]), {}, 1.0f, true});
            } else if (stage_ == Stage::HeadOn) {
                sounds.push_back({std::string(kSpeech[3]), {}, 0.88f, true});
            } else if (stage_ == Stage::GateCut) {
                sounds.push_back({std::string(kSpeech[4]), {}, 0.93f, true});
            } else if (stage_ == Stage::BridgeCut) {
                sounds.push_back({std::string(kSpeech[6]), {}, 0.93f, true});
            }
        }
    }
    update_camera(session);
    if (pursuing_helicopter() && !ravine_armor_collected_ &&
        length(session.player_position() - kRavineArmor) < 2.2f) {
        ravine_armor_collected_ = true;
        armor_points_ = 50.0f;
        sounds.push_back({"SFX_pickuparmor", kRavineArmor, 0.85f});
    }
    const float guard_damage = tick_guards(session, sounds);
    float damage = guard_damage + tick_helicopter_attack(session, sounds);
    if (immune_) damage = 0;
    damage += script_damage_;
    script_damage_ = 0;
    if (exterior()) update_camera(session);
    took_damage_ = damage > 0;
    const float absorbed = std::min(armor_points_, damage);
    armor_points_ -= absorbed;
    const bool switch_down = pad.held(kPadR2) || pad.held(kPadTriangle);
    if (!exterior()) {
        if (switch_down && !switch_was_down_ && (grenade_ammo_ > 0 || grenade_selected_))
            grenade_selected_ = !grenade_selected_;
        tick_gun(pad, session, sounds);
    }
    switch_was_down_ = switch_down;
    update_grenade(session, sounds);
    if (gate_waiting() && grenade_ammo_ == 0 && grenade_.life <= 0 && !gate_destroyed_) {
        grenade_ammo_ = 3;
        sounds.push_back({"SFX_PowerupWeap", session.player_position(), 0.85f});
    }
    // Shots, blasts and enemy vehicles fire script events for the rest of the tick too, so the sink for
    // their sounds stays set until here.
    script_sounds_ = nullptr;
    return damage - absorbed;
}

}  // namespace nf::driving

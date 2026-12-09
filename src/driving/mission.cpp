#include "driving/mission.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>

#include "driving/scene_path.hpp"
#include "driving/track_model.hpp"

namespace nf::driving {
namespace {

constexpr float kDt = 1.0f / 60.0f;
constexpr float kVanquishTimeLimit = 300.0f;
constexpr int kVanquishMissileLoad = 30;
constexpr int kVanquishSmokeObjective = 293;
constexpr int kVanquishExtractionTrigger = 261;
constexpr int kVanquishMarketTraffic = 278;
constexpr int kVanquishEndTraffic = 319;
constexpr float kQSmokeDuration = 4.0f;
// Rules 11–20 and 62 test the SMOKED property on these AIEl slots.
constexpr int kVanquishSmokeTargets[] = {0, 30, 5, 6, 23, 27, 28, 29, 31, 8};

struct VanquishActorCue {
    int element;
    int slot;
    AiRole role;
    bool visible = true;
};
// The MIS4 elements reference the numbered AIEl slots directly. Reuse the
// shipped placement, then bring each actor onstage at its route event.
constexpr VanquishActorCue kVanquishActorCues[] = {
    {237, 1, AiRole::Pursuer},
    {237, 12, AiRole::Pursuer},
    {264, 0, AiRole::Parked},
    {236, 1, AiRole::Pursuer, false},
    {236, 12, AiRole::Pursuer, false},
    {245, 12, AiRole::Pursuer, false},
    {238, 0, AiRole::Pursuer},
    {260, 10, AiRole::Pursuer},
    {232, 5, AiRole::Pursuer},
    {286, 5, AiRole::Parked},
    {286, 6, AiRole::Parked},
    {306, 0, AiRole::Pursuer, false},
    {297, 23, AiRole::Pursuer},
    {297, 27, AiRole::Pursuer},
    {233, 28, AiRole::Pursuer},
    {233, 29, AiRole::Pursuer},
    {234, 30, AiRole::Parked},
    {235, 30, AiRole::Pursuer},
    {255, 31, AiRole::Parked},
    {256, 31, AiRole::Pursuer},
    {254, 2, AiRole::Parked},
    {254, 32, AiRole::Parked},
    {309, 30, AiRole::Pursuer, false},
    {287, 8, AiRole::Parked},
    {305, 8, AiRole::Pursuer},
    {249, 7, AiRole::Parked},
    {251, 7, AiRole::Pursuer},
    {301, 22, AiRole::Parked},
    {302, 22, AiRole::Pursuer},
    {303, 24, AiRole::Parked},
    {304, 24, AiRole::Pursuer},
    {261, 7, AiRole::Pursuer, false},
    {261, 8, AiRole::Pursuer, false},
    {261, 22, AiRole::Pursuer, false},
    {261, 24, AiRole::Pursuer, false},
};

// The bridge handoff and extraction sequence activate these authored actors.
constexpr int kVanquishDeferredActors[] = {9, 11, 13, 14, 15, 16, 17, 18, 19, 20};

WeaponSpec player_weapon_spec(DrivingLevel& level, std::string_view car) {
    WeaponSpec spec = WeaponSpec::load(level.vehicle_attributes(car));
    // The stock Vanquish equips these in the mission, rather than in its pvehicle attributes.
    if (level.desc().viv == "MIS4" && car == level.desc().player_car) {
        spec.missiles = true;
        spec.machine_guns = true;
        spec.simultaneous = 2;  // paired launches in the stock sequence
    }
    if (level.desc().viv == "MIS11" && car == level.desc().player_car)
        spec.remote_torpedoes = spec.torpedoes;
    if (level.desc().viv == "MIS13A" && car == level.desc().player_car)
        spec.simultaneous = 1;
    return spec;
}

std::string lower_of(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

bool contains(const std::string& s, const char* sub) { return s.find(sub) != std::string::npos; }

// World attribute file per archive (sim/attrib/world/*.atr).
std::string world_atr_for(std::string_view viv) {
    if (viv == "MIS01") return "paris";
    if (viv == "MIS3") return "snow1a";
    if (viv == "MIS4" || viv == "RACE") return "snow2a";
    if (viv == "MIS11") return "underwater";
    return "jungle";  // MIS13A/B/C
}

// Wheel-looking part test, same rule as DriveSession (small round mesh about the origin).
bool is_wheel_part(const SceneMesh& m, bool allow_offset = false) {
    Vec3 size{}, centre{};
    for (int a = 0; a < 3; ++a) size[a] = m.max[a] - m.min[a], centre[a] = (m.max[a] + m.min[a]) / 2;
    return (allow_offset || std::abs(centre[0]) < 0.1f) &&
           std::abs(centre[1]) < 0.1f && std::abs(centre[2]) < 0.1f &&
           size[1] > 0.4f && size[1] < 1.6f && std::abs(size[1] - size[2]) < 0.15f * size[1] &&
           size[0] > 0.1f && size[0] < 0.7f;
}

std::array<SceneMesh, 4> bind_car_wheels(const CarpFile& carp, std::span<const VehiclePart> parts) {
    std::array<SceneMesh, 4> wheels;
    const CarpEntry* table = carp.find("in", 0);
    if (!table) return wheels;
    const Bytes instances = carp.payload(*table);
    for (std::size_t i = 0; i < table->count && (i + 1) * 64 <= instances.size(); ++i) {
        const Bytes record = instances.subspan(i * 64, 64);
        if (load<std::uint16_t>(record, 30) != 0x6173) continue;
        const auto part = std::ranges::find(parts, load<std::uint16_t>(record, 28), &VehiclePart::id);
        if (part == parts.end() || !is_wheel_part(part->mesh, true)) continue;
        const float scale_x = load<float>(record, 0);
        const float centre_x = (part->mesh.min[0] + part->mesh.max[0]) * 0.5f;
        const float bind_x = load<float>(record, 48) + centre_x * scale_x;
        const float bind_z = load<float>(record, 56);
        if (std::abs(scale_x) < 0.5f || std::abs(bind_x) < 0.3f || std::abs(bind_z) < 0.5f) continue;
        SceneMesh& wheel = wheels[std::size_t((bind_z > 0 ? 0 : 2) + (bind_x > 0 ? 1 : 0))];
        if (!wheel.batches.empty()) continue;
        // Rear wheels on several cars already include their lateral offset.
        // Recenter at the animated hub and keep the stock right-side reflection.
        wheel = part->mesh;
        for (MeshBatch& batch : wheel.batches) {
            for (MeshVertex& vertex : batch.vertices) vertex.pos[0] = (vertex.pos[0] - centre_x) * scale_x;
            if (scale_x < 0)
                for (std::size_t j = 0; j + 2 < batch.indices.size(); j += 3)
                    std::swap(batch.indices[j + 1], batch.indices[j + 2]);
        }
    }
    return wheels;
}

float yaw_between(const Vec3& from, const Vec3& to) {
    return std::atan2(to[0] - from[0], to[2] - from[2]);
}

Mat4 translation(const Vec3& t) { return {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, t[0], t[1], t[2], 1}; }
Mat4 rot_y(float a) {
    const float c = std::cos(a), s = std::sin(a);
    return {c, 0, -s, 0, 0, 1, 0, 0, s, 0, c, 0, 0, 0, 0, 1};
}

struct CarContact {
    Vec3 outward;
    float depth;
};

std::optional<CarContact> car_contact(const Vehicle& first, const Vehicle& second) {
    const RigidBody& a = first.body();
    const RigidBody& b = second.body();
    const Vec3 delta = a.position() - b.position();
    if (std::abs(delta[1]) > a.half_extents()[1] + b.half_extents()[1] + 0.25f ||
        dot(delta, delta) > 36.0f) return std::nullopt;
    auto road_plane = [](const Vec3& f) { return vnormalized({f[0], 0, f[2]}); };
    const Vec3 a_front = road_plane(a.axes().forward), b_front = road_plane(b.axes().forward);
    const Vec3 a_right{a_front[2], 0, -a_front[0]}, b_right{b_front[2], 0, -b_front[0]};
    CarContact best{{}, 1e30f};
    for (const Vec3& axis : {a_right, a_front, b_right, b_front}) {
        const float separation = dot(delta, axis);
        const float radius = std::abs(dot(a_right, axis)) * a.half_extents()[0] +
                             std::abs(dot(a_front, axis)) * a.half_extents()[2] +
                             std::abs(dot(b_right, axis)) * b.half_extents()[0] +
                             std::abs(dot(b_front, axis)) * b.half_extents()[2];
        const float depth = radius - std::abs(separation);
        if (depth <= 0.0f) return std::nullopt;
        if (depth < best.depth) best = {axis * (separation < 0 ? -1.0f : 1.0f), depth};
    }
    return best;
}

}  // namespace

Mission::Mission(DrivingLevel& level, const std::string& car, bool alpine_gunner, DrivingCheckpoint checkpoint,
                 int difficulty)
    : level_(level),
      data_(MissionData::load(level.carp())),
      road_(data_.route.empty() ? RoadNetwork::build(data_.road) : RoadNetwork::build_route(data_.route)),
      session_(level, car.empty() ? player_car_for(level.desc().viv, data_) : car),
      player_weapons_(player_weapon_spec(level, session_.car()), 150.0f) {
    if (level.desc().viv == "MIS13A") {
        constexpr std::array scales{0.30f, 0.45f, 0.60f};
        enemy_rocket_damage_scale_ = scales[std::clamp(difficulty, 0, 2)];
    }
    if (alpine_gunner && level.desc().viv == "MIS3" && session_.car() == "supersnow") {
        alpine_ = std::make_unique<AlpineEscape>(session_, level.carp(), data_, level.render_extras(), checkpoint, difficulty);
        spawn_ai(true);
        hud_.objective = alpine_->objective();
        return;
    }
    if ((level.desc().viv == "MIS13B" || level.desc().viv == "MIS13C") && session_.car() == level.desc().player_car) {
        spawn_ai();
        load_island_finale(difficulty);
        return;
    }
    const bool vanquish_chase = level.desc().viv == "MIS4";
    const bool island_truck = level.desc().viv == "MIS13A" && session_.car() == level.desc().player_car;
    if (island_truck) {
        // The startup event is at the beach. The earliest routable road
        // records can otherwise start the player partway up the jungle road.
        const auto start = std::ranges::find(data_.triggers, 29, &Trigger::element);
        if (start != data_.triggers.end())
            session_.place_at_start(start->pos, std::atan2(start->forward[0], start->forward[2]));
        island_safe_position_ = session_.player_position();
        island_safe_yaw_ = yaw_between({}, session_.player_forward());
    }
    if (vanquish_chase) {
        // Start on the opening straight on the road side of its barricades.
        constexpr std::size_t uphill = 23, downhill = 22;
        if (data_.route.size() > uphill) {
            const Vec3& from = data_.route[uphill];
            const Vec3& to = data_.route[downhill];
            session_.place_at_start(from + (to - from) * 0.45f, yaw_between(from, to));
        }
        vanquish_last_ground_ = session_.player_position();
        vanquish_last_yaw_ = yaw_between({}, session_.player_forward());
        const int missiles = player_weapons_.ammo(SecondaryKind::Missiles);
        if (player_weapons_.spec().missiles)
            player_weapons_.add_ammo(SecondaryKind::Missiles, kVanquishMissileLoad - missiles);
        hud_.time_remaining = kVanquishTimeLimit;
        load_vanquish_finale();
        if (session_.car() == level_.desc().player_car) load_vanquish_bridge();
    }
    // Ambient traffic budget (world/*.atr MAX_TRAFFIC: 20 in Paris, 0 elsewhere).
    try {
        const Attributes w =
            Attributes::parse_flat(level_.read_text("data\\sim\\attrib\\world\\" + world_atr_for(level.desc().viv) + ".atr"));
        max_traffic_ = w.get_int("MAX_TRAFFIC", 0);
    } catch (const std::exception&) {
        max_traffic_ = 0;
    }
    // Civilian traffic pool: archive pvehicles with a model but no weapons/special markers,
    // excluding the mission roster (AIEl) and the player car.
    std::vector<std::string> roster;
    for (const AiSpawn& s : data_.ai) roster.push_back(lower_of(s.car));
    for (const BigEntry& e : level_.archive().entries()) {
        const std::string& p = e.path;
        if (p.find("\\pvehicle\\") == std::string::npos || p.size() < 5 || p.compare(p.size() - 4, 4, ".atr") != 0)
            continue;
        std::string stem = p.substr(p.rfind('\\') + 1);
        stem = stem.substr(0, stem.size() - 4);
        if (stem == "default" || lower_of(stem) == lower_of(session_.car())) continue;
        if (std::find(roster.begin(), roster.end(), lower_of(stem)) != roster.end()) continue;
        if (level_.desc().viv == "MIS01" && contains(lower_of(stem), "heli")) continue;
        try {
            const Attributes a = level_.vehicle_attributes(stem);
            const WeaponSpec w = WeaponSpec::load(a);
            if (w.machine_guns || w.missiles || w.rockets || w.torpedoes || w.cannons) continue;
            if (a.get_int("IS_SUB", 0) || a.get_int("IS_FLYING", 0) || a.get_int("IS_HELICOPTER", 0) ||
                a.get_int("IS_BOAT", 0))
                continue;
            if (!level_.has_file("data\\car\\model\\" + stem + ".crp")) continue;
            traffic_cars_.push_back(stem);
        } catch (const std::exception&) {
        }
    }

    spawn_ai();

    // Checkpoint spine: the road chain from the start node, split in quarters (last = finish).
    // Race missions lap it instead (3 laps [INFERENCE]).
    raced_ = level.desc().viv == std::string_view("RACE");
    laps_ = raced_ ? 3 : 1;
    player_node_ = road_.nearest(session_.player_position());
    // Route spine: the coherent walk (dead-end spurs refused via the graded lanes) with
    // `rs`-lane bridges spliced across index-order jumps. The spliced network is built in
    // walk order, so its spine is the identity; without splicing the spine is the raw walk.
    // Falls back to index order only when the walk finds nothing routable.
    {
        // Flyers (open air, no roads to chain): follow the data route in order
        // (nearest road node per route point), not the chained network order.
        if ((session_.kind() == PlayerKind::Fly || level_.vehicle_attributes(session_.car()).get_int("IS_FLYING", 0)) && !data_.route.empty()) {
            spine_.clear();
            std::vector<char> taken(road_.size(), 0);
            for (const Vec3& rp : data_.route) {
                float bd = 1e30f;
                int bi = -1;
                for (std::size_t j = 0; j < road_.size(); ++j) {
                    if (taken[j]) continue;
                    const Vec3 d = road_.node(j).pos - rp;
                    const float q = dot(d, d);
                    if (q < bd) { bd = q; bi = int(j); }
                }
                if (bi >= 0) { taken[std::size_t(bi)] = 1; spine_.push_back(bi); }
            }
        } else {
            std::vector<int> walk = road_.walk_from(player_node_, data_.road);
            RoadNetwork spliced = RoadNetwork::splice_jumps(road_, walk, data_.road);
            if (spliced.size() > walk.size()) {
                road_ = std::move(spliced);
                player_node_ = road_.nearest(session_.player_position());
                spine_.clear();
                for (std::size_t i = 0; i < road_.size(); ++i) spine_.push_back(int(i));
            } else {
                spine_ = walk;
            }
        }
    }
    if (spine_.size() < 6 && !road_.empty()) {
        spine_.clear();
        for (std::size_t i = 0; i < road_.size(); ++i) spine_.push_back(int(i));
    }
    {
        std::size_t head = 0;
        float bd = 1e30f;
        for (std::size_t k = 0; k < spine_.size(); ++k) {
            const Vec3 d = road_.node(std::size_t(spine_[k])).pos - session_.player_position();
            const float q = dot(d, d);
            if (q < bd) bd = q, head = k;
        }
        spine_.erase(spine_.begin(), spine_.begin() + long(head));
    }
    // Tail trim (circuit races only): drop trailing nodes that hang past unbridged void
    // jumps (index-order garbage like a waypoint inside a hill the route never visits).
    // The lap closes at the start line below, so nothing real is lost.
    if (raced_) {
        for (int t = 0; t < 20 && spine_.size() > 6; ++t) {
            const Vec3 a = road_.node(std::size_t(spine_[spine_.size() - 2])).pos;
            const Vec3 b = road_.node(std::size_t(spine_.back())).pos;
            if (length(b - a) < 80.0f) break;
            int voids = 0;
            for (int s = 1; s <= 10; ++s) {
                GroundHit gh;
                if (!session_.collision().ground_below(a + (b - a) * (float(s) / 10.0f), gh)) ++voids;
            }
            if (voids < 7) break;
            spine_.pop_back();
        }
    }
    // Lap closure (circuit races only): the `rn` coverage stops short of the start line,
    // so append it explicitly (the splice paves the closing straight with lane data).
    // Point-to-point missions must NOT loop back.
    if (raced_ && spine_.size() >= 6) spine_.push_back(spine_.front());
    // Checkpoint gates: mission trigger volumes along the spine, in route order (never
    // quarter marks — those clear by walk index near the start on looping routes).
    build_gates();

    // Start-line validation (the Paris rs#0 start faces into a start-line barrier): roll each
    // of the first walk nodes forward with gas and keep the first from which the car actually
    // drives away. Data-driven, no hardcoded coords.
    if (session_.kind() == PlayerKind::Car && !vanquish_chase && !island_truck && !spine_.empty()) {
        PadState gas;
        gas.buttons |= kPadCross;
        for (std::size_t k = 0; k < spine_.size() && k < 40; ++k) {
            const Vec3 p = road_.node(std::size_t(spine_[k])).pos;
            const std::size_t nx = std::min(spine_.size() - 1, k + 1);
            Vec3 dir = road_.node(std::size_t(spine_[nx])).pos - p;
            dir[1] = 0;
            if (length(dir) < 0.5f) continue;
            session_.place_at_start(p, std::atan2(dir[0], dir[2]));
            const Vec3 p0 = session_.player_position();
            for (int t = 0; t < 90; ++t) session_.tick(gas);
            const Vec3 p1 = session_.player_position();
            GroundHit g1;
            const bool grounded =
                session_.collision().ground_below({p1[0], p1[1] + 3.0f, p1[2]}, g1);
            if (length(p1 - p0) > 12.0f && grounded && p1[1] > p0[1] - 30.0f) break;
        }
    }

    spawn_traffic();

    spawn_pickups();
    const std::string v(level.desc().viv);
    if (v == "MIS01") {
        if (checkpoint == DrivingCheckpoint::ParisChase || checkpoint == DrivingCheckpoint::ParisRoadblock ||
            checkpoint == DrivingCheckpoint::ParisQuays || checkpoint == DrivingCheckpoint::ParisFinalPursuit)
            start_paris_chase(checkpoint);
        else if (session_.car() == "vanquish") {
            const auto fleeing = std::ranges::find(ai_, ParisIntro::kFleeingCarSlot, &AiCar::roster_slot);
            const Vec3 front_wheel = fleeing == ai_.end() ? Vec3{0.91f, -0.51f, 1.47f}
                : fleeing->driver->vehicle().wheel_hub(1);
            paris_intro_ = std::make_unique<ParisIntro>(level_.carp(), data_, session_.collision(), front_wheel);
            objective_ = paris_intro_->objective();
        }
        else start_paris_chase();
    }
    else if (v == "MIS3") objective_ = "Outrun the pursuit! Reach the end of the ridge.";
    else if (v == "MIS4") {
        objective_ = "Rendezvous with Q at the extraction point";
        start_vanquish_checkpoint(checkpoint);
        // A fresh start in the mission's own car runs the mission's script; checkpoint starts keep the
        // hand-made cues, as the script's state at those points is not reconstructed.
        const bool fresh = checkpoint == DrivingCheckpoint::Garage || checkpoint == DrivingCheckpoint::VanquishStart;
        if (fresh && session_.car() == level_.desc().player_car) start_mission_script(difficulty);
    }
    else if (v == "MIS11") {
        objective_ = "Make it to the beach undetected";
        if (session_.car() == level_.desc().player_car && player_weapons_.spec().torpedoes) {
            constexpr int torpedo_load = 30;
            player_weapons_.add_ammo(SecondaryKind::Torpedoes,
                                     torpedo_load - player_weapons_.ammo(SecondaryKind::Torpedoes));
            constexpr auto remote = SecondaryKind::RemoteTorpedoes;
            player_weapons_.add_ammo(remote, 15 - player_weapons_.ammo(remote));
            load_descent_opening(checkpoint);
        }
    }
    else if (v == "MIS13A") {
        load_island_objectives();
        if (island_truck && player_weapons_.spec().missiles) {
            constexpr auto missiles = SecondaryKind::Missiles;
            player_weapons_.add_ammo(missiles, 20 - player_weapons_.ammo(missiles));
        }
    }
    else if (v == "MIS13B") objective_ = "Fly the river! Reach the island base.";
    else if (v == "MIS13C") objective_ = "Destroy the island base defences, then land!";
    else if (v == "RACE") objective_ = "Win the race! 3 laps.";
    else objective_ = "Reach the finish!";
    hud_.objective = objective_;
    hud_.secondary = player_weapons_.selected();
    hud_.secondary_ammo = player_weapons_.ammo(hud_.secondary);
    if (!vanquish_chase && v != "MIS01" && v != "MIS11" && v != "MIS13A") message("GO!", 3.0f);
}

Mission::~Mission() = default;

int Mission::route_ahead(const Vec3& p, int ahead, float speed) const {
    // Steering lookahead: index-forward distance pursuit. From the monotonic walk position,
    // take the first walk node at least Ld metres out. Index order (not proximity) rules, so
    // parallel zigzag arms can never hijack the target (the shuttle stall); distance (not
    // node count) sets the range, so it cannot flicker 10 m <-> 350 m either. Ld grows with
    // speed (a short lookahead overshoots into a back-and-forth shuttle at pace).
    // Nodes past 80 m need a clear line of sight (no steering through buildings);
    // the short rung is blind (tunnels, hairpins). Falls back to walk+1 (creep).
    (void)ahead;
    if (spine_.empty() || road_.empty() || player_walk_ < 0) return -1;
    const int from = std::min(int(spine_.size()) - 1, player_walk_);
    const Vec3 eye = {p[0], p[1] + 1.0f, p[2]};
    const int last = std::min(int(spine_.size()) - 1, from + 40);
    const float lds[3] = {30.0f + speed, 15.0f + speed * 0.5f, 7.0f};
    for (const float Ld : lds) {
        for (int k = from + 1; k <= last; ++k) {
            const Vec3 q = road_.node(std::size_t(spine_[std::size_t(k)])).pos;
            const float dist = length(q - p);
            if (dist > 100.0f) break;  // unbridged teleport jump, not a lookahead
            if (dist < Ld) continue;
            if (Ld > 10.0f) {
                SegmentHit h;
                if (session_.collision().segment_hit(eye, {q[0], q[1] + 1.0f, q[2]}, h)) break;
            }
            return spine_[std::size_t(k)];
        }
    }
    return spine_[std::size_t(std::min(int(spine_.size()) - 1, from + 1))];
}

int Mission::car_model(const std::string& car) {
    const auto it = model_of_.find(car);
    if (it != model_of_.end()) return it->second;

    try {
        const Attributes attrs = level_.vehicle_attributes(car);
        const std::string render = attrs.get_string("render_filename", car + ".crp");
        const std::string stem = render.substr(0, render.rfind('.'));
        // The model bytes must outlive the CarpFile: it holds a non-owning span, so a
        // temporary read_file() result would dangle (heap-use-after-free in load_elf).
        const std::vector<std::uint8_t> model = level_.read_file("data\\car\\model\\" + stem + ".crp");
        const CarpFile carp(model);
        const ElfImage elf = carp.load_elf();
        SshFile shapes = parse_ssh(level_.read_file("data\\car\\model\\" + stem + ".ssh"));
        CarModel m;
        m.shapes = std::move(shapes);
        const bool yard_sedan = alpine_ && car == "paris_hench";
        const bool vanquished = level_.desc().viv == "MIS4";
        const bool island_hench = level_.desc().viv == "MIS13A" && car == "jungle_hench";
        const bool island_heli = level_.desc().viv == "MIS13A" && car == "jungleheli";
        const bool bound_wheels = vanquished || level_.desc().viv == "MIS01" || island_hench;
        auto parts = build_vehicle_parts(carp, elf, yard_sedan || bound_wheels || island_heli,
                                         bound_wheels || island_heli);
        const bool subcopter = vanquished && car == "subcopter";
        if (subcopter || island_heli) {
            // The helicopter starts at part 2, and the bind table assembles the
            // tail, nacelles and rotor. Part 4 is the spinning rotor's blur mesh.
            constexpr int stationary_rotor[] = {3};
            m.body = build_bound_vehicle_body(carp, parts, 10, stationary_rotor);
        } else if (vanquished && car == "plane") {
            // The cargo aircraft's cockpit, tail and nacelles are separate bound parts.
            constexpr int detached_part[] = {9};
            m.body = build_bound_vehicle_body(carp, parts, 12, detached_part);
        } else if (car == "ultralight" || car == "ultralightbig") {
            const auto aircraft = build_vehicle_parts(carp, carp.load_elf(), true, true);
            m.body = build_bound_vehicle_body(carp, aircraft, car == "ultralight" ? 17 : 16);
        } else if (bound_wheels) {
            m.wheels = bind_car_wheels(carp, parts);
        }
        int wheels = 0;
        for (VehiclePart& p : parts) {
            if (p.id == 0 && m.body.batches.empty()) {
                m.body = p.mesh;
                for (int a = 0; a < 3; ++a) m.half[a] = (p.mesh.max[a] - p.mesh.min[a]) / 2;
            } else if (yard_sedan && p.id == 2) {
                m.body.batches.insert(m.body.batches.end(), p.mesh.batches.begin(), p.mesh.batches.end());
            } else if (yard_sedan && p.id == 3) {
                // The bind table instantiates the same wheel on both sides.
                for (auto& wheel : m.wheels) wheel = p.mesh;
                wheels = 4;
            } else if (!bound_wheels && wheels < 4 && is_wheel_part(p.mesh)) {
                m.wheels[std::size_t(wheels++)] = std::move(p.mesh);
            }
        }
        m.has_wheels = std::ranges::any_of(m.wheels, [](const SceneMesh& wheel) { return !wheel.batches.empty(); });
        if (m.body.batches.empty()) return -1;
        const int idx = static_cast<int>(models_.size());
        models_.push_back(std::move(m));
        model_of_[car] = idx;
        return idx;
    } catch (const std::exception&) {
        return -1;
    }
}

void Mission::spawn_ai(bool alpine_compound) {
    const bool vanquish = level_.desc().viv == "MIS4";
    const bool paris = level_.desc().viv == "MIS01";
    const bool island = level_.desc().viv == "MIS13A";
    const bool underwater = level_.desc().viv == "MIS11" &&
                            session_.car() == level_.desc().player_car && player_weapons_.spec().torpedoes;
    if (vanquish) {
        for (const Trigger& trigger : data_.triggers)
            if (trigger.radius > 0 &&
                (trigger.element == kVanquishSmokeObjective || trigger.element == kVanquishExtractionTrigger ||
                 trigger.element == kVanquishMarketTraffic || trigger.element == kVanquishEndTraffic ||
                 std::ranges::find(kVanquishActorCues, trigger.element, &VanquishActorCue::element) !=
                     std::end(kVanquishActorCues) ||
                 std::ranges::find(kVanquishRadioCues, trigger.element, &VanquishRadioCue::element) !=
                     std::end(kVanquishRadioCues)))
                vanquish_triggers_.push_back(trigger);
    }
    const PhysicsGlobals globals = PhysicsGlobals::load(
        Attributes::parse_flat(level_.read_text("data\\tuning\\physics\\rigid\\default.tun")),
        Attributes::parse_flat(level_.read_text("data\\tuning\\physics\\physical\\default.tun")));
    int n = 0;
    for (const AiSpawn& s : data_.ai) {
        if (!vanquish && !paris && !underwater && n >= 24) break;
        const std::string name = lower_of(s.car);
        if (name.empty() || name == lower_of(session_.car())) continue;
        if (underwater && name == "helimine") continue;  // instantiated from AISp by the mine controller
        if (alpine_compound && (name != "paris_hench" || length(s.pos - session_.player_position()) > 60.0f))
            continue;
        Attributes attrs;
        try {
            attrs = level_.vehicle_attributes(s.car);
        } catch (const std::exception&) {
            continue;
        }
        AiRole role = AiRole::Traffic;
        if (alpine_compound || contains(name, "static") || contains(name, "road_block") || contains(name, "helimine") ||
            contains(name, "fodbase"))
            role = AiRole::Parked;
        else if (contains(name, "heli") || contains(name, "copter") || contains(name, "plane") ||
                 contains(name, "ultralight"))
            role = AiRole::Heli;
        else if (contains(name, "hench") || contains(name, "police") || contains(name, "alpha_sub") ||
                 contains(name, "tank") || contains(name, "patrol"))
            role = AiRole::Pursuer;
        else if (contains(name, "bombvan") || contains(name, "paradis") || contains(name, "courier") ||
                 contains(name, "truck") || contains(name, "mini_sub"))
            role = AiRole::Fleeing;
        if (island && (s.roster_slot == 0 || s.roster_slot == 1)) role = AiRole::Parked;
        if (level_.desc().viv == std::string_view("RACE") && role == AiRole::Traffic)
            role = AiRole::Pursuer;  // unarmed rivals race the player (no fire without a fit)
        // Dynamics from the attribute markers (IS_SUB/IS_SNOWMOBILE run their own models).
        AiDynamics dyn = AiDynamics::Car;
        if (role == AiRole::Heli) dyn = AiDynamics::Heli;
        else if (attrs.get_int("IS_SUB", 0)) dyn = AiDynamics::Sub;
        else if (attrs.get_int("IS_SNOWMOBILE", 0)) dyn = AiDynamics::Sled;
        // Body box for the physics: from the model when available, else a 2x1.4x4.4 m box.
        const VehicleParams params = VehicleParams::load(attrs);
        Vec3 half{1.0f, 0.7f, 2.2f};
        const int model = car_model(s.car);
        if (model >= 0) half = models_[std::size_t(model)].half;
        WeaponSpec weapons = WeaponSpec::load(attrs);
        if (paris) {
            // The ground chase's cars pressure Bond without the generic heavy volleys.
            weapons.rockets = weapons.missiles = weapons.torpedoes = false;
        }
        const bool vanquish_sled = vanquish && dyn == AiDynamics::Sled;
        const bool finale_sled = s.roster_slot == 13 || s.roster_slot == 14 || s.roster_slot == 19;
        const bool vanquish_copter = vanquish && name == "subcopter";
        // Light harassment through the chase and a limited rocket volley at the airstrip.
        if (vanquish_sled && !finale_sled) weapons.rockets = false;
        // This model is shared with the submarine mission, where it drops torpedoes.
        if (vanquish_copter) weapons.torpedoes = false;
        const bool island_ground_enemy = island && name == "jungle_hench";
        const RoadHandling handling = island_ground_enemy
            ? RoadHandling{.speed_limit = 22.0f, .wall_slide = true, .require_ground = true}
            : RoadHandling{};
        auto driver = std::make_unique<AiDriver>(params, globals, half, weapons, role,
                                                 s.health > 0 ? float(s.health) : 100.0f, dyn, handling);
        if (vanquish_copter) driver->enable_helicopter_gunner();
        if (vanquish_sled && finale_sled && weapons.rockets) {
            auto& loadout = driver->weapons();
            loadout.add_ammo(SecondaryKind::Rockets, 1 - loadout.ammo(SecondaryKind::Rockets));
        }
        driver->set_wake_range(std::clamp(s.wake > 0 ? s.wake : 400.0f, 60.0f, 600.0f));
        Vec3 p = s.pos;
        if (role == AiRole::Heli && !vanquish && !island) p[1] += 18.0f;
        driver->reset(p, s.yaw, session_.collision(), island_ground_enemy);
        if (island && s.roster_slot < 2 && name == "jungle_hench") {
            const float ride_height = s.roster_slot == 0 ? 49.81f : 49.85f;
            driver->nudge({0.0f, ride_height - driver->position()[1], 0.0f});
        }
        AiCar c;
        c.driver = std::move(driver);
        c.car = s.car;
        c.model = model;
        c.node = road_.empty() ? -1 : road_.nearest(p);
        c.roster_slot = s.roster_slot;
        c.police = level_.vehicle_attributes(s.car).get_int("IS_POLICE", 0) != 0;
        c.active = !paris && !underwater && (!vanquish ||
            (std::ranges::find(kVanquishActorCues, s.roster_slot, &VanquishActorCue::slot) ==
                 std::end(kVanquishActorCues) &&
             std::ranges::find(kVanquishDeferredActors, s.roster_slot) == std::end(kVanquishDeferredActors)));
        if (island) {
            constexpr int deferred[] = {2, 3, 10, 11, 12, 13, 14, 15, 16, 17};
            c.active = std::ranges::find(deferred, s.roster_slot) == std::end(deferred);
            if (s.roster_slot >= 10 && s.roster_slot <= 12) {
                c.driver->enable_helicopter_gunner(true);
                c.driver->set_fire_delay(4.0f);
            }
            if (s.roster_slot == 10)
                c.flight_waypoints = {{-330.0f, 28.0f, 510.0f}, {-100.0f, 62.0f, 480.0f}};
            if (s.roster_slot == 11 || s.roster_slot == 12) {
                try {
                    const auto takeoff = ScenePath::load(level_.carp(),
                        s.roster_slot == 12 ? "path_Helicopter_TakeOff" : "path_Attack_Helicopter");
                    for (const auto& key : takeoff.positions) c.flight_waypoints.push_back(key.value);
                    if (c.flight_waypoints.size() > 1) c.flight_waypoint = 1;
                    if (!c.flight_waypoints.empty()) c.flight_loop = c.flight_waypoints.size() - 1;
                } catch (const FormatError&) {
                    // The roster position remains a valid anchor if the spline is missing.
                }
            }
        }
        if (vanquish && name == "subcopter") load_vanquish_helicopter_route(c);
        ai_.push_back(std::move(c));
        ++n;
    }
}

void Mission::apply_actor_activations(int element) {
    for (const ActorActivation& activation : data_.actor_activations) {
        if (activation.element != element) continue;
        const auto actor = std::ranges::find(ai_, activation.roster_slot, &AiCar::roster_slot);
        if (actor != ai_.end()) actor->active = activation.active;
    }
}

void Mission::tick_island_opening(const Vec3& previous) {
    const Vec3 position = session_.player_position();
    const Vec3 step = position - previous;
    const float distance2 = dot(step, step);
    const auto crossed = [&](int element) {
        const auto trigger = std::ranges::find(data_.triggers, element, &Trigger::element);
        if (trigger == data_.triggers.end() || trigger->radius <= 0.0f) return false;
        const float t = distance2 > 0.0f && distance2 < 100.0f
            ? std::clamp(dot(trigger->pos - previous, step) / distance2, 0.0f, 1.0f) : 1.0f;
        return length(previous + step * t - trigger->pos) <= trigger->radius;
    };
    if (!island_approach_reached_ && crossed(30)) {
        island_approach_reached_ = true;
        apply_actor_activations(30);
        sfx_.push_back({"jex1_r_q_1z.asf", position, 1.0f, true});
    }
    // Both sentries wait in their original bays until the compound assigns
    // their combat controller. They drive out nose-first along opposite sides.
    const auto compound = std::ranges::find(data_.triggers, 91, &Trigger::element);
    // The reference cars start rolling at the inner edge of this approach
    // volume, just before Bond reaches the gate.
    if (island_compound_time_ < 0.0f && compound != data_.triggers.end() &&
        position[0] >= compound->pos[0] + compound->radius - 1.0f &&
        length(position - compound->pos) < compound->radius + 2.0f) {
        island_compound_time_ = clock_;
        sfx_.push_back({"SFX_jex1_compgate.ptc", {178.0f, 49.98f, 259.4f}, 0.9f});
        for (const auto& change : data_.actor_controllers) {
            if (change.element != 91) continue;
            const auto actor = std::ranges::find(ai_, change.roster_slot, &AiCar::roster_slot);
            if (actor == ai_.end() || !actor->live()) continue;
            actor->driver->set_role(AiRole::Pursuer);
            actor->driver->set_fire_delay(2.0f);
        }
    }
    if (island_compound_time_ >= 0.0f && island_gate_open_ < 1.0f) {
        const bool blocked = island_gate_open_ < 0.45f;
        island_gate_open_ = std::min(1.0f, island_gate_open_ + kDt / 0.65f);
        if (blocked && island_gate_open_ >= 0.45f)
            session_.set_track_instance_enabled(kIslandCompoundGate, false);
    }
    if (crossed(74)) apply_actor_activations(74);
    if (!island_attack_heli_started_ && island_defenses_[1].gate == IslandGateStage::Open && crossed(59)) {
        island_attack_heli_started_ = true;
        apply_actor_activations(59);
    }
    if (crossed(111)) {
        // Controller changes for both reserve SUVs at the canyon approach.
        for (const auto& change : data_.actor_controllers)
            if (change.element == 111) {
                const auto actor = std::ranges::find(ai_, change.roster_slot, &AiCar::roster_slot);
                if (actor != ai_.end()) actor->active = true;
            }
    }
}

Mat4 Mission::island_compound_gate_matrix() const {
    const float t = island_gate_open_;
    return translation({0.0f, -4.8f * t, 0.0f});
}

Mat4 Mission::island_launcher_matrix(std::size_t part) const {
    const int shot = island_shot_tick_[part / DriveSession::kIslandLauncherParts];
    return session_.island_launcher_matrix(part, ticks_, shot >= 0 ? ticks_ - shot : -1);
}

bool Mission::island_launcher_part_visible(std::size_t part) const {
    if (part % DriveSession::kIslandLauncherParts != DriveSession::kIslandLauncherParts - 1) return true;
    const int shot = island_shot_tick_[part / DriveSession::kIslandLauncherParts];
    const bool picked_up = shot < 0 || ticks_ - shot >= DriveSession::kIslandReloadTicks * 3 / 5;
    return picked_up && (player_weapons_.ammo(SecondaryKind::Missiles) > 0 || shot < 0);
}

TrafficTarget Mission::island_compound_target(AiCar& actor) const {
    // The PS2 sends the two SUVs down separate aisles, then stops them at the
    // ends of the aisles to fire across the courtyard. Follow those lanes
    // without allowing the generic chase to cut through the fountain.
    constexpr Vec3 lanes[2][5] = {
        {{224.95f, 49.81f, 290.87f}, {223.93f, 49.81f, 287.60f}, {221.20f, 49.84f, 284.75f},
         {216.46f, 49.85f, 281.77f}, {209.80f, 49.85f, 278.61f}},
        {{231.17f, 49.85f, 234.57f}, {230.46f, 49.85f, 237.06f}, {228.50f, 49.85f, 239.20f},
         {222.00f, 49.85f, 241.65f}, {211.00f, 49.85f, 245.88f}},
    };
    const auto& lane = lanes[actor.roster_slot];
    const float duration = actor.roster_slot == 0 ? 2.22f : 2.58f;
    const float elapsed = clock_ - island_compound_time_;
    const auto pose_at = [&](float time) {
        const float u = std::clamp(time / duration, 0.0f, 1.0f);
        const float s = u * u * u * (10.0f + u * (-15.0f + 6.0f * u));
        float total = 0.0f;
        std::array<float, 4> lengths{};
        for (std::size_t i = 0; i < lengths.size(); ++i) {
            lengths[i] = length(lane[i + 1] - lane[i]);
            total += lengths[i];
        }
        float distance = s * total;
        for (std::size_t i = 0; i < lengths.size() - 1; ++i) {
            if (distance < lengths[i]) return lane[i] + (lane[i + 1] - lane[i]) * (distance / lengths[i]);
            distance -= lengths[i];
        }
        return lane[3] + (lane[4] - lane[3]) * std::min(1.0f, distance / lengths[3]);
    };
    const Vec3 position = pose_at(elapsed);
    const Vec3 velocity = (pose_at(elapsed + kDt) - position) * (1.0f / kDt);
    const Vec3 heading = pose_at(elapsed + 0.16f) - pose_at(elapsed - 0.16f);
    float yaw = yaw_between(lane[3], lane[4]);
    if (elapsed < 0.08f) yaw = yaw_between({}, actor.driver->forward());
    else if (length(heading) > 0.001f) yaw = yaw_between({}, heading);
    actor.driver->vehicle().set_scene_pose(position, axes_from_yaw(yaw), velocity);
    return {position, actor.driver->forward(), 0.0f, false, true};
}

void Mission::load_vanquish_helicopter_route(AiCar& actor) const {
    // Each controller names an AISp approach. Continue with separate original
    // runway loops so the three aircraft keep moving after they converge.
    struct Route { int slot; std::string_view approach; std::string_view orbit; };
    constexpr Route routes[] = {
        {9, "path_Approach1", "path_NorthLoop"},
        {11, "path_Approach2", "path_SouthEastLoop"},
        {20, "path_Approach3", "path_SouthLoop"},
    };
    const auto route = std::ranges::find(routes, actor.roster_slot, &Route::slot);
    if (route == std::end(routes)) return;
    try {
        auto append = [&](const ScenePath& path) {
            for (const auto& key : path.positions)
                if (actor.flight_waypoints.empty() || length(key.value - actor.flight_waypoints.back()) > 8.0f)
                    actor.flight_waypoints.push_back(key.value);
        };
        append(ScenePath::load(level_.carp(), route->approach));
        actor.flight_loop = actor.flight_waypoints.size();
        append(ScenePath::load(level_.carp(), route->orbit));
    } catch (const FormatError&) {
        actor.flight_waypoints.clear();
    }
}

void Mission::spawn_traffic() {
    if (max_traffic_ <= 0 || traffic_cars_.empty() || road_.empty() || spine_.empty()) return;
    const bool paris = level_.desc().viv == "MIS01";
    if (paris) build_paris_lanes();
    else if (level_.desc().viv == "MIS4") build_vanquish_traffic_road();
    const bool two_way = vanquish_traffic_road_.size() > 1;
    const PhysicsGlobals globals = PhysicsGlobals::load(
        Attributes::parse_flat(level_.read_text("data\\tuning\\physics\\rigid\\default.tun")),
        Attributes::parse_flat(level_.read_text("data\\tuning\\physics\\physical\\default.tun")));
    // Spread along the route spine (MAX_TRAFFIC budget).
    for (int i = 0; i < max_traffic_; ++i) {
        const int node = spine_[spine_.size() * std::size_t(i + 1) / std::size_t(max_traffic_ + 1)];
        const std::string& car = traffic_cars_[std::size_t(i) % traffic_cars_.size()];
        Attributes attrs;
        try {
            attrs = level_.vehicle_attributes(car);
        } catch (const std::exception&) {
            continue;
        }
        const int model = car_model(car);
        Vec3 half{0.9f, 0.6f, 2.0f};
        if (model >= 0) half = models_[std::size_t(model)].half;
        auto driver = std::make_unique<AiDriver>(VehicleParams::load(attrs), globals, half,
                                                 WeaponSpec::load(attrs), AiRole::Traffic, 60.0f);
        AiCar c;
        c.driver = std::move(driver);
        c.car = car;
        c.model = model;
        c.node = node;
        if (paris) {
            if (!place_paris_traffic(c, i)) continue;
        } else if (two_way) {
            c.lane_direction = i % 2 ? 1 : -1;
            c.lane_distance = vanquish_traffic_initial_distance_ * (float(i) + 0.48f) / float(max_traffic_);
            const auto lane = sample_vanquish_lane(c.lane_distance, c.lane_direction);
            c.driver->reset(lane.aim, std::atan2(lane.heading[0], lane.heading[2]), session_.collision());
        } else {
            Vec3 p = road_.node(std::size_t(node)).pos;
            const Vec3 dir = road_.node(std::size_t(node)).dir;
            p += Vec3{-dir[2], 0, dir[0]} * ((i % 2) ? 3.0f : -3.0f);
            c.driver->reset(p, std::atan2(dir[0], dir[2]), session_.collision());
        }
        ai_.push_back(std::move(c));
    }
}

void Mission::build_vanquish_traffic_road() {
    // rn lists several disconnected route groups out of order. Connect the
    // public road downhill, through the village and market, to the last hairpin.
    static constexpr std::size_t kRoadNodes[] = {
        23, 22, 80, 79, 0, 1, 57, 58, 59, 60, 61, 62, 63, 64, 65, 66, 67, 68, 99,
        5, 6, 10, 9, 368, 7, 8, 369, 370, 371, 372, 373, 374, 375, 376, 377, 378, 379,
        380, 381, 382, 383, 384, 385, 386, 387, 388, 389, 18, 103, 104, 105, 106, 107,
        108, 109, 110, 111, 112, 113, 114, 115, 116, 117, 118, 119, 120, 121, 122,
        123, 124, 125, 126, 127, 128, 129, 130, 131, 132,
    };
    if (data_.route.size() <= 389) return;
    auto append = [&](std::size_t i) {
        const Vec3 pos = data_.route[i];
        const float distance = vanquish_traffic_road_.empty() ? 0.0f
            : vanquish_traffic_road_.back().distance + length(pos - vanquish_traffic_road_.back().pos);
        if (vanquish_traffic_road_.empty() || distance >= vanquish_traffic_road_.back().distance + 0.5f)
            vanquish_traffic_road_.push_back({pos, distance});
    };
    for (std::size_t i : kRoadNodes) append(i);
    vanquish_traffic_initial_distance_ = vanquish_traffic_road_.back().distance;
    for (std::size_t i = 133; i <= 212; ++i) append(i);
    append(42);
    append(213);
}

TrafficTarget Mission::sample_vanquish_lane(float distance, int direction) const {
    auto sample = [&](float d) {
        const auto& path = vanquish_traffic_road_;
        const auto past = std::ranges::upper_bound(path, d, {}, &TrafficRoadNode::distance);
        if (past == path.begin()) return path.front().pos;
        if (past == path.end()) return path.back().pos;
        const auto& from = *(past - 1);
        return from.pos + (past->pos - from.pos) * ((d - from.distance) / (past->distance - from.distance));
    };
    const Vec3 center = sample(distance);
    const Vec3 ahead = (sample(distance + 5.0f) - sample(distance - 5.0f)) * float(direction);
    const Vec3 heading = vnormalized({ahead[0], 0, ahead[2]});
    const Vec3 right{heading[2], 0, -heading[0]};
    return {center + right * 2.45f, heading, 14.0f};
}

TrafficTarget Mission::vanquish_traffic_target(AiCar& car, const Vec3& player) {
    const auto& path = vanquish_traffic_road_;
    const int sign = car.lane_direction;
    const Vec3 pos = car.driver->position();
    const float current = car.lane_distance;
    float best = 1e30f;
    auto sample = std::ranges::lower_bound(path, current - 35.0f, {}, &TrafficRoadNode::distance);
    if (sample != path.begin()) --sample;
    for (; sample + 1 != path.end() && sample->distance < current + 35.0f; ++sample) {
        const auto& next = *(sample + 1);
        const Vec3 delta = next.pos - sample->pos;
        const float t = std::clamp(dot(pos - sample->pos, delta) / dot(delta, delta), 0.0f, 1.0f);
        const Vec3 offset = sample->pos + delta * t - pos;
        const float error = dot(offset, offset);
        if (error < best) {
            best = error;
            car.lane_distance = std::lerp(sample->distance, next.distance, t);
        }
    }
    const float length_total = path.back().distance;
    const float end_distance = sign > 0 ? length_total - car.lane_distance : car.lane_distance;
    if (end_distance < 5.5f && length(pos - player) > 95.0f) {
        const float entry = sign > 0 ? 8.0f : length_total - 8.0f;
        const auto enter = sample_vanquish_lane(entry, sign);
        if (length(enter.aim - player) > 135.0f) {
            car.lane_distance = entry;
            car.driver->reset(enter.aim, std::atan2(enter.heading[0], enter.heading[2]), session_.collision());
        }
    }
    const auto lane = sample_vanquish_lane(car.lane_distance, sign);
    const float lead = 8.5f + std::abs(car.driver->speed()) * 0.32f;
    auto target = sample_vanquish_lane(std::clamp(car.lane_distance + float(sign) * lead, 0.0f, length_total), sign);
    const float alignment = std::clamp(dot(lane.heading, target.heading), 0.0f, 1.0f);
    target.speed = std::min(5.5f + 8.5f * alignment, std::max(0.0f, end_distance - 3.0f));
    target.heading = lane.heading;
    return target;
}

void Mission::spawn_pickups() {
    const bool underwater = level_.desc().viv == "MIS11";
    for (const PowerUpSpot& s : data_.powerups)
        pickups_.push_back({s.pos, underwater && s.kind == "missiles" ? "torpedo" : s.kind, 0});
    if (level_.desc().viv == "MIS01" || level_.desc().viv == "MIS13A" || underwater) return;
    // Supplement along the route so every mission has an ammo economy (PowerUp* smackables are
    // sparse in the data) [INFERENCE].
    static const char* kinds[] = {"missiles", "mines", "oil", "smoke", "emp", "boost", "shield", "health", "rockets"};
    for (int i = 0; i < 24 && !spine_.empty(); ++i) {
        const int node = spine_[spine_.size() * std::size_t(i + 1) / 25];
        Vec3 p = road_.node(std::size_t(node)).pos;
        GroundHit g;
        if (session_.collision().ground_below({p[0], p[1] + 5.0f, p[2]}, g)) p = g.point;
        p[1] += 1.0f;
        pickups_.push_back({p, kinds[std::size_t(i) % 9], 0});
    }
}

void Mission::message(const std::string& text, float seconds) {
    hud_.message = text;
    hud_.message_timer = seconds;
}

void Mission::damage_player(float amount, int zone, const std::string& what) {
    if (state_ != MissionState::Running || island_truck_end_ >= 0.0f) return;
    if (player_weapons_.apply_damage(amount, zone)) {
        state_ = MissionState::Lost;
        banner_ = "MISSION FAILED - vehicle destroyed";
        hud_.lost = true;
        hud_.banner = banner_;
        message(what + ": critical damage!", 5.0f);
    } else {
        // Feed damage into the tyre model (blown tyres drag/pull, body damage drags).
        const float gf = (player_weapons_.tyre_blown(0) || player_weapons_.tyre_blown(1)) ? 0.35f : 1.0f;
        const float gr = (player_weapons_.tyre_blown(2) || player_weapons_.tyre_blown(3)) ? 0.5f : 1.0f;
        const float drag = level_.desc().viv == "MIS13A" && session_.car() == level_.desc().player_car
            ? 0.0f : (1.0f - player_weapons_.health() / player_weapons_.max_health()) * 2.0f;
        session_.set_player_damage(gf, gr, drag);
    }
}

void Mission::tick(const PadState& pad) {
    if (state_ != MissionState::Running) return;  // frozen end screen; nfdrive offers restart
    if (island_finale_) {
        tick_island_finale(pad);
        return;
    }
    if (tick_descent_scene(pad)) return;
    if (paris_intro_ && paris_intro_->active()) {
        const auto result = paris_intro_->tick(pad, sfx_);
        if (result == ParisIntro::Result::Complete) start_paris_chase();
        return;
    }
    if (island_truck_end_ >= 0.0f && float(ticks_) * kDt - island_truck_end_ >= 2.6f) {
        state_ = MissionState::SectionComplete;
        return;
    }
    if (tick_vanquish_bridge()) return;
    if (tick_script_ride()) return;
    if (alpine_) {
        const bool had_armor = alpine_->armor();
        const bool had_ravine_armor = alpine_->ravine_armor_collected();
        const bool reached_checkpoint = alpine_->checkpoint();
        const bool gate_destroyed = alpine_->gate_destroyed();
        const int previous_grenades = alpine_->grenade_ammo();
        const float damage = alpine_->tick(pad, session_, sfx_);
        if (!had_armor && alpine_->armor()) {
            message("Picked up Armor", 2.0f);
            sfx_.push_back({"SFX_pickuparmor", session_.player_position(), 0.8f});
        }
        if (!reached_checkpoint && alpine_->checkpoint()) message("Enemy snowmobiles incoming", 3.0f);
        if (previous_grenades == 0 && alpine_->grenade_ammo() > 0) message("Picked up JL-7C ammo", 3.0f);
        if (!gate_destroyed && alpine_->gate_destroyed()) message("Objective complete", 3.0f);
        if (!had_ravine_armor && alpine_->ravine_armor_collected())
            message("Picked up Armor", 2.0f);
        if (damage > 0) damage_player(damage, 0, "Enemy fire");
        if (alpine_->trail_end() && state_ == MissionState::Running) {
            state_ = MissionState::Won;
            banner_ = "MISSION COMPLETE";
            hud_.won = true;
            hud_.banner = banner_;
        }
        hud_.damage01 = 1.0f - player_weapons_.health() / player_weapons_.max_health();
        hud_.objective = alpine_->objective();
        hud_.time_s = float(++ticks_) * kDt;
        hud_.speed_ms = session_.player_speed();
        if (hud_.message_timer > 0) hud_.message_timer -= kDt;
        return;
    }
    fire_pad_.push(island_camera_ ? PadState{} : autodrive_ ? auto_gun() : pad);
    clock_ = float(ticks_) * kDt;
    if (tick_vanquish_finale() || tick_paris_bridge() || tick_paris_finale()) return;
    const Vec3 before_motion = session_.player_position();
    const auto remote = std::ranges::find(projectiles_, SecondaryKind::RemoteTorpedoes, &Projectile::kind);
    if (remote == projectiles_.end()) tick_player(island_camera_ ? PadState{} : pad);
    else {
        player_weapons_.update(kDt);
        steer_descent_torpedo(*remote, pad);
    }
    tick_descent_opening(before_motion);
    if (descent_camera_) return;
    if (level_.desc().viv == "MIS13A") {
        tick_island_opening(before_motion);
        if (session_.car() == level_.desc().player_car && state_ == MissionState::Running)
            tick_island_objectives();
    }
    tick_track_prop_sounds();
    if (level_.desc().viv == "MIS4") {
        if (begin_vanquish_bridge(before_motion)) return;
        tick_vanquish_script(before_motion);
        tick_vanquish_police();
        tick_mission_script();
    }
    if (paris_chase_) tick_paris_chase(before_motion);
    if (level_.desc().viv == "MIS4" || paris_chase_) tick_q_smoke();
    tick_districts();
    tick_recoveries();
    tick_ai(clock_);
    tick_weapons(clock_);
    tick_pickups_zones(kDt);
    tick_objectives(clock_);
    // HUD feed.
    hud_.speed_ms = session_.player_speed();
    hud_.rpm = session_.player_rpm();
    hud_.gear = session_.kind() == PlayerKind::Car ? session_.vehicle().gear() : 1;
    hud_.damage01 = 1.0f - player_weapons_.health() / player_weapons_.max_health();
    hud_.secondary = player_weapons_.selected();
    hud_.secondary_ammo = player_weapons_.ammo(hud_.secondary);
    hud_.machine_gun_selected = machine_gun_selected_;
    hud_.shielded = player_weapons_.shielded();
    hud_.armor01 = player_weapons_.armor_fraction();
    hud_.boosting = player_weapons_.boost_now();
    hud_.time_s = clock_;
    hud_.objective = objective_;
    if (level_.desc().viv == "MIS13A") hud_.objective_timer = std::max(0.0f, hud_.objective_timer - kDt);
    if (raced_ && !spine_.empty()) {
        // Standing by (lap, spine order): rivals ahead of the player count up.
        hud_.laps = laps_;
        hud_.lap = player_lap_ + 1;
        const int psi = spine_index(player_node_);
        int ahead = 0;
        for (const AiCar& a : ai_) {
            if (!a.live() || a.driver->role() == AiRole::Heli) continue;
            if (a.lap > player_lap_ || (a.lap == player_lap_ && spine_index(a.node) > psi)) ++ahead;
        }
        hud_.position = ahead + 1;
    }
    hud_.won = state_ == MissionState::Won;
    hud_.lost = state_ == MissionState::Lost;
    hud_.banner = banner_;
    if (hud_.message_timer > 0) hud_.message_timer -= kDt;
    // Radar blips (player-centred, 150 m).
    hud_.blips.clear();
    const Vec3 pp = session_.player_position();
    const Vec3 pf = session_.player_forward();
    const Vec3 pr = {pf[2], 0, -pf[0]};
    auto blip = [&](const Vec3& q, int kind) {
        const Vec3 d = q - pp;
        if (length(d) > 150.0f || hud_.blips.size() >= 24) return;
        hud_.blips.push_back({dot(d, pr), dot(d, pf), kind});
    };
    for (const AiCar& a : ai_) {
        if (!a.live()) continue;
        blip(a.driver->position(), a.driver->role() == AiRole::Traffic ? 3 : 0);
    }
    for (const Pickup& p : pickups_)
        if (p.respawn <= 0) blip(p.pos, 1);
    if (!gates_.empty()) blip(gates_.back().pos, 2);
    ++ticks_;
}

void Mission::tick_track_prop_sounds() {
    const auto impacts = session_.track_impacts();
    for (std::size_t i = 0; i < impacts.size(); ++i) {
        if (impacts[i].age != 0) continue;
        const auto& prop = session_.track_props()[i];
        const Vec3 center = transform_point(prop.placement, (prop.bounds_min + prop.bounds_max) * 0.5f);
        sfx_.push_back({prop.glass ? "SFX_GlassShatter2" : "SFX_Patio2", center, 0.9f});
    }
}

void Mission::update_walk() {
    // Monotonic route progress shared by autopilot, checkpoints and AI routing: search
    // forward from the last known walk position (never jump back across the block).
    if (spine_.empty()) return;
    const Vec3 pp = session_.player_position();
    if (player_walk_ < 0) {
        player_walk_ = 0;
        float bd = 1e30f;
        for (std::size_t k = 0; k < spine_.size(); ++k) {
            const Vec3 d = road_.node(std::size_t(spine_[k])).pos - pp;
            const float q = dot(d, d);
            if (q < bd) bd = q, player_walk_ = int(k);
        }
    } else {
        // Strictly monotonic: the walk may revisit a street (parallel lanes, loops), and
        // stepping back onto an earlier arm aims the car the wrong way (shuttle stall).
        // Detours cost time; wrong-way targets cost the mission.
        int best = player_walk_;
        float bd = 1e30f;
        for (int k = player_walk_; k < int(spine_.size()) && k < player_walk_ + 40; ++k) {
            const Vec3 d = road_.node(std::size_t(spine_[k])).pos - pp;
            const float q = dot(d, d);
            if (q < bd) bd = q, best = k;
        }
        // Hold when the car falls behind (60 m+ to every candidate), and cap per-tick
        // advance (loop arms within range leap the walk across the block in one tick).
        // Teleports set it directly and bypass this.
        if (bd < 3600.0f) player_walk_ = std::min(best, player_walk_ + 3);
        // Progress follow: fast movers (subs at 25 m/s) cut corners outside every 60 m
        // ball yet still travel the route — advance past segments with real progress.
        for (int k = player_walk_ + 1; k < int(spine_.size()) && k < player_walk_ + 10; ++k) {
            if (road_.progress(spine_[std::size_t(k)], pp) > 0.5f) player_walk_ = k;
        }
    }
 }
 
void Mission::build_gates() {
     // Checkpoint gates from mission data: trigger volumes (checkpoint-sized, radius 8+)
     // near the spine, in walk order. A win requires physically entering every volume in
     // sequence — never walk-index proximity (teleports/recoveries advance the walk
     // without driving) and never a fixed blunder radius (looping routes start within
     // metres of their own later gates).
     gates_.clear();
     // MIS4's roadside volumes cue radio, pursuit and set pieces. Treating
     // them as checkpoints teleports the player back from a legal drive line.
     if (spine_.empty() || road_.empty() || level_.desc().viv == "MIS4") return;
     std::vector<char> used(data_.triggers.size(), 0);
     for (std::size_t k = 0; k < spine_.size(); ++k) {
         const Vec3 p = road_.node(std::size_t(spine_[k])).pos;
         float bd = 1e30f;
         int bi = -1;
         for (std::size_t i = 0; i < data_.triggers.size(); ++i) {
             if (used[std::size_t(i)]) continue;
             const Trigger& t = data_.triggers[i];
             if (t.radius < 8.0f) continue;
             const Vec3 d = t.pos - p;
             const float q = dot(d, d);
             // Containment: the route passes THROUGH the volume (a spine node inside its
             // radius). Near-misses beside the road are ambush/room triggers, not gates.
             if (q < t.radius * t.radius && q < bd) { bd = q; bi = int(i); }
         }
         if (bi >= 0) {
             used[std::size_t(bi)] = 1;
             gates_.push_back({data_.triggers[std::size_t(bi)].pos, data_.triggers[std::size_t(bi)].radius, int(k)});
         }
     }
     // Destination gate: thin data (jungle2 has one start volume and nothing else) must
     // still require reaching the end. If the last gate sits far from the finish, append
     // the walk-end volume.
     if (!spine_.empty() && !road_.empty() &&
         (gates_.empty() || gates_.back().walk < int(spine_.size()) - 3)) {
         const Vec3 p = road_.node(std::size_t(spine_.back())).pos;
         gates_.push_back({p, 30.0f, int(spine_.size()) - 1});
     }
 }
void Mission::tick_districts() {
     // District-seam loading cuts (mission system, driver-agnostic): the road network jumps
     // 100 m+ where the mission streams the next district (drive-off ends, new roads begin;
    // No deck, render instance, or dynamic (`ps` type-2) exists in the seams, so no driver
    // (human or bot) can drive them on real collision; the game respawns across (loading).
    // When the car reaches a seam node, respawn it at the next one (fall in and settle).
    if (level_.desc().viv == "MIS4" || level_.desc().viv == "MIS11" ||
        (level_.desc().viv == "MIS13A" && !autodrive_) ||
        paris_chase_ || spine_.empty() || player_walk_ < 0) return;
    const Vec3 pp = session_.player_position();
    for (int hops = 0; hops < 4; ++hops) {
        const int w = player_walk_;
        if (w + 1 >= int(spine_.size())) break;
        const Vec3 a = road_.node(std::size_t(spine_[std::size_t(w)])).pos;
        const Vec3 b = road_.node(std::size_t(spine_[std::size_t(w + 1)])).pos;
        if (length(b - a) < 100.0f) break;
        if (length(a - pp) > 60.0f) break;
        player_walk_ = w + 1;
        prog_walk_ = w + 1;
        prog_clock_ = 0;
        const Vec3 dir = road_.node(std::size_t(spine_[std::size_t(w + 1)])).dir;
        session_.place_dropped(b, std::atan2(dir[0], dir[2]));
    }
 }
 
void Mission::tick_recoveries() {
     // The submarine opens in free water, outside the AI route network.
     if (paris_chase_ || level_.desc().viv == "MIS11" ||
         (level_.desc().viv == "MIS13A" && !autodrive_)) return;
     if (level_.desc().viv == "MIS4") {
         if (session_.kind() == PlayerKind::Car) tick_vanquish_recovery();
         return;
     }
     // Driver-agnostic safety net (EResetPlayerCar family): lost/progress/gate respawns
     // protect manual drivers too, not just the autopilot.
     const Vec3 pp = session_.player_position();
     const float spd = std::abs(session_.player_speed());
     // Missed-gate checkpoint respawn (far gates only; near ones are driven back to by
     // the autopilot target override).
     if (!gates_.empty() && gates_.front().walk >= 0 && gates_.front().walk < player_walk_) {
         const Vec3 gp = gates_.front().pos;
         if (length(gp - pp) > 60.0f && gate_cool_ <= 0) {
             gate_cool_ = 5.0f;
             player_walk_ = gates_.front().walk;
             prog_walk_ = gates_.front().walk;
             prog_clock_ = 0;
             session_.place_dropped(gp, std::atan2(pp[0] - gp[0], pp[2] - gp[2]));
             message("Back to checkpoint", 2.0f);
         }
     }
     // Lost reset: put the vehicle back onto the walk when nowhere near it.
     const bool sub_kind = session_.kind() == PlayerKind::Sub;
     const float lost_dist = sub_kind ? 120.0f : 200.0f;
     const float lost_time = sub_kind ? 2.0f : 4.0f;
     if (player_walk_ >= 0 &&
         length(road_.node(std::size_t(spine_[std::size_t(player_walk_)])).pos - pp) > lost_dist)
         lost_clock_ += kDt;
     else lost_clock_ = 0;
     if (lost_clock_ > lost_time && !spine_.empty() && player_walk_ >= 0) {
         lost_clock_ = 0;
         const std::size_t wi = std::size_t(spine_[std::size_t(player_walk_)]);
         const Vec3 q = road_.node(wi).pos;
         session_.place_at_start(q, std::atan2(road_.node(wi).dir[0], road_.node(wi).dir[2]));
         message("Back on route", 2.0f);
     }
     // Progress backstop: lift forward past the bad spot when the walk stalls.
     if (player_walk_ != prog_walk_) {
         prog_walk_ = player_walk_;
         prog_clock_ = 0;
         beach_clock_ = 0;
     } else if (session_.kind() == PlayerKind::Car && spd < 8.0f &&
                session_.vehicle().wheels_in_contact() == 0) {
         beach_clock_ += kDt;
         if (beach_clock_ > 3.0f) prog_clock_ = 31.0f;
     } else {
         beach_clock_ = 0;
         prog_clock_ += kDt;
     }
     if (prog_clock_ > 30.0f && recover_cool_ <= 0 && !spine_.empty() && player_walk_ >= 0) {
         prog_clock_ = 0;
         recover_cool_ = 5.0f;
         nudge_side_ = !nudge_side_;
         const int fw = std::min(int(spine_.size()) - 1, player_walk_ + 3);
         player_walk_ = fw;
         prog_walk_ = fw;
         const std::size_t wi = std::size_t(spine_[std::size_t(fw)]);
         const Vec3 q = road_.node(wi).pos;
         const Vec3 dir = road_.node(wi).dir;
         const Vec3 side = {dir[2], 0, -dir[0]};
         const Vec3 at = q + side * (nudge_side_ ? 2.0f : -2.0f);
         session_.place_dropped(at, std::atan2(dir[0], dir[2]));
         message("Vehicle recovered", 2.0f);
     }
 }

void Mission::tick_vanquish_recovery() {
    const auto& car = session_.vehicle();
    const Vec3 pos = session_.player_position();
    const auto& scrape = car.wall_scrape();
    vanquish_scrape_cool_ -= kDt;
    if (scrape && vanquish_scrape_cool_ <= 0.0f) {
        const bool metal = scrape->surface == Surface::Metal || scrape->surface == Surface::NoDrive;
        sfx_.push_back({metal ? "SFX_ScrapeMetal" : "SFX_ScrapeRock", scrape->point, 0.65f});
        vanquish_scrape_cool_ = 0.45f;
    }

    GroundHit floor;
    const bool has_floor = session_.collision().ground_below(pos + Vec3{0, 5, 0}, floor);
    const bool near_floor = has_floor && std::abs(pos[1] - floor.point[1]) < 8.0f;
    if (near_floor && floor.normal[1] > 0.55f && car.wheels_in_contact() >= 3 && !scrape &&
        length(pos - vanquish_last_ground_) > 5.0f) {
        // A centre probe can land on the very edge of a curb even while
        // the car straddles a drop. Save a clear, fully supported road pose.
        const Vec3 lane = RoadNetwork::snap_to_lanes(data_.road, floor.point, 12.0f);
        GroundHit road;
        if (session_.collision().ground_below(lane + Vec3{0, 2, 0}, road) &&
            std::abs(road.point[1] - lane[1]) < 1.0f) {
            const float yaw = yaw_between({}, session_.player_forward());
            const auto axes = axes_from_yaw(yaw);
            const Vec3 half = car.body().half_extents() + Vec3{0.35f, 0, 0.35f};
            const Vec3 eye = road.point + Vec3{0, half[1] + 0.25f, 0};
            bool clear = true;
            for (const float x : {-half[0], half[0]})
                for (const float z : {-half[2], half[2]}) {
                    const Vec3 corner = eye + axes.to_world({x, 0, z});
                    GroundHit support;
                    SegmentHit obstruction;
                    clear = clear && session_.collision().ground_below(corner + Vec3{0, 0.5f, 0}, support) &&
                            std::abs(support.point[1] - road.point[1]) < 0.85f &&
                            support.normal[1] > 0.65f &&
                            !session_.collision().segment_hit(eye, corner, obstruction);
                }
            if (clear) {
                vanquish_last_ground_ = road.point;
                vanquish_last_yaw_ = yaw;
            }
        }
    }
    // A brief loss of contact at a seam, berm or crest is normal. Recover
    // only after the car has dropped well below its last supported pose.
    const bool falling_out = !near_floor && pos[1] < vanquish_last_ground_[1] - 16.0f &&
                             car.body().velocity()[1] < -3.0f;
    vanquish_fall_time_ = falling_out ? vanquish_fall_time_ + kDt : 0.0f;
    if (vanquish_fall_time_ >= 0.5f) {
        session_.place_at_start(vanquish_last_ground_, vanquish_last_yaw_);
        vanquish_fall_time_ = 0.0f;
        message("Vehicle recovered", 2.0f);
    }
}
 
 PadState Mission::auto_gun() {
    // Demo-driver gunner: hold the MG trigger, re-edging every few seconds so a loaded
    // secondary fires too; pop a gadget when pinned (smoke blinds pursuers, boost shoves
    // out of a ram pin) and now and then in a fight. Harmless without stock.
    gun_clock_ += kDt;
    PadState g;
    // Standoff fire discipline: torpedoes/missiles fire only at 60-150 m (homing needs
    // flight time; point-blank spreads miss dodging subs and leave tubes dry). Inside
    // 60 m dodge instead of duelling. MGs fire freely.
    bool hunter_zone = false;
    for (const AiCar& a : ai_) {
        if (!a.live()) continue;
        const AiRole r = a.driver->role();
        if (r == AiRole::Traffic || r == AiRole::Parked) continue;
        const Vec3 d = a.driver->position() - session_.player_position();
        const float q = dot(d, d);
        if (q > 60.0f * 60.0f && q < 150.0f * 150.0f) { hunter_zone = true; break; }
    }
    if (std::fmod(gun_clock_, 4.0f) > 0.25f &&
        (player_weapons_.selected() == SecondaryKind::None || hunter_zone))
        g.buttons |= kPadR1;
    // Load a secondary if none selected (torpedoes/missiles never fire otherwise —
    // subs peashoot MGs at subs while eating torpedoes).
    if (player_weapons_.selected() == SecondaryKind::None) player_weapons_.select_next();
    const bool pinned = session_.player_speed() < 2.0f && gun_clock_ > 5.0f;
    // Ram shield: a pursuer inside 80 m means contact soon — raise the shield (direct
    // fire, not the L1 cycle) so the ram is absorbed, then finish the cripple.
    {
        bool chased = false;
        for (const AiCar& a : ai_) {
            if (!a.live()) continue;
            const AiRole r = a.driver->role();
            if (r == AiRole::Traffic || r == AiRole::Parked || r == AiRole::Fleeing) continue;
            const Vec3 d = a.driver->position() - session_.player_position();
            if (dot(d, d) < 80.0f * 80.0f) { chased = true; break; }
        }
        if (chased)
            player_weapons_.fire_gadget(gun_clock_, GadgetKind::Shield, session_.player_position(),
                                        session_.player_forward(), true, zones_, sfx_);
    }
    if (std::fmod(gun_clock_, 9.0f) < kDt * 1.5f ||
        (pinned && std::fmod(gun_clock_, 3.0f) < kDt * 1.5f))
        g.buttons |= kPadL1;
    return g;
}
void Mission::tick_player(const PadState& pad) {
    // Speed magnitude (player_speed is signed: reversing reads negative).
    const float spd = std::abs(session_.player_speed());
    update_walk();
    if (autodrive_) {
        // GT_LoseControl autopilot: steer toward the route lookahead with a synthetic pad.
        PadState auto_pad;
        const Vec3 pp = session_.player_position();
        const Vec3 pf = session_.player_forward();
        // Spin detection: a fast sustained yaw rate means the car is looping (locks only
        // feed it). Damped with an EMA so a single flick does not trigger it.
        const float yaw_now = std::atan2(pf[0], pf[2]);
        if (!yaw_init_) {
            yaw_init_ = true;
            last_yaw_ = yaw_now;
            yaw_rate_ = 0;
        } else {
            float dyaw = yaw_now - last_yaw_;
            while (dyaw > 3.14159265f) dyaw -= 6.2831853f;
            while (dyaw < -3.14159265f) dyaw += 6.2831853f;
            yaw_rate_ = 0.85f * yaw_rate_ + 0.15f * (dyaw / kDt);
            last_yaw_ = yaw_now;
        }
         Vec3 target = pp + pf * 20.0f;
         float corner = 0.0f;  // turn angle at the lookahead point (0 = straight)
         const bool ground_like =
             session_.kind() == PlayerKind::Car || session_.kind() == PlayerKind::Sled;
         if (spine_.empty()) {
             // Roadless assault (jungle3 vs the fodbase): no route to follow, so dogfight.
             // Steer at the nearest live hunter and let the demo gunner (R1 MG + gadgets)
             // kill it; tick_objectives declares the win when none remain. Without this
             // the flyer holds a straight departure heading and leaves the battle 35 km
             // behind, which can never complete.
             float bd = 1e30f;
             for (const AiCar& a : ai_) {
                 if (!a.live()) continue;
                 const AiRole r = a.driver->role();
                 if (r == AiRole::Traffic || r == AiRole::Parked) continue;
                 const Vec3 d = a.driver->position() - pp;
                 const float q = dot(d, d);
                 if (q < bd) bd = q, target = a.driver->position();
             }
         }
         if (!spine_.empty() && player_walk_ >= 0) {
             // Visibility-gated lookahead (route_ahead): the target always has a clear
             // line of sight, so steer it uncapped. Flyers take the raw walk point (open
            const int ti = std::min(int(spine_.size()) - 1, player_walk_ + 3);
            const Vec3 q = road_.node(std::size_t(spine_[std::size_t(ti)])).pos;
            target = q;
            if (ground_like) {
                const int vis = route_ahead(pp, 3, spd);
                if (vis >= 0) target = road_.node(std::size_t(vis)).pos;
            }
            // Graded lanes: pull the steering target onto the road surface the wheels
            // belong on (walk waypoints wander onto rocks/berms between lanes).
            if (ground_like) target = RoadNetwork::snap_to_lanes(data_.road, target, 15.0f);
            // Slalom: if the direct line is blocked (ice blocks, barriers, rockfall on the
            // racing line), sidestep to the first clear lateral offset instead of grinding
            // into it. Only deviates while blocked; straight lines are untouched.
            {
                const Vec3 eye = {pp[0], pp[1] + 1.0f, pp[2]};
                Vec3 to = {target[0], target[1] + 1.0f, target[2]};
                SegmentHit block;
                if (session_.collision().segment_hit(eye, to, block) &&
                    block.t * length(to - eye) < length(to - eye) - 5.0f) {
                    Vec3 dir = to - eye;
                    dir[1] = 0;
                    const float dl = length(dir);
                    if (dl > 1.0f) {
                        const Vec3 side = {dir[2] / dl, 0, -dir[0] / dl};
                        for (const float off : {8.0f, -8.0f, 16.0f, -16.0f}) {
                            const Vec3 cand = to + side * off;
                            SegmentHit h2;
                            if (!session_.collision().segment_hit(eye, cand, h2)) {
                                target = {cand[0], target[1], cand[2]};
                                break;
                            }
                        }
                    }
                }
            }
            // Minefield dodge: enemy mines (static AI zones) detonate on proximity for
            // torpedo-scale hits. Sidestep the steering target around the nearest one in
            // the path instead of sailing through (subs cannot tank two blasts).
            {
                const Vec3 fwd = {pf[0], 0, pf[2]};
                const float fl = length(fwd);
                if (fl > 1e-3f) {
                    const Vec3 fn = fwd * (1.0f / fl);
                    float bd = 1e30f;
                    Vec3 bm{};
                    for (const HazardZone& z : zones_) {
                        if (z.from_player || z.life <= 0) continue;
                        const Vec3 toz = {z.pos[0] - pp[0], 0, z.pos[2] - pp[2]};
                        const float ahead = dot(toz, fn);
                        if (ahead < 2.0f || ahead > 40.0f) continue;
                        const float side = length(toz - fn * ahead);
                        if (side < z.radius + 6.0f && ahead < bd) { bd = ahead; bm = z.pos; }
                    }
                    if (bd < 1e29f) {
                        Vec3 away = {pp[0] - bm[0], 0, pp[2] - bm[2]};
                        const float al = length(away);
                        if (al > 1e-3f) target = {bm[0] + away[0] / al * 12.0f, target[1], bm[2] + away[2] / al * 12.0f};
                    }
                }
            }
            // Sub avoidance: live subs in the path ram for torpedo-scale mutual hits.
            // Sidestep around them like mines (fleeing boats hold the route; the bot must not).
            {
                const Vec3 fwd = {pf[0], 0, pf[2]};
                const float fl = length(fwd);
                if (fl > 1e-3f) {
                    const Vec3 fn = fwd * (1.0f / fl);
                    float bd = 1e30f;
                    Vec3 bm{};
                    for (const AiCar& a : ai_) {
                        if (!a.live()) continue;
                        const Vec3 toz = {a.driver->position()[0] - pp[0], 0, a.driver->position()[2] - pp[2]};
                        const float ahead = dot(toz, fn);
                        if (ahead < 2.0f || ahead > 60.0f) continue;
                        const float side = length(toz - fn * ahead);
                        if (side < 20.0f && ahead < bd) { bd = ahead; bm = a.driver->position(); }
                    }
                    if (bd < 1e29f) {
                        Vec3 away = {pp[0] - bm[0], 0, pp[2] - bm[2]};
                        const float al = length(away);
                        if (al > 1e-3f) target = {bm[0] + away[0] / al * 25.0f, target[1], bm[2] + away[2] / al * 25.0f};
                    }
                }
            }
            // Defensive fire: a live hunter inside 30 m gets the nose so the forward guns
            // kill the rammer (no chasing — steering at distant subs causes the rams).
            {
                float bd = 30.0f * 30.0f;
                Vec3 bp{};
                for (const AiCar& a : ai_) {
                    if (!a.live()) continue;
                    const AiRole r = a.driver->role();
                    if (r == AiRole::Traffic || r == AiRole::Parked) continue;
                    const Vec3 d = a.driver->position() - pp;
                    const float q = dot(d, d);
                    if (q < bd) { bd = q; bp = a.driver->position(); }
                }
                if (bd < 30.0f * 30.0f) target = bp;
            }
            // Turn anticipation: the sharpest bend over the next few spine nodes (not just
            // at the target), so the car sheds speed BEFORE a ramp mouth or hairpin instead
            // of overshooting it at full throttle.
            corner = 0.0f;
            // Fixed six-node window: a speed-scaled span flip-flops the corner max as speed
            // oscillates (kink in/out of window), which flip-flops the pedals in turn.
            for (int k = 1; k <= 6; ++k) {
                const int a = std::min(int(spine_.size()) - 1, player_walk_ + k - 1);
                const int b = std::min(int(spine_.size()) - 1, player_walk_ + k);
                const int c = std::min(int(spine_.size()) - 1, player_walk_ + k + 1);
                const Vec3 pa = road_.node(std::size_t(spine_[std::size_t(a)])).pos;
                const Vec3 pb = road_.node(std::size_t(spine_[std::size_t(b)])).pos;
                const Vec3 pc = road_.node(std::size_t(spine_[std::size_t(c)])).pos;
                const Vec3 vin = pb - pa, vout = pc - pb;
                const float li = length(vin), lo = length(vout);
                // Distance-weighted: a kink 200 m out must not crawl the car now (it will
                // matter when closer). Full weight inside 40 m, fading to none by 150 m.
                if (li > 1.0f && lo > 1.0f) {
                    const float ang = std::acos(std::clamp(dot(vin, vout) / (li * lo), -1.0f, 1.0f));
                    const float dk = length(pb - pp);
                    const float w = std::clamp(1.0f - (dk - 40.0f) / 110.0f, 0.0f, 1.0f);
                    corner = std::max(corner, ang * w);
                }
            }
        }
        // (No hunter-chasing: steering at subs rams them for mutual torpedo-scale hits.
        // Fleeing subs are avoided by holding the route; pursuers are outrun. Guns fire
        // forward regardless via the demo gunner.)
        // Torpedo evasion: an inbound enemy projectile gets a perpendicular sidestep
        // (real seamanship — outrunning homing fish head-on does not work).
        {
            float bd = 60.0f * 60.0f;
            Vec3 dodge{};
            for (const Projectile& pr : projectiles_) {
                if (pr.from_player || pr.life <= 0) continue;
                Vec3 to_me = {pp[0] - pr.pos[0], 0, pp[2] - pr.pos[2]};
                const float dist = length(to_me);
                if (dist > 60.0f || dist < 1.0f) continue;
                Vec3 pv = {pr.vel[0], 0, pr.vel[2]};
                if (dot(pv, to_me) <= 0) continue;  // sailing away, not inbound
                const float q = dot(to_me, to_me);
                if (q < bd) {
                    bd = q;
                    Vec3 side = {-pv[2], 0, pv[0]};
                    const float sl = length(side);
                    if (sl > 1e-3f) dodge = {pp[0] + side[0] / sl * 30.0f, pp[1], pp[2] + side[2] / sl * 30.0f};
                }
            }
            if (bd < 60.0f * 60.0f) target = dodge;
        }
        // Missed-gate steering: the front gate sits behind the walk (overshot without
        // entering). Steer back to it; the respawn itself lives in tick_recoveries.
        if (!gates_.empty() && gates_.front().walk >= 0 && gates_.front().walk < player_walk_)
            target = gates_.front().pos;
        // Gate magnet: within 50 m of the front gate AND roughly ahead, aim at its centre
        // (not the walk line). Behind-side gates are K-turn business, not steering.
        if (!gates_.empty() && length(gates_.front().pos - pp) < 50.0f) {
            float gd0 = yaw_between(pp, gates_.front().pos) - std::atan2(pf[0], pf[2]);
            while (gd0 > 3.14159265f) gd0 -= 6.2831853f;
            while (gd0 < -3.14159265f) gd0 += 6.2831853f;
            if (std::abs(gd0) < 1.0f) target = gates_.front().pos;
        }
        last_target_ = target;
        // No stuck-reverse: backing up every few seconds kills momentum in slow technical
        // driving (hairpins, crawl sections dip under the speed tripwire legitimately) and
        // rocks the suspension into traction loss. True wedges wait for the K-turn (turn
        // around) or the progress teleport below. Keep driving forward here.
        {
            // Low speed: full lock + gas just spins the car (donut) when the target is
            // aside. Roughly ahead: launch straight. Otherwise back up with lock until
            // the nose comes around, then drive on. Flyers keep the straight launch.
            const float want0 = yaw_between(pp, target);
            const float cur0 = std::atan2(pf[0], pf[2]);
            float d0 = want0 - cur0;
            while (d0 > 3.14159265f) d0 -= 6.2831853f;
            while (d0 < -3.14159265f) d0 += 6.2831853f;
            // Latched K-turn (tighter exit than entry stops dithering). Yaw rate follows
            // the lock sign in both directions (unmirrored reverse), so lock with it.
            // A genuine spin (fast yaw rate at speed) is damped, not steered: centre the
            // wheels and brake, and keep the K-turn out until the rotation stops.
            const bool spinning = ground_like && std::abs(yaw_rate_) > 2.5f && spd > 4.0f;
            if (spinning) {
                kturning_ = false;
                braking_ = false;
            }
            if (spd < 3.0f && ground_like && !spinning) {
                // Reversals only: moderate errors just steer (a 90-degree street corner
                // turns fine going forward); only a target genuinely behind the car (109
                // deg+) backs up. Tight thresholds dither at the boundary instead.
                if (!kturning_ && std::abs(d0) > 1.9f) {
                    kturning_ = true;
                    kturn_lock_ = d0 > 0 ? 255 : 0;
                }
                if (kturning_ && (std::abs(d0) < 1.5f || spd > 5.0f)) {
                    kturning_ = false;
                    kturn_clock_ = 0;
                    braking_ = false;  // fresh start for the launch below
                }
                // Yaw-snap recovery: a reversal that makes no angular progress (wedged or
                // spinning in place) gets rotated onto the target instead of grinding. The
                // slow reverse above escapes free hinges; a 3 s stall means it cannot.
                if (kturning_) {
                    kturn_clock_ += kDt;
                    if (kturn_clock_ > 3.0f) {
                        kturning_ = false;
                        kturn_clock_ = 0;
                        braking_ = false;
                        const Vec3 to = target - pp;
                        session_.place_at_start(pp, std::atan2(to[0], to[2]));
                    }
                } else kturn_clock_ = 0;
                // Angle-persistence snap: any slow dither holding a large error (wedged,
                // hovering, or launch-flapping faster than the K-turn latch) gets rotated
                // onto the target. Catches what the reversal latch misses.
                if (std::abs(d0) > 1.5f) {
                    d0pers_clock_ += kDt;
                    if (d0pers_clock_ > 2.0f) {
                        d0pers_clock_ = 0;
                        kturning_ = false;
                        kturn_clock_ = 0;
                        braking_ = false;
                        const Vec3 to = target - pp;
                        session_.place_at_start(pp, std::atan2(to[0], to[2]));
                    }
                } else d0pers_clock_ = 0;
            } else {
                kturning_ = false;
                kturn_clock_ = 0;
                d0pers_clock_ = 0;
            }
            // Launch/rolling hysteresis: a single 3 m/s threshold flip-flops every tick in
            // the hover zone (straight/gas vs steer/brake averages to a standstill dither).
            // Commit to a mode until clearly out of it.
            if (spd > 3.5f) rolling_ = true;
            else if (spd < 2.5f) rolling_ = false;
            if (spinning) {
                // Damp the rotation: centred wheels and brake (locks would feed it).
                auto_pad.buttons |= kPadSquare;
                auto_pad.lx = 128;
            } else if (kturning_) {
                auto_pad.buttons |= kPadSquare;  // reverse (brake at standstill)
                auto_pad.lx = kturn_lock_;
            } else if (!rolling_) {
                // Launch straight; but hold the brake while the slow-down latch is set
                // (spinning down through the band must not get a gas pulse).
                auto_pad.lx = 128;
                auto_pad.buttons |= braking_ ? kPadSquare : kPadCross;
            } else {
                const float want = yaw_between(pp, target);
                const float cur = std::atan2(pf[0], pf[2]);
                float d = want - cur;
                while (d > 3.14159265f) d -= 6.2831853f;
                while (d < -3.14159265f) d += 6.2831853f;
                // PD steering: proportional on the angle error, derivative on the yaw rate
                // (damps the weave that grinds curbs; P-only oscillates and never settles).
                // The damper only engages while tracking (small errors): it must not fight
                // turn acquisition into ramp mouths and hairpins.
                const float damp = std::abs(d) < 0.5f ? yaw_rate_ * 30.0f : 0.0f;
                // Gentle hands only when truly tracking (under 11 deg): full P-gain
                // overshoots and orbits small gate volumes, but hairpins and gate
                // acquisition need full lock.
                const float pgain = std::abs(d) < 0.2f ? 100.0f : 200.0f;
                auto_pad.lx = static_cast<std::uint8_t>(std::clamp(d * pgain - damp + 128.0f, 1.0f, 254.0f));
                // sharpest bend ahead (binary pedals pulsed around it with hysteresis).
                // A big heading error means turn first, drive second. The slow-down latches:
                // without hysteresis, gas pulses on the aligned arc sustain a circling
                // limit cycle instead of converging into the K-turn below.
                // The latch only arms at speed: low-speed |d| spikes are normal hairpin
                // work (gas + lock turns fine down there), while sustained speed with a
                // big error is the donut/limit-cycle signature.
                if (ground_like && std::abs(d) > 1.2f && spd > 8.0f) braking_ = true;
                // Clear when aligned and slowish: the angle sweeps through zero mid-spin
                // (must not re-arm gas there), but a stale latch in the hover zone pins
                // the car at 3 m/s forever (launch gases, rolling brakes, neither wins).
                if (std::abs(d) < 0.8f && spd < 6.0f) braking_ = false;
                // Modest cruise: overshoots (not slowness) strand the car (tunnel mouths,
                // ramp lips, cliff corners all punish late braking far more than a slow
                // cruise costs). Reliability over pace.
                float v_target = std::clamp(20.0f - corner * 20.0f, 6.0f, 24.0f);
                // Current-error slowdown: a large angle to the target means a turn now
                // (submarines orbit forever at cruise when 60 deg off). Shed speed with it.
                v_target = std::min(v_target, std::clamp(20.0f - std::abs(d) * 10.0f, 6.0f, 24.0f));
                // Gate-proximity slowdown: small volumes at pace are orbited, not entered
                // (fast subs miss r=15 gates by tens of metres forever). Arrive slow.
                if (!gates_.empty()) {
                    const float gd = length(gates_.front().pos - pp);
                    v_target = std::min(v_target, gd * 0.2f + 1.0f);
                }
                // Sub response by role: slow near fleeing boats (room lets them flee instead
                // of colliding head-on), but SPRINT from pursuers (a caught sub eats rams it
                // cannot outgun — torpedoes need range the ram denies).
                {
                    float flee_bd = 1e30f, chase_bd = 1e30f;
                    for (const AiCar& a : ai_) {
                        if (!a.live()) continue;
                        const Vec3 d = a.driver->position() - pp;
                        const float q = dot(d, d);
                        const AiRole r = a.driver->role();
                        if (r == AiRole::Traffic || r == AiRole::Parked) continue;
                        if (r == AiRole::Fleeing) { if (q < flee_bd) flee_bd = q; }
                        else if (q < chase_bd) chase_bd = q;
                    }
                    if (flee_bd < 60.0f * 60.0f) v_target = std::min(v_target, std::sqrt(flee_bd) * 0.3f + 2.0f);
                    if (chase_bd < 80.0f * 80.0f) v_target = 24.0f;
                }
                // Loose-surface factor: the demo driver lifts where a player would (snow,
                // dirt and gravel slide wide at pace). [INFERENCE] factors, conservative.
                if (ground_like) {
                    GroundHit gh;
                    if (session_.collision().ground_below({pp[0], pp[1] + 3.0f, pp[2]}, gh)) {
                        float grip = 1.0f;
                        switch (gh.surface) {
                            case Surface::Gravel: grip = 0.7f; break;
                            case Surface::Grass: grip = 0.6f; break;
                            case Surface::Cobble: grip = 0.9f; break;
                            case Surface::Dirt: grip = 0.7f; break;
                            case Surface::Water: grip = 0.3f; break;
                            case Surface::Wood: grip = 0.8f; break;
                            case Surface::Ice: grip = 0.4f; break;
                            case Surface::Snow: grip = 0.5f; break;
                            case Surface::PavedRough: grip = 0.9f; break;
                            case Surface::PavedGrate: grip = 0.9f; break;
                            case Surface::Railroad: grip = 0.8f; break;
                            case Surface::Metal: grip = 0.8f; break;
                            case Surface::Terrain: grip = 0.8f; break;
                            default: break;
                        }
                        v_target *= grip;
                    }
                }
                // Downhill cap: a straight cliff descent reads corner-free (full throttle
                // into the void). Any bump launches the car at 40 m/s; hold 12 instead.
                if (ground_like && !spine_.empty() && player_walk_ >= 0) {
                    const int gi = std::min(int(spine_.size()) - 1, player_walk_ + 5);
                    const Vec3 pg = road_.node(std::size_t(spine_[std::size_t(gi)])).pos;
                    const float dg = length(pg - pp);
                    if (dg > 1.0f && (pp[1] - pg[1]) / dg > 0.12f) v_target = std::min(v_target, 12.0f);
                }
                if (braking_) auto_pad.buttons |= kPadSquare;
                else if (ground_like && spd > v_target + 1.5f) auto_pad.buttons |= kPadSquare;
                else if (!ground_like || spd < v_target - 1.5f) auto_pad.buttons |= kPadCross;
                // (inside the band: coast)
            }
            if (!ground_like) {
                // Depth hold: dive when above the waypoint, climb when below (LY convention:
                // stick-down/pitch-positive dives, matching the AI submarines).
                const float dive = std::clamp((pp[1] - target[1]) * 0.08f, -1.0f, 1.0f);
                auto_pad.ly =
                    static_cast<std::uint8_t>(std::clamp(dive * 127.5f + 127.5f, 1.0f, 254.0f));
        }
        }
        session_.tick(auto_pad, true);
    } else if (script_car_stop_) {
        // EForceCarStop: the script holds the car still (handbrake, no steering or throttle).
        PadState held;
        held.buttons = kPadCircle;
        session_.tick(held);
    } else {
        session_.tick(pad);
    }
    player_weapons_.update(kDt);
    // Out-of-world safety (EResetPlayerCar): lift back onto the road, throttled so a
    // persistently bad spot cannot pin the car in a reset loop.
    recover_cool_ -= kDt;
    gate_cool_ -= kDt;
    const Vec3 pp = session_.player_position();
    GroundHit g;
    const bool has_ground =
        session_.collision().ground_below({pp[0], pp[1] + 3.0f, pp[2]}, g);
    const bool ground_vehicle =
        session_.kind() == PlayerKind::Car || session_.kind() == PlayerKind::Sled;
    const bool island_suv = level_.desc().viv == "MIS13A" && session_.car() == level_.desc().player_car;
    if (island_suv) tick_island_recovery();
    if (!island_suv && level_.desc().viv != "MIS4" && !paris_chase_ && ground_vehicle && recover_cool_ <= 0 &&
        (!has_ground || pp[1] < g.point[1] - 15.0f)) {
        // Respawn ahead in walk order (EResetPlayerCarPos leapfrog): falling through a bed
        // hole must advance past it, not pin the car (nearest-road respawns loop forever
        // against the same hole). Falls back to nearest when the walk is unavailable.
        int n = -1;
        if (!spine_.empty() && player_walk_ >= 0)
            n = spine_[std::size_t(std::min(int(spine_.size()) - 1, player_walk_ + 3))];
        else n = road_.nearest(pp);
        if (n >= 0) {
            recover_cool_ = 2.0f;
            Vec3 q = road_.node(std::size_t(n)).pos;
            session_.place_at_start(q, std::atan2(road_.node(std::size_t(n)).dir[0],
                                                 road_.node(std::size_t(n)).dir[2]));
            message("Vehicle recovered", 2.0f);
        }
    }
    const float now = clock_;
    const Vec3 fwd = session_.player_forward();
    const Vec3 muzzle = pp + fwd * 3.0f + Vec3{0, 1.0f, 0};
    // R1 secondary / L1 gadget / R2+D-pad secondary cycle (drivecfg.def).
    const bool vanquish_weapons = level_.desc().viv == "MIS4" && session_.car() == level_.desc().player_car;
    const bool island_weapons = level_.desc().viv == "MIS13A" && session_.car() == level_.desc().player_car;
    const bool selectable_primary = vanquish_weapons || island_weapons;
    if (vanquish_weapons) update_vanquish_lock();
    if (island_weapons) update_island_missile_lock();
    if (island_weapons && session_.has_island_launchers()) {
        for (std::size_t side = 0; side < island_shot_tick_.size(); ++side)
            if (island_shot_tick_[side] >= 0 && ticks_ - island_shot_tick_[side] == DriveSession::kIslandReloadSoundTick &&
                player_weapons_.ammo(SecondaryKind::Missiles) > 0)
                sfx_.push_back({"SFX_MissileReload", session_.island_launcher_muzzle(side), 0.9f});
    }
    if (!machine_gun_selected_ && fire_pad_.pressed(kPadR1) && player_weapons_.selected() != SecondaryKind::None) {
        const std::size_t first = projectiles_.size();
        const bool remote = player_weapons_.selected() == SecondaryKind::RemoteTorpedoes;
        const bool roof_missile = island_weapons && session_.has_island_launchers() &&
                                  player_weapons_.selected() == SecondaryKind::Missiles;
        const int last_shot = island_shot_tick_[island_next_launcher_];
        const bool ready = !roof_missile || (ticks_ >= DriveSession::kIslandDeployTicks &&
                            (last_shot < 0 || ticks_ - last_shot >= DriveSession::kIslandReloadTicks));
        Vec3 launch = muzzle;
        if (remote) launch = pp + fwd * 2.0f - session_.player_camera_target().right;
        if (roof_missile) launch = session_.island_launcher_muzzle(island_next_launcher_);
        if (ready && !player_weapons_.fire_secondary(now, launch, fwd, true, projectiles_, sfx_, roof_missile ? 0.0f : 3.0f))
            sfx_.push_back({"SFX_DryFire", muzzle, 0.6f});
        if (roof_missile && projectiles_.size() > first) {
            island_shot_tick_[island_next_launcher_] = ticks_;
            island_next_launcher_ = 1 - island_next_launcher_;
        }
        if (island_weapons && player_weapons_.selected() == SecondaryKind::Missiles) {
            for (std::size_t i = first; i < projectiles_.size(); ++i) {
                Projectile& missile = projectiles_[i];
                missile.island_guidance = true;
                missile.sentinel_target = island_sentinel_lock_;
                missile.lock_target = island_lock_;
                const bool airborne_target = missile.lock_target >= 0 &&
                    ai_[std::size_t(missile.lock_target)].driver->role() == AiRole::Heli;
                if (missile.sentinel_target >= 0 || airborne_target) {
                    const Vec3 aim = island_missile_target().value_or(missile.pos) - missile.pos;
                    if (const float distance = length(aim); distance > 0.01f)
                        missile.vel = aim * (length(missile.vel) / distance);
                }
            }
        }
        if (descent_) vanquish_shots_ += int(projectiles_.size() - first);
        if (remote && projectiles_.size() > first) {
            descent_->torpedo_yaw_rate = 0;
            descent_->torpedo_pitch_rate = 0;
            descent_->torpedo_handoff_at = now + 0.38f;
        }
        if (vanquish_weapons && player_weapons_.selected() == SecondaryKind::Missiles) {
            vanquish_shots_ += int(projectiles_.size() - first);
            const Vec3 right = session_.vehicle().body().axes().right;
            const auto target = vanquish_missile_target();
            for (std::size_t i = first; i < projectiles_.size(); ++i) {
                auto& missile = projectiles_[i];
                const float side = i == first ? -1.0f : 1.0f;
                missile.pos = pp + fwd * 1.25f + right * (side * 0.64f) + Vec3{0, 0.90f, 0};
                Vec3 heading = target.value_or(pp + fwd * 30.0f) - missile.pos;
                heading[1] = 0;
                if (const float distance = length(heading); distance > 0.1f) heading = heading * (1.0f / distance);
                missile.vel = heading * 15.0f + right * (side * 4.0f) + Vec3{0, 26.0f, 0};
                missile.lock_target = vanquish_lock_;
                missile.loft_time = 0;
            }
        }
    }
    if (fire_pad_.pressed(kPadL1)) {
        // Q assigns the EMP to the gadget control once Bond reaches the quay.
        for (GadgetKind g : {GadgetKind::Smoke, GadgetKind::Oil, GadgetKind::Emp, GadgetKind::Shield,
                             GadgetKind::Mine, GadgetKind::Boost}) {
            if (player_weapons_.gadget_count(g) <= 0 || (paris_emp_available_ && g != GadgetKind::Emp)) continue;
            const bool q_smoke = (vanquish_weapons || paris_chase_) && g == GadgetKind::Smoke;
            if (q_smoke && hud_.smoke_time > 0.0f) break;
            const Vec3 at = (g == GadgetKind::Mine || q_smoke) ? pp - fwd * 4.0f : muzzle;
            const auto before = zones_.size();
            if (!player_weapons_.fire_gadget(now, g, at, fwd, true, zones_, sfx_)) continue;
            if (q_smoke && zones_.size() > before) {
                hud_.smoke_time = kQSmokeDuration;
                smoke_emit_at_ = now + 0.18f;
            }
            break;
        }
    }
    const bool next_weapon = fire_pad_.pressed(kPadR2) || fire_pad_.pressed(kPadRight);
    const bool prev_weapon = fire_pad_.pressed(kPadLeft);
    if (selectable_primary && (next_weapon || prev_weapon)) {
        machine_gun_selected_ = !machine_gun_selected_;
    } else if (next_weapon) {
        player_weapons_.select_next();
        message("Secondary: " + std::to_string(int(player_weapons_.selected())), 1.5f);
    } else if (prev_weapon) {
        player_weapons_.select_prev();
        message("Secondary: " + std::to_string(int(player_weapons_.selected())), 1.5f);
    }
    // Other missions with independent guns keep their existing simultaneous fire.
    if ((!selectable_primary || machine_gun_selected_) && fire_pad_.now.held(kPadR1) && player_weapons_.spec().machine_guns)
        if (player_weapons_.fire_primary(now, muzzle, fwd, 0.02f, sfx_)) {
            if (vanquish_weapons) ++vanquish_shots_;
            // Hitscan vs AI (120 m cone; SWeaponManager_FirePrimary/ActActor_SpawnWeapon).
            // The demo driver aims like a player would: nearest live target in range.
            float best = 120.0f;
            AiCar* hit = nullptr;
            for (AiCar& a : ai_) {
                if (!a.live()) continue;
                // The demo driver also leads helicopters; a human aims the fixed forward
                // cone instead, which helis stay out of.
                if (!autodrive_ && a.driver->role() == AiRole::Heli) continue;
                const Vec3 q = a.driver->position() - muzzle;
                const float dist = length(q);
                if (dist > best) continue;
                if (autodrive_ || dot(q * (1.0f / dist), fwd) > 0.995f) {
                    best = dist;
                    hit = &a;
                }
            }
            if (hit) {
                if (vanquish_weapons) ++vanquish_hits_;
                const float dmg = 4.0f * (1.0f - best / 150.0f);
                hit->driver->weapons().apply_damage(dmg, 0);
                if (!hit->driver->weapons().alive()) {
                    message("Enemy destroyed!", 3.0f);
                    sfx_.push_back(
                        {"SFX_ExplosionTrans", hit->driver->position(), 1.0f});
                }
            }
        }
    // Boost gadget self-effect.
    if (player_weapons_.boost_now()) session_.trigger_player_boost();
}

void Mission::tick_ai(float now) {
    const bool vanquish = level_.desc().viv == "MIS4";
    const bool island = level_.desc().viv == "MIS13A";
    const bool road_contacts = (vanquish || paris_chase_ || island) && session_.kind() == PlayerKind::Car;
    const float ram_distance = road_contacts ? 3.4f : 4.5f;
    const Vec3 pp = session_.player_position();
    const bool paris_road_ai = paris_chase_ && !paris_lanes_.empty();
    if (paris_road_ai && (paris_pursuit_distance_.empty() || ticks_ % 12 == 0))
        update_paris_pursuit_routes(pp);
    if (vanquish && road_contacts) retire_vanquish_traffic(pp);
    const Vec3 pv = session_.player_forward() * session_.player_speed();
    std::vector<Vec3> blockers;
    blockers.push_back(pp);
    for (const AiCar& a : ai_) {
        if (!a.live() || a.driver->role() == AiRole::Heli) continue;
        blockers.push_back(a.driver->position());
    }
    int n = 0;
    ram_cooldown_ -= kDt;  // once per tick (not per car)
    for (AiCar& a : ai_) {
        if (!a.live()) continue;
        if (descent_controls_sub(a)) continue;
        if (island && a.driver->role() == AiRole::Parked) continue;
        if (paris_chase_ && a.roster_slot == 1) {
            tick_paris_van(a);
            continue;
        }
        // Paris roadblocks remain at their authored poses. They participate
        // in car contacts and damage without running the suspension solver.
        if (paris_chase_ && a.driver->role() == AiRole::Parked) continue;
        // Dormant until the player enters wake range (per-spawn AIEl wake). Helis stage
        // from their spawns the same way: scripted waves join as the player advances.
        const bool island_flight_pass = island && a.roster_slot >= 10 && a.roster_slot <= 12;
        if (!island_flight_pass && !a.driver->awake(pp)) {
            ++n;
            continue;
        }
        if (a.driver->role() == AiRole::Heli) {
            if (!a.flight_waypoints.empty()) {
                const Vec3 position = a.driver->position();
                if (length(a.flight_waypoints[a.flight_waypoint] - position) < 8.0f) {
                    ++a.flight_waypoint;
                    if (a.flight_waypoint == a.flight_waypoints.size() && island_flight_pass) {
                        a.active = false;
                        continue;
                    }
                    if (a.flight_waypoint == a.flight_waypoints.size())
                        a.flight_waypoint = std::min(a.flight_loop, a.flight_waypoints.size() - 1);
                }
                a.driver->set_heli_anchor(a.flight_waypoints[a.flight_waypoint]);
            } else if (!island_flight_pass) {
                const float t = now * 0.15f + float(n) * 2.1f;
                a.driver->set_heli_anchor(pp + Vec3{std::cos(t) * 55.0f, 22.0f, std::sin(t) * 55.0f});
            }
        } else if (!island && !paris_road_ai && a.lane_direction == 0 && !road_.empty() && !spine_.empty()) {
            // Route the AI along the walk, guarding teleport jumps (targets beyond 80 m
            // are section boundaries: keep the current node and push straight instead).
            // Monotonic route progress: search forward from the last known walk position
            // (never jump back to a parallel street across the block).
            if (a.walk < 0 || (n + ticks_) % 10 == 0) {
                const Vec3 ap = a.driver->position();
                const int from = a.walk < 0 ? 0 : std::max(0, a.walk - 2);
                const int until =
                    a.walk < 0 ? int(spine_.size()) : std::min(int(spine_.size()), from + 40);
                int best = from;
                float bd = 1e30f;
                for (int k = from; k < until; ++k) {
                    const Vec3 d = road_.node(std::size_t(spine_[k])).pos - ap;
                    const float q = dot(d, d);
                    if (q < bd) bd = q, best = k;
                }
                a.walk = best;
                const int t = spine_[std::min(spine_.size() - 1, std::size_t(best) + 3)];
                if (length(road_.node(std::size_t(t)).pos - ap) < 80.0f) a.node = t;
            }
            if (raced_) {
                // Lap counting for rivals: wrap past the finish re-arms at the spine head.
                const int si = spine_index(a.node);
                if (si == int(spine_.size()) - 1) a.lap_progress = 1.0f;
                if (a.lap_progress > 0 && si >= 0 && si < int(spine_.size()) / 4) {
                    ++a.lap;
                    a.lap_progress = 0;
                }
            }
        }
        std::optional<TrafficTarget> lane;
        if (paris_road_ai && a.driver->dyn() == AiDynamics::Car && a.driver->role() != AiRole::Parked)
            lane = paris_lane_target(a, pp);
        else if (a.lane_direction != 0) lane = vanquish_traffic_target(a, pp);
        else if (level_.desc().viv == "MIS4" && a.driver->role() == AiRole::Pursuer &&
                 a.driver->dyn() == AiDynamics::Car)
            lane = vanquish_pursuit_target(a, pp);
        else if (island && (a.roster_slot == 0 || a.roster_slot == 1))
            lane = island_compound_target(a);
        const AiEvents ev = a.driver->step(pp, pv, road_, a.node, session_.collision(), blockers, projectiles_,
                                          zones_, sfx_, now, lane ? &*lane : nullptr);
        if (ev.mg_hit) damage_player(2.0f, 0, "Machine gun fire");
        // Ram damage both ways, sharing the per-tick cooldown above.
        if (a.driver->role() != AiRole::Heli && ram_cooldown_ <= 0 &&
            !(road_contacts && a.driver->dyn() == AiDynamics::Car)) {
            const float d = length(a.driver->position() - pp);
            if (d < ram_distance) {
                ram_cooldown_ = 0.5f;
                damage_player(3.0f, 0, "Collision");
                if (!a.driver->weapons().apply_damage(3.0f, 0)) {
                } else if (!a.live()) {
                    message("Enemy destroyed!", 3.0f);
                }
            }
        }
        ++n;
    }
    // Car-car separation (the original resolves vehicle overlap in the contact solver;
    // without it pile-ups pin the player). Wrecks and parked cars are immovable.
    if (road_contacts) resolve_vanquish_car_contacts();
    auto separated = [&](AiCar& a, const Vec3& q, bool anchored) {
        if (!a.live() || a.driver->role() == AiRole::Heli || descent_controls_sub(a)) return;
        if (a.driver->role() == AiRole::Parked) return;
        const Vec3 d = a.driver->position() - q;
        const float dist = length(d);
        if (dist >= 4.2f || dist < 1e-3f) return;
        a.driver->nudge(d * ((4.2f - dist) / dist) * (anchored ? 1.0f : 0.5f));
    };
    for (AiCar& a : ai_)
        if (!road_contacts || a.driver->dyn() != AiDynamics::Car) separated(a, pp, true);
    for (std::size_t i = 0; i < ai_.size(); ++i)
        for (std::size_t j = i + 1; j < ai_.size(); ++j) {
            AiCar& a = ai_[i];
            AiCar& b = ai_[j];
            if (!a.live() || !b.live()) continue;
            if (a.driver->role() == AiRole::Heli || b.driver->role() == AiRole::Heli) continue;
            if (road_contacts && a.driver->dyn() == AiDynamics::Car && b.driver->dyn() == AiDynamics::Car) continue;
            const Vec3 d = a.driver->position() - b.driver->position();
            const float dist = length(d);
            if (dist >= 4.2f || dist < 1e-3f) continue;
            const Vec3 push = d * ((4.2f - dist) / dist * 0.5f);
            if (a.driver->role() != AiRole::Parked && !descent_controls_sub(a)) a.driver->nudge(push);
            if (b.driver->role() != AiRole::Parked && !descent_controls_sub(b)) b.driver->nudge(push * -1.0f);
        }
}

void Mission::retire_vanquish_traffic(const Vec3& player) {
    const auto civilian = [](const AiCar& actor) { return actor.active && actor.lane_direction != 0; };
    auto excess = std::ranges::count_if(ai_, civilian) - max_traffic_;
    for (auto& actor : ai_) {
        if (excess <= 0) break;
        if (civilian(actor) && length(actor.driver->position() - player) > 95.0f) {
            actor.active = false;
            --excess;
        }
    }
}

void Mission::resolve_vanquish_car_contacts() {
    auto is_car = [](const AiCar& actor) {
        return actor.active && actor.driver->dyn() == AiDynamics::Car;
    };
    auto fixed = [](const AiCar& actor) {
        return !actor.live() || actor.driver->role() == AiRole::Parked;
    };
    auto resolve = [](Vehicle& a, Vehicle& b, float share_a, float share_b) {
        const auto hit = car_contact(a, b);
        if (!hit) return 0.0f;
        const Vec3 normal = hit->outward;
        const float closing = std::max(0.0f, dot(b.body().velocity() - a.body().velocity(), normal));
        const Vec3 separation = normal * (hit->depth + 0.02f);
        const Vec3 brake = normal * closing;
        a.resolve_car_contact(separation * share_a, brake * share_a);
        b.resolve_car_contact(separation * -share_b, brake * -share_b);
        return closing;
    };
    Vehicle& player = session_.vehicle();
    for (AiCar& actor : ai_) {
        if (!is_car(actor)) continue;
        const float share = fixed(actor) ? 1.0f : 0.65f;
        const float closing = resolve(player, actor.driver->vehicle(), share, 1.0f - share);
        if (closing > 2.0f && ram_cooldown_ <= 0.0f) {
            ram_cooldown_ = 0.42f;
            sfx_.push_back({"SFX_ScrapeMetal", player.body().position(), 0.72f});
            if (closing > 8.0f)
                damage_player(std::min(4.0f, closing * 0.12f), 0, "Collision");
        }
    }
    for (auto a = ai_.begin(); a != ai_.end(); ++a) {
        if (!is_car(*a)) continue;
        for (auto b = a + 1; b != ai_.end(); ++b) {
            if (!is_car(*b) || (fixed(*a) && fixed(*b))) continue;
            const float share = fixed(*a) ? 0.0f : fixed(*b) ? 1.0f : 0.5f;
            resolve(a->driver->vehicle(), b->driver->vehicle(), share, 1.0f - share);
        }
    }
}

void Mission::set_vanquish_actor(int slot, AiRole role, bool active) {
    const auto actor = std::ranges::find(ai_, slot, &AiCar::roster_slot);
    if (actor == ai_.end()) return;
    actor->active = active;
    actor->driver->set_role(role);
}

void Mission::finish_vanquish_bridge_encounter() {
    // The bridge transition's element 268 changes which police are present.
    for (int slot : {2, 32}) set_vanquish_actor(slot, AiRole::Parked, false);
    for (int slot : {15, 16, 18}) set_vanquish_actor(slot, AiRole::Parked);
}

void Mission::tick_vanquish_script(const Vec3& previous) {
    if (ticks_ == 0) objective_ = "Rendezvous with Q at the extraction point.";

    const Vec3 pos = session_.player_position();
    const Vec3 step = pos - previous;
    const float distance_squared = dot(step, step);
    std::erase_if(vanquish_triggers_, [&](const Trigger& trigger) {
        // Use a swept check for thin or brief volumes. A safety reposition
        // only tests its destination and cannot fire events in between.
        Vec3 nearest = pos;
        if (distance_squared > 1e-6f && distance_squared < 25.0f) {
            const float t = std::clamp(dot(trigger.pos - previous, step) / distance_squared, 0.0f, 1.0f);
            nearest = previous + step * t;
        }
        const Vec3 offset = nearest - trigger.pos;
        if (dot(offset, offset) > trigger.radius * trigger.radius) return false;
        // Default difficulty's EChangeMaxTraffic events on the public road.
        if (trigger.element == kVanquishMarketTraffic) max_traffic_ = 3;
        if (trigger.element == kVanquishEndTraffic) max_traffic_ = 0;
        // With the script running, its stage 11 runs the extraction and the finale on the lake.
        if (trigger.element == kVanquishExtractionTrigger && !script_) begin_vanquish_extraction();
        if (trigger.element == 239) {
            objective_ = "Rendezvous with Q at the extraction point";
            message("Follow the road to the bridge", 5.0f);
        }
        if (trigger.element == 287) {
            objective_ = "Evade Drake's pursuing forces";
            message(objective_, 5.0f);
        }
        if (trigger.element == kVanquishSmokeObjective && session_.car() == level_.desc().player_car) {
            player_weapons_.add_gadget(GadgetKind::Smoke);
            objective_ = "Evade local police using non-lethal means";
            sfx_.push_back({"SFX_par_smkscrnInit", trigger.pos, 0.8f});
            message("Use your Q-Smoke to shake pursuers", 5.0f);
        }
        // With the script running, its own events bring the actors on and play the radio lines.
        if (script_) return true;
        for (const auto& cue : kVanquishActorCues) {
            if (cue.element == trigger.element) set_vanquish_actor(cue.slot, cue.role, cue.visible);
        }
        const auto radio = std::ranges::find(kVanquishRadioCues, trigger.element, &VanquishRadioCue::element);
        if (radio != std::end(kVanquishRadioCues) && vanquish_radio_once(radio->stream))
            sfx_.push_back({std::string(radio->stream), trigger.pos, 1.0f, true});
        return true;
    });
}

// A pursuing car keeps to the road. It steers at the point of the mission's road walk a few nodes on from
// where it is, towards the player's place on that walk, and only turns straight at the player once it is
// close with nothing in between. A car that has got ahead keeps going at 0.6 of the player's speed and lets
// him catch up, as the original's pursue mode does on a route (AIGroundVehicle::DoAttackMode 0x12e808); the
// catch-up speeds are the port's. Before this the car drove in a straight line at the player from wherever it
// was, which on a mountain road meant into the nearest wall.
std::optional<TrafficTarget> Mission::vanquish_pursuit_target(const AiCar& car, const Vec3& player) {
    if (spine_.empty() || car.walk < 0 || !car.driver) return std::nullopt;
    const Vec3 at = car.driver->position();
    const Vec3 gap = player - at;
    const float distance = length(gap);
    if (distance < 30.0f && std::abs(gap[1]) < 4.0f) {
        SegmentHit wall;
        const Vec3 eye = at + Vec3{0, 1.0f, 0};
        if (!session_.collision().segment_hit(eye, player + Vec3{0, 1.0f, 0}, wall) || wall.t > 0.97f)
            return std::nullopt;   // close and in the clear: ram
    }
    const int last = int(spine_.size()) - 1;
    const bool ahead = car.walk > player_walk_ + 2;
    const int step = car.walk <= player_walk_ || ahead ? 2 : -2;
    const int to = std::clamp(car.walk + step, 0, last);
    const Vec3 aim = road_.node(std::size_t(spine_[std::size_t(to)])).pos;
    const float player_speed = std::abs(session_.player_speed());
    const float speed = ahead ? std::max(8.0f, 0.6f * player_speed)
                              : std::clamp(player_speed * 1.15f + std::min(distance * 0.12f, 14.0f), 16.0f, 52.0f);
    Vec3 heading = aim - at;
    heading[1] = 0;
    const float span = length(heading);
    if (span < 1.0f) return std::nullopt;
    return TrafficTarget{aim, heading * (1.0f / span), speed, true};
}

// PBondCar's damage tally for police cars (0x187608): the damage dealt to a car whose attributes say
// IS_POLICE adds up, and past 499 points programmer event 2 is raised, which the script answers with M's
// line and EPlayerLose. Here the tally is the health the car has lost, scaled to its record's health.
void Mission::tick_vanquish_police() {
    if (state_ != MissionState::Running) return;
    for (AiCar& car : ai_) {
        if (!car.police || !car.driver || !car.active) continue;
        const float health = std::max(0.0f, car.driver->weapons().health());
        if (car.last_health >= 0 && health < car.last_health) car.harm += car.last_health - health;
        car.last_health = health;
        const AiElement* element = script_scene_ ? script_scene_->ai().element(car.roster_slot) : nullptr;
        const float record = element && element->health > 0 ? element->health : 750.0f;
        const float limit = std::min(1.0f, 499.0f / record) * car.driver->weapons().max_health();
        if (car.harm <= limit && health > 0) continue;
        car.harm = 0;
        car.police = false;   // counted once
        if (script_) {
            script_->raise_programmer_event(2);
        } else {
            state_ = MissionState::Lost;
            banner_ = "MISSION FAILED";
            hud_.lost = true;
            hud_.banner = banner_;
            sfx_.push_back({std::string(kVanquishFailureRadio), session_.player_position(), 1.0f, true});
        }
    }
}

void Mission::tick_q_smoke() {
    hud_.gadget_smoke = player_weapons_.gadget_count(GadgetKind::Smoke);
    hud_.smoke_available = hud_.gadget_smoke > 0 && !paris_emp_available_;
    if (hud_.smoke_time <= 0.0f) return;
    hud_.smoke_time = std::max(0.0f, hud_.smoke_time - kDt);
    if (clock_ < smoke_emit_at_) return;
    smoke_emit_at_ = clock_ + 0.18f;
    // Drop overlapping clouds behind the moving car so the route stays obscured
    // after it leaves. The launch plume comes from WeaponSet::fire_gadget.
    const Vec3 rear = session_.player_position() - session_.player_forward() * 4.0f;
    zones_.push_back({.pos = rear, .radius = 9.0f, .life = 8.0f,
                      .kind = GadgetKind::Smoke, .from_player = true});
}

void Mission::vanquish_smoke_hit(AiCar& actor) {
    if (actor.smoke_evaded || actor.driver->role() != AiRole::Pursuer ||
        std::ranges::find(kVanquishSmokeTargets, actor.roster_slot) == std::end(kVanquishSmokeTargets)) return;
    actor.smoke_evaded = true;
    // The original SMOKED rule switches these actors to another controller.
    // Let the blinded car peel away instead of returning to its pursuit after the cloud clears.
    actor.driver->set_role(AiRole::Fleeing);
    if (hud_.bond_tokens > 0) return;
    ++hud_.bond_tokens;
    message("Non-Lethal Bonus", 2.4f);
    sfx_.push_back({std::string(kVanquishBondSting), actor.driver->position(), 1.0f, true});
}

void Mission::update_vanquish_lock() {
    const Vec3 pos = session_.player_position();
    const Vec3 forward = session_.player_forward();
    int best = -1;
    float best_score = 1e9f;
    for (std::size_t i = 0; i < ai_.size(); ++i) {
        const AiCar& actor = ai_[i];
        if (!actor.live()) continue;
        const AiRole role = actor.driver->role();
        // Police cars are never offered as a target: they are not enemies (their elements lack the enemy
        // flag), and harming one fails the mission.
        if (actor.police) continue;
        if (!vanquish_finale_target(actor) && role != AiRole::Pursuer) continue;
        const Vec3 offset = actor.driver->position() - pos;
        const float distance = length(offset);
        const bool held = vanquish_lock_ == int(i);
        if (distance < 0.1f || distance > (held ? 210.0f : 185.0f)) continue;
        // The target has to be on screen: inside the camera's view, with a little slack to keep a lock
        // already held. What the original requires for a lock was not read; this is the port's rule.
        {
            const CameraPose& camera = session_.camera_pose();
            const auto unit_of = [](const Vec3& v) { return v * (1.0f / std::max(length(v), 1e-5f)); };
            const Vec3 look = unit_of(camera.target - camera.eye);
            const Vec3 side = unit_of(cross(camera.up, look)), top = cross(look, side);
            const Vec3 to = actor.driver->position() + Vec3{0, 0.55f, 0} - camera.eye;
            const float depth = dot(to, look), slack = held ? 1.15f : 0.92f;
            const float half_y = std::tan(0.5f * camera.fovy), half_x = half_y * (16.0f / 9.0f);
            if (depth < 1.0f || std::abs(dot(to, side)) > depth * half_x * slack ||
                std::abs(dot(to, top)) > depth * half_y * slack) continue;
        }
        // Among targets on screen, nearer and more central wins.
        const float score = distance + (1.0f - dot(forward, offset) / distance) * 22.0f - (held ? 18.0f : 0.0f);
        if (score < best_score) {
            best = int(i);
            best_score = score;
        }
    }
    vanquish_lock_ = best;
}

std::optional<Vec3> Mission::vanquish_missile_target() const {
    if (machine_gun_selected_ || player_weapons_.selected() != SecondaryKind::Missiles ||
        vanquish_lock_ < 0 || !ai_[std::size_t(vanquish_lock_)].live())
        return std::nullopt;
    return ai_[std::size_t(vanquish_lock_)].driver->position() + Vec3{0, 0.55f, 0};
}

void Mission::guide_vanquish_missile(Projectile& missile) const {
    missile.loft_time += kDt;
    if (missile.loft_time < 0.24f) return;
    const float current_speed = length(missile.vel);
    const Vec3 heading = missile.vel * (1.0f / std::max(0.1f, current_speed));
    Vec3 desired{heading[0], missile.loft_time < 0.85f ? 0.08f : -0.20f, heading[2]};
    float target_distance = 100.0f;
    if (missile.lock_target >= 0) {
        const auto& actor = ai_[std::size_t(missile.lock_target)];
        if (actor.live()) {
            const Vec3 aim = actor.driver->position() + Vec3{0, 0.45f, 0};
            target_distance = length(aim - missile.pos);
            const float lead = std::min(0.55f, target_distance / 170.0f);
            desired = aim + actor.driver->forward() * (actor.driver->speed() * lead) - missile.pos;
        }
    }
    const float desired_length = length(desired);
    if (desired_length < 0.1f) return;
    const Vec3 turn = heading * 0.85f + desired * (0.15f / desired_length);
    const float speed_limit = std::clamp(target_distance * 2.7f, 34.0f, 86.0f);
    const float speed = std::min(speed_limit, current_speed + 140.0f * kDt);
    missile.vel = turn * (speed / length(turn));
}

void Mission::tick_weapons(float now) {
    // Projectiles: homing steer, world impact, car hits, blast.
    for (std::size_t i = 0; i < projectiles_.size();) {
        Projectile& p = projectiles_[i];
        if (descent_ && p.kind == SecondaryKind::RemoteTorpedoes && now < descent_->torpedo_handoff_at) {
            ++i;
            continue;
        }
        p.life -= kDt;
        // Homing (missiles/torpedoes track the other side).
        if (p.island_guidance && p.life > 0 && p.homing) {
            std::optional<Vec3> target;
            if (p.sentinel_target >= 0) {
                const auto tower = std::size_t(p.sentinel_target);
                if (island_sentinel_raised(tower)) target = island_defenses_[tower].pivot;
            } else if (p.lock_target >= 0) {
                const AiCar& actor = ai_[std::size_t(p.lock_target)];
                if (actor.live()) {
                    const Vec3 center = actor.driver->position();
                    const float lead = std::min(0.28f, length(center - p.pos) / 150.0f);
                    target = center + actor.driver->forward() * (actor.driver->speed() * lead);
                }
            }
            if (target) {
                const Vec3 to = *target - p.pos;
                const float distance = length(to);
                const float speed = length(p.vel);
                if (distance > 0.01f && speed > 0.01f) {
                    const Vec3 velocity = p.vel + (to * (speed / distance) - p.vel) * (6.0f * kDt);
                    p.vel = velocity * (speed / std::max(0.01f, length(velocity)));
                }
            }
        } else if (p.loft_time >= 0.0f && p.life > 0) {
            guide_vanquish_missile(p);
        } else if (p.homing && p.life > 0) {
            Vec3 target{};
            bool have = false;
            if (p.from_player) {
                float best = 1e30f;
                for (const AiCar& a : ai_) {
                    if (!a.live() || a.driver->role() == AiRole::Heli) continue;
                    const float d = length(a.driver->position() - p.pos);
                    if (descent_ && p.kind == SecondaryKind::Torpedoes) {
                        const Vec3 toward = a.driver->position() - p.pos;
                        const float speed = length(p.vel);
                        SegmentHit obstruction;
                        if (d > 160.0f || dot(toward, p.vel) < 0.90f * d * speed ||
                            session_.collision().segment_hit(p.pos, a.driver->position(), obstruction)) continue;
                    }
                    if (d < best) {
                        best = d;
                        target = a.driver->position();
                        have = true;
                    }
                }
            } else {
                target = session_.player_position();
                have = true;
            }
            if (have) {
                const float spd = length(p.vel);
                Vec3 want = target - p.pos;
                const float wl = length(want);
                if (wl > 1.0f && spd > 1.0f) {
                    want = want * (spd / wl);
                    // Torpedoes turn harder than missiles (45 m/s vs agile diving subs needs ~5 m
                    // radius; 3/s gives ~15 m and overshoots past them).
                    const float turn = p.kind == SecondaryKind::Torpedoes ? 9.0f : 3.0f;
                    Vec3 v = p.vel + (want - p.vel) * std::min(1.0f, turn * kDt);
                    p.vel = v * (spd / length(v));
                }
            }
        }
        Vec3 next = p.pos + p.vel * kDt;
        SegmentHit h;
        bool dead = p.life <= 0;
        if (!dead && session_.collision().segment_hit(p.pos, next, h)) {
            next = h.point;
            dead = true;
        }
        const bool underwater_torpedo = p.kind == SecondaryKind::Torpedoes || p.kind == SecondaryKind::RemoteTorpedoes;
        if (p.life > 0 && p.from_player && underwater_torpedo && descent_) {
            detect_wreck_torpedo(p.pos, next);
            if (hit_descent_grid(p.pos, next) || hit_descent_mine(p.pos, next)) dead = true;
        }
        if (p.life > 0 && p.from_player && p.kind == SecondaryKind::Missiles &&
            hit_island_sentinel(next, dead ? p.blast : 0.0f, p.damage))
            dead = true;
        // Car hits (2.6 m spheres).
        auto test_car = [&](const Vec3& q) { return length(q - next) < 2.6f + p.blast * 0.2f; };
        const bool enemy_rocket = !p.from_player &&
            (p.kind == SecondaryKind::Rockets || p.kind == SecondaryKind::Missiles);
        const float enemy_scale = enemy_rocket ? enemy_rocket_damage_scale_ : 0.60f;
        bool hit_player = false;
        if (!dead && !p.from_player && test_car(session_.player_position())) {
            damage_player(p.damage * enemy_scale, 0, "Enemy fire");
            hit_player = true;
            dead = true;
        }
        const AiCar* direct_hit = nullptr;
        if (!dead && p.from_player && (p.loft_time < 0.0f || p.loft_time >= 0.24f)) {
            for (AiCar& a : ai_) {
                if (!a.live()) continue;
                const Vec3 q = a.driver->position();
                if (test_car(q)) {
                    direct_hit = &a;
                    if (p.loft_time >= 0.0f || (descent_ && underwater_torpedo)) ++vanquish_hits_;
                    if (!a.driver->weapons().apply_damage(p.damage, 0)) {
                    } else if (!a.live()) {
                        message("Enemy destroyed!", 3.0f);
                        sfx_.push_back({"SFX_ExplosionTrans", q, 1.0f});
                    }
                    dead = true;
                    break;
                }
            }
        }
        if (dead) {
            if (p.blast > 0) {
                // Splash (Explosion allocator path): damage every car in radius with falloff.
                auto blast_car = [&](const Vec3& q, bool player, AiCar* ai) {
                    const float d = length(q - next);
                    if (d > p.blast + 2.6f) return;
                    const float dmg = p.damage * (1.0f - d / (p.blast + 2.6f));
                    if (player) {
                        const float scale = p.from_player && p.loft_time >= 0.0f ? 0.20f : enemy_scale;
                        damage_player(dmg * scale, 0, "Blast");
                    }
                    else if (ai && !ai->driver->weapons().apply_damage(dmg, 0)) {
                    } else if (ai && !ai->driver->weapons().alive()) {
                        message("Enemy destroyed!", 3.0f);
                    }
                };
                // A direct hit already accounted for the explosion on the car.
                if (!(hit_player && (enemy_rocket || (descent_ && underwater_torpedo))))
                    blast_car(session_.player_position(), true, nullptr);
                for (AiCar& a : ai_) {
                    if (!a.live() || a.driver->role() == AiRole::Heli) continue;
                    if (descent_ && underwater_torpedo && &a == direct_hit) continue;
                    blast_car(a.driver->position(), false, &a);
                }
                sfx_.push_back({"SFX_ExplosionTrans", next, 1.0f});
            }
            projectiles_[i] = projectiles_.back();
            projectiles_.pop_back();
        } else {
            p.pos = next;
            ++i;
        }
    }
    // Zones decay; EMP applies on contact; mines detonate on proximity.
    for (std::size_t i = 0; i < zones_.size();) {
        HazardZone& z = zones_[i];
        z.life -= kDt;
        auto inside = [&](const Vec3& q) { return length(q - z.pos) < z.radius; };
        if (z.kind == GadgetKind::Emp && z.life > 0) {
            if (inside(session_.player_position()) && !z.from_player) {
                player_weapons_.emp_hit(4.0f);
                message("EMP hit! Controls failing!", 3.0f);
            }
            for (AiCar& a : ai_) {
                if (!a.live() || a.driver->role() == AiRole::Heli) continue;
                if (inside(a.driver->position()) && z.from_player) {
                    a.driver->weapons().emp_hit(4.0f);
                    if (paris_chase_ && a.roster_slot == 1 && paris_van_disabled_at_ < 0) {
                        paris_van_disabled_at_ = ticks_;
                        objective_ = "Bomb van disabled";
                        message(objective_, 3.0f);
                    }
                }
            }
        } else if (z.kind == GadgetKind::Mine && z.life > 0) {
            // EDropMine: detonate under the first enemy (or the player, for AI mines).
            bool boom = false;
            for (AiCar& a : ai_) {
                if (!a.live() || a.driver->role() == AiRole::Heli) continue;
                if (z.from_player && a.driver->role() == AiRole::Traffic) continue;  // no friendly fire
                if (inside(a.driver->position())) {
                    a.driver->weapons().apply_damage(60.0f, 0);
                    if (!a.live()) message("Enemy destroyed!", 3.0f);
                    boom = true;
                    break;
                }
            }
            if (!boom && !z.from_player && inside(session_.player_position())) {
                damage_player(60.0f, 0, "Mine");
                boom = true;
            }
            if (boom) {
                sfx_.push_back({"SFX_ExplosionTrans", z.pos, 1.0f});
                z.life = 0;
            }
        } else if (z.kind == GadgetKind::Smoke || z.kind == GadgetKind::Oil) {
            const bool q_smoke = z.from_player && z.kind == GadgetKind::Smoke &&
                                 (level_.desc().viv == "MIS4" || paris_chase_);
            if (!q_smoke && z.kind == GadgetKind::Smoke && inside(session_.player_position()))
                message("In smoke!", 1.0f);
            for (AiCar& a : ai_) {
                if (!a.live() || a.driver->role() == AiRole::Heli) continue;
                if (inside(a.driver->position())) {
                    if (z.kind == GadgetKind::Smoke) a.driver->weapons().in_smoke = true;
                    if (z.kind == GadgetKind::Oil) a.driver->weapons().in_oil = true;
                    if (q_smoke && !paris_chase_) vanquish_smoke_hit(a);
                }
            }
        }
        if (z.life <= 0) {
            zones_[i] = zones_.back();
            zones_.pop_back();
        } else {
            ++i;
        }
    }
}

void Mission::tick_pickups_zones(float dt) {
    const Vec3 pp = session_.player_position();
    const bool island = level_.desc().viv == "MIS13A";
    for (Pickup& p : pickups_) {
        if (p.respawn > 0) {
            p.respawn -= dt;
            continue;
        }
        if (length(p.pos - pp) > 5.0f) continue;
        p.respawn = descent_ || island ? std::numeric_limits<float>::infinity() : 20.0f;
        const std::string& k = p.kind;
        if ((descent_ || island) && k == "bonus") {
            ++hud_.bond_tokens;
            sfx_.push_back({std::string(kVanquishBondSting), p.pos, 1.0f, true});
            message("Picked up a 007 token", 2.0f);
            continue;
        }
        if (descent_ && (k == "torpedo" || k == "missiles")) player_weapons_.add_ammo(SecondaryKind::Torpedoes, 6);
        else if (k == "missiles") player_weapons_.add_ammo(SecondaryKind::Missiles, 6);
        else if (k == "rockets") player_weapons_.add_ammo(SecondaryKind::Rockets, 6);
        else if (k == "cannon") player_weapons_.add_ammo(SecondaryKind::Cannon, 20);
        else if (k == "health") player_weapons_.repair(30.0f);
        else if (k == "shield") {
            if (island) player_weapons_.grant_armor();
            else player_weapons_.shield(8.0f);
        }
        else if (k == "smoke") player_weapons_.add_gadget(GadgetKind::Smoke);
        else if (k == "oil") player_weapons_.add_gadget(GadgetKind::Oil);
        else if (k == "emp") player_weapons_.add_gadget(GadgetKind::Emp);
        else if (k == "mines") player_weapons_.add_gadget(GadgetKind::Mine);
        else if (k == "boost") {
            player_weapons_.add_gadget(GadgetKind::Boost);
            session_.trigger_player_boost();
        } else player_weapons_.add_ammo(SecondaryKind::Missiles, 4);
        message(island && k == "shield" ? "Picked up Armor" : "Picked up " + k + "!", 2.0f);
        sfx_.push_back({"SFX_PowerUpTrans", p.pos, 0.8f});
    }
}

Vec3 Mission::next_checkpoint() const {
    if (gates_.empty()) return session_.player_position();
    return gates_.front().pos;
}

float Mission::route_progress() const {
    if (spine_.empty() || player_walk_ < 0) return 0;
    return std::min(1.0f, float(player_walk_) / float(spine_.size() - 1));
}
Mission::PlayerDebug Mission::player_debug() const {
    PlayerDebug d;
    d.pos = session_.player_position();
    d.target = last_target_;
    d.speed = session_.player_speed();
    const Vec3 pf = session_.player_forward();
    d.yaw = std::atan2(pf[0], pf[2]) * 57.29578f;
    const float want = yaw_between(d.pos, d.target) * 57.29578f;
    float e = want - d.yaw;
    while (e > 180.0f) e -= 360.0f;
    while (e < -180.0f) e += 360.0f;
    d.d0 = e;
    d.walk = player_walk_;
    d.kturn = kturning_;
    d.rolling = rolling_;
    d.braking = braking_;
    return d;
}

void Mission::tick_objectives(float now) {
    if (state_ != MissionState::Running || paris_chase_) return;
    if (descent_) return;  // Deep Descent progresses through authored events, not race gates.
    if (level_.desc().viv == "MIS13A" && session_.car() == level_.desc().player_car) return;
    if (level_.desc().viv == "MIS4" && script_) {
        // The script's own countdown: timer 0, set by difficulty (301, 271 or 241 s) and started at the
        // first trigger. Its rules play the one-minute warning and end the mission when it runs out.
        hud_.time_remaining = std::max(0.0f, script_->timer_seconds(0));
        return;
    }
    if (level_.desc().viv == "MIS4") {
        hud_.time_remaining = std::max(0.0f, kVanquishTimeLimit - now);
        if (ticks_ == int((kVanquishTimeLimit - 60.0f) / kDt))
            sfx_.push_back({std::string(kVanquishHurryRadio), session_.player_position(), 1.0f, true});
        if (hud_.time_remaining <= 0.0f) {
            state_ = MissionState::Lost;
            banner_ = "MISSION FAILED - time expired";
            hud_.lost = true;
            hud_.banner = banner_;
            sfx_.push_back({std::string(kVanquishFailureRadio), session_.player_position(), 1.0f, true});
        }
        return;
    }
    if (spine_.empty()) {
        for (const AiCar& a : ai_) {
            if (!a.live()) continue;
            if (a.driver->role() == AiRole::Traffic || a.driver->role() == AiRole::Parked) continue;
            return;  // hunters remain
        }
        state_ = MissionState::Won;
        banner_ = "MISSION COMPLETE - base defences destroyed!";
        hud_.won = true;
        hud_.banner = banner_;
        return;
    }
    if (gates_.empty() || spine_.empty()) return;
    player_node_ = road_.nearest(session_.player_position());
    // Gates clear only by physically entering the trigger volume, in order. Walk-index
    // proximity never clears (recoveries/teleports advance the walk without driving).
    while (!gates_.empty()) {
        const Gate& g = gates_.front();
        if (length(g.pos - session_.player_position()) < g.radius) {
            gates_.erase(gates_.begin());
            if (!gates_.empty()) {
                message("Checkpoint!", 2.0f);
                sfx_.push_back({"SFX_CheckPoint", session_.player_position(), 1.0f});
            }
        } else {
            break;
        }
    }
    if (gates_.empty()) {
        if (raced_) {
            ++player_lap_;
            hud_.lap = player_lap_ + 1;
            if (player_lap_ >= laps_) {
                state_ = MissionState::Won;
                banner_ = "MISSION COMPLETE - race won!";
            } else {
                // Re-arm the walk for the next lap (positions, like construction, plus the
                // lap-closing finish).
                spine_ = road_.walk_from(player_node_, data_.road);
                if (spine_.size() >= 6) spine_.push_back(spine_.front());
                player_walk_ = -1;
                for (AiCar& a : ai_) a.walk = -1;
                build_gates();
                message("Lap " + std::to_string(player_lap_ + 1) + "!", 3.0f);
            }
            hud_.laps = laps_;
        } else {
            state_ = MissionState::Won;
            banner_ = "MISSION COMPLETE";
        }
        hud_.won = state_ == MissionState::Won;
        hud_.banner = banner_;
    }
}

Mat4 Mission::ai_body_matrix(std::size_t i) const {
    const AiCar& actor = ai_[i];
    if (descent_ && actor.roster_slot == 3 && descent_->chase_sub_matrix) return *descent_->chase_sub_matrix;
    if (const auto pose = paris_van_scene_pose(actor)) return *pose;
    return actor.driver->body_matrix();
}

Mat4 Mission::ai_wheel_matrix(std::size_t i, int wheel) const {
    // Same hub math as DriveSession::wheel_matrix (suspension attach + steer + spin).
    const AiCar& a = ai_[i];
    if (a.driver->dyn() != AiDynamics::Car) return a.driver->body_matrix();
    const Vehicle& v = a.driver->vehicle();
    const WheelPose& p = v.wheels()[std::size_t(wheel)];
    const auto* actors = paris_intro_ && paris_intro_->active() ? &paris_intro_->actors() : nullptr;
    const ParisIntro::Actor* staged = nullptr;
    if (actors) {
        const auto match = std::ranges::find(*actors, a.roster_slot, &ParisIntro::Actor::roster_slot);
        if (match != actors->end() && match->visible) staged = &*match;
    }
    Mat4 m = mul(staged ? staged->pose : ai_body_matrix(i), translation(v.wheel_hub(std::size_t(wheel))));
    if (wheel < 2 && !staged) m = mul(m, rot_y(p.steer_angle));
    const float spin = staged ? staged->distance_travelled / v.params().wheel_radius : p.spin_phase * 6.2831853f;
    const float c = std::cos(spin), s = std::sin(spin);
    const Mat4 rx{1, 0, 0, 0, 0, c, s, 0, 0, -s, c, 0, 0, 0, 0, 1};
    return mul(m, rx);
}

Mat4 Mission::heli_matrix(const AiDriver& heli) const {
    const float c = std::cos(heli.heli_yaw()), s = std::sin(heli.heli_yaw());
    const Vec3 p = heli.heli_pos();
    return {c, 0, -s, 0, 0, 1, 0, 0, s, 0, c, 0, p[0], p[1], p[2], 1};
}

std::vector<SoundEvent> Mission::drain_sfx() {
    std::vector<SoundEvent> out;
    out.swap(sfx_);
    return out;
}
int Mission::spine_index(int node) const {
    for (std::size_t i = 0; i < spine_.size(); ++i)
        if (spine_[i] == node) return static_cast<int>(i);
    return -1;
}

}  // namespace nf::driving

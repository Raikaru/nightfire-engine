#include "driving/drive_session.hpp"

#include <algorithm>
#include <cmath>
#include <optional>
#include <vector>

namespace nf::driving {

namespace {

// Part 0 of a vehicle model is the exterior shell. The Vanquish keeps its roof/glass panels and bonnet in
// separate parts (0x0D, 0x0E, 0x13); wheels are recognised by shape (see `is_wheel`).
constexpr int kBodyPart = 0x00;
constexpr int kVanquishExtraParts[] = {0x0D, 0x0E, 0x13};
// The exterior bind poses also place the bonnet, boot lid, mirrors, front
// grille, number plate and both exhausts. Keep the seats behind the glazing.
constexpr int kVanquishExterior[] = {0, 3, 0x0a, 0x0b, 0x0e, 0x11, 0x12, 0x21, 0x28, 0x29};

// A wheel part is a small, roughly round mesh centred on the model origin (wheel-local space): extents
// about the wheel diameter in Y and Z, a tyre width in X.
bool is_wheel(const SceneMesh& m) {
    Vec3 size{}, centre{};
    for (int a = 0; a < 3; ++a) size[a] = m.max[a] - m.min[a], centre[a] = (m.max[a] + m.min[a]) / 2;
    return std::abs(centre[0]) < 0.1f && std::abs(centre[1]) < 0.1f && std::abs(centre[2]) < 0.1f && size[1] > 0.4f &&
           size[1] < 1.6f && std::abs(size[1] - size[2]) < 0.15f * size[1] && size[0] > 0.1f && size[0] < 0.7f;
}

Mat4 translation(const Vec3& t) { return {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, t[0], t[1], t[2], 1}; }

// Rotation about the Y axis (yaw) and X axis (roll of a wheel), column-major.
Mat4 rot_y(float a) {
    const float c = std::cos(a), s = std::sin(a);
    return {c, 0, -s, 0, 0, 1, 0, 0, s, 0, c, 0, 0, 0, 0, 1};
}
Mat4 rot_x(float a) {
    const float c = std::cos(a), s = std::sin(a);
    return {1, 0, 0, 0, 0, c, s, 0, 0, -s, c, 0, 0, 0, 0, 1};
}
Mat4 rot_z(float a) {
    const float c = std::cos(a), s = std::sin(a);
    return {c, s, 0, 0, -s, c, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
}

Mat4 read_bind(Bytes record) {
    Mat4 bind{};
    for (std::size_t j = 0; j < bind.size(); ++j) bind[j] = load<float>(record, j * 4);
    bind[3] = bind[7] = bind[11] = 0.0f;
    bind[15] = 1.0f;
    return bind;
}

void finish_island_glass(SceneMesh& mesh) {
    std::vector<MeshBatch> panes;
    for (const auto& source : mesh.batches) {
        if (source.shape != "bdrk") continue;
        std::array<MeshBatch, 3> split;
        for (std::size_t offset = 0; offset + 2 < source.indices.size(); offset += 3) {
            const auto point = [&](std::size_t corner) {
                const auto& v = source.vertices[source.indices[offset + corner]];
                return Vec3{v.pos[0], v.pos[1], v.pos[2]};
            };
            const Vec3 a = point(0);
            const Vec3 normal = cross(point(1) - a, point(2) - a);
            // Each side pane has a predominantly lateral normal. The
            // windshield and rear glass come from separate source parts.
            const std::size_t index = std::abs(normal[0]) > std::abs(normal[1]) ? (normal[0] > 0 ? 1 : 2) : 0;
            auto& pane = split[index];
            pane.indices.insert(pane.indices.end(), source.indices.begin() + offset, source.indices.begin() + offset + 3);
            pane.reflection_normal += normal;
        }
        for (auto& pane : split) {
            if (pane.indices.empty()) continue;
            pane.shape = source.shape;
            pane.vertices = source.vertices;
            pane.finish = VehicleFinish::Glass;
            pane.reflection_normal = vnormalized(pane.reflection_normal);
            panes.push_back(std::move(pane));
        }
    }
    mesh.batches = std::move(panes);
}

Mat4 wake_pose(Bytes record) {
    const Vec3 point{load<float>(record, 0), load<float>(record, 4), load<float>(record, 8)};
    const nf::Quat rotation{load<float>(record, 32), load<float>(record, 36),
                            load<float>(record, 40), load<float>(record, 44)};
    return quat_trans_to_mat(rotation, point);
}

std::optional<Vec3> swept_prop_contact(const TrackSmackable& prop, const Axes& car, const Vec3& half,
                                      const Vec3& from, const Vec3& to) {
    const Mat4& m = prop.placement;
    const Vec3 center = transform_point(m, (prop.bounds_min + prop.bounds_max) * 0.5f);
    const Vec3 prop_half = (prop.bounds_max - prop.bounds_min) * 0.5f;
    const Vec3 relative = from - center, travel = to - from;
    const std::array<Vec3, 3> prop_axes{{{m[0], m[1], m[2]}, {m[4], m[5], m[6]}, {m[8], m[9], m[10]}}};
    const std::array<Vec3, 3> car_axes{car.right, car.up, car.forward};
    float enter = 0, leave = 1;
    // Sweep the Aston's body box against the authored prop box. The car and
    // edge-crossing axes prevent early hits on corners of rotated furniture.
    const auto overlap = [&](const Vec3& axis) {
        if (dot(axis, axis) < 1e-10f) return true;
        float radius = 0;
        for (int i = 0; i < 3; ++i)
            radius += std::abs(dot(car_axes[i], axis)) * half[i] + std::abs(dot(prop_axes[i], axis)) * prop_half[i];
        const float start = dot(relative, axis), delta = dot(travel, axis);
        if (std::abs(delta) < 1e-6f) return std::abs(start) <= radius;
        const float a = (-radius - start) / delta, b = (radius - start) / delta;
        enter = std::max(enter, std::min(a, b));
        leave = std::min(leave, std::max(a, b));
        return enter <= leave;
    };
    for (const Vec3& axis : prop_axes)
        if (!overlap(axis)) return std::nullopt;
    for (const Vec3& axis : car_axes) {
        if (!overlap(axis)) return std::nullopt;
        for (const Vec3& prop_axis : prop_axes)
            if (!overlap(cross(axis, prop_axis))) return std::nullopt;
    }
    const Vec3 closest = relative + travel * enter;
    Vec3 contact = center;
    for (int i = 0; i < 3; ++i) {
        const float distance = dot(closest, prop_axes[i]) / dot(prop_axes[i], prop_axes[i]);
        contact += prop_axes[i] * std::clamp(distance, -prop_half[i], prop_half[i]);
    }
    return contact;
}

}  // namespace

// Camera collision rays go through the track collision.
class DriveSession::Rays final : public RayCaster {
public:
    explicit Rays(const TrackCollision& c) : collision_(c) {}
    bool segment_hit(const Vec3& from, const Vec3& to, float& t) const override {
        SegmentHit h;
        if (!collision_.segment_hit(from, to, h)) return false;
        t = h.t;
        return true;
    }

private:
    const TrackCollision& collision_;
};

// Missions without a usable road network (boat and tank courses): start on the floor triangle closest to
// the centroid of all floor triangles.
void DriveSession::floor_start(Vec3& pos) const {
    Vec3 mean{0, 0, 0};
    std::size_t n = 0;
    for (const Tri& t : collision_.triangles())
        if (t.solid() && t.normal[1] > 0.95f) {
            mean += (t.v[0] + t.v[1] + t.v[2]) * (1.0f / 3.0f);
            ++n;
        }
    if (!n) throw FormatError("track has no floor triangles");
    mean = mean * (1.0f / float(n));
    float best = 1e30f;
    for (const Tri& t : collision_.triangles()) {
        if (!t.solid() || t.normal[1] <= 0.95f) continue;
        const Vec3 c = (t.v[0] + t.v[1] + t.v[2]) * (1.0f / 3.0f);
        const Vec3 d = c - mean;
        const float dist = dot(d, d);
        if (dist < best) best = dist, pos = c;
    }
}

// Mission start from the road network (`rs` members of the RNgp group, sub_220C28): each record
// holds segment start (+0x00) and end (+0x10), but in most tracks only the +0x10 end is a valid
// position — the first two floats of +0x00 hold lane counts there (e.g. MIS3 rs#0 (2,2,...),
// UW (16,16,...)/(4,4,...), jungle (1,1,...)/(3,3,...); Paris/MIS4/RACE carry real coords in
// +0x00. Reading +0x00 blindly starts sleds/subs/flyers (which skip Mission's start-line
// search) at junk coords or at the floor centroid fallback. Prefer a same-record segment whose
// ends are close together; else consecutive valid ends; else fail (caller falls back).
static bool road_start(const CarpFile& carp, Vec3& pos, float& yaw) {
    struct Rec {
        int idx;
        Vec3 p0, p1;
    };
    std::vector<Rec> recs;
    for (const CarpEntry& e : carp.entries())
        if (!e.is_head && e.tag == "rs" && e.size >= 0x24) {
            const Bytes b = carp.payload(e);
            recs.push_back({e.index, {load<float>(b, 0), load<float>(b, 4), load<float>(b, 8)},
                            {load<float>(b, 16), load<float>(b, 20), load<float>(b, 24)}});
        }
    if (recs.empty()) return false;
    std::sort(recs.begin(), recs.end(), [](const Rec& a, const Rec& b) { return a.idx < b.idx; });
    auto valid = [](const Vec3& v) { return length(v) > 1.0f; };  // skips (0,0,0) placeholder ends
    for (const Rec& r : recs) {
        if (!valid(r.p0) || !valid(r.p1) || r.p0[0] == r.p0[1]) continue;  // lane-count junk has x == y
        const Vec3 d = r.p1 - r.p0;
        if (length(d) < 0.5f || length(d) > 200.0f) continue;
        pos = r.p0;
        yaw = std::atan2(d[0], d[2]);
        return true;
    }
    for (std::size_t i = 0; i + 1 < recs.size(); ++i) {
        if (!valid(recs[i].p1) || !valid(recs[i + 1].p1)) continue;
        const Vec3 d = recs[i + 1].p1 - recs[i].p1;
        if (length(d) < 0.5f || length(d) > 200.0f) continue;
        pos = recs[i].p1;
        yaw = std::atan2(d[0], d[2]);
        return true;
    }
    return false;
}

DriveSession::DriveSession(DrivingLevel& level, const std::string& car)
    : car_(car),
      collision_(TrackCollision::load(level.carp(), level.inactive_collision_instances(),
                                     level.desc().viv == "MIS4" || level.desc().viv == "MIS01" ||
                                     level.desc().viv == "MIS13A")),
      track_props_(level.render_extras().smackables), track_impacts_(track_props_.size()),
      rays_(std::make_unique<Rays>(collision_)),
      camera_ini_(CameraIni::parse(level.read_text("data\\render\\camera.ini"))) {
    // Vehicle model.
    const Attributes attrs = level.vehicle_attributes(car);
    if (attrs.get_int("IS_SUB", 0) || attrs.get_int("SUB_PHYSICS", 0)) kind_ = PlayerKind::Sub;
    else if (attrs.get_int("IS_FLYING", 0)) kind_ = PlayerKind::Fly;
    else if (attrs.get_int("IS_SNOWMOBILE", 0)) kind_ = PlayerKind::Sled;
    const std::string render_name = attrs.get_string("render_filename", car + ".crp");
    std::string stem = render_name.substr(0, render_name.rfind('.'));
    const auto model = level.read_file("data\\car\\model\\" + stem + ".crp");
    const CarpFile carp(model);
    const ElfImage elf = carp.load_elf();
    car_shapes_ = parse_ssh(level.read_file("data\\car\\model\\" + stem + ".ssh"));
    const bool vanquished = level.desc().viv == "MIS4";
    const bool paris = level.desc().viv == "MIS01";
    const bool assembled_aston = vanquished || paris;
    const bool vanquish_sub = stem == "vanquishsub";
    const bool island_truck = stem == "jungle_truck";
    const bool island_aircraft = stem == "ultralight" || stem == "ultralightbig";
    const bool harbor_mount = stem == "fodbase";
    auto parts = build_vehicle_parts(carp, elf,
        stem == "supersnow" || assembled_aston || vanquish_sub || island_truck || island_aircraft || harbor_mount,
        assembled_aston || vanquish_sub || island_truck || island_aircraft || harbor_mount);
    Vec3 lo{}, hi{};
    const bool vanquish = stem.rfind("vanquish", 0) == 0 && stem != "vanquishsub";
    int wheel_count = 0;
    for (VehiclePart& p : parts) {
        if (p.id == kBodyPart) {
            body_ = p.mesh;
            lo = p.mesh.min;
            hi = p.mesh.max;
        } else if (!island_truck && wheel_count < 4 && is_wheel(p.mesh)) {
            wheels_[wheel_count++] = std::move(p.mesh);
        }
    }
    // The harbor vehicle is an invisible control/collision proxy; the turret
    // model is part of the harbor track.
    if (body_.batches.empty() && !harbor_mount) throw FormatError("vehicle model " + stem + " has no body mesh");
    if (vanquish && !assembled_aston)
        for (const VehiclePart& p : parts)
            for (int id : kVanquishExtraParts)
                if (p.id == id) body_.batches.insert(body_.batches.end(), p.mesh.batches.begin(), p.mesh.batches.end());
    Vec3 half{};
    for (int a = 0; a < 3; ++a) body_center_[a] = (lo[a] + hi[a]) / 2, half[a] = (hi[a] - lo[a]) / 2;
    if (vanquish_sub) build_vanquish_sub(carp, parts);
    if (island_aircraft) {
        const int last = stem == "ultralight" ? 17 : 16;
        if (auto bound = build_bound_vehicle_body(carp, parts, last); !bound.batches.empty())
            body_ = std::move(bound);
    }
    if (island_truck) {
        constexpr int rear_wheel = 0x03, front_wheel = 0x1c;
        constexpr int omit[] = {rear_wheel, front_wheel, 0x0c, 0x0d, 0x0e, 0x0f, 0x10,
                                0x11, 0x12, 0x16, 0x18, 0x1f, 0x20, 0x21};
        for (auto& part : parts) {
            if (part.id == 0) {
                for (auto& batch : part.mesh.batches)
                    if (!batch.translucent) batch.finish = VehicleFinish::Paint;
            } else if (part.id == 0x09 || part.id == 0x19) {
                // These panes were being drawn with the shattered-glass overlay
                // at startup. Keep their stock silhouette for the tinted glass.
                finish_island_glass(part.mesh);
            }
        }
        SceneMesh assembled = build_bound_vehicle_body(carp, parts, 0x21, omit);
        const auto* bind_table = carp.find("in", 0);
        if (!assembled.batches.empty() && bind_table && bind_table->size >= 64) {
            body_ = std::move(assembled);
            const Bytes binds = carp.payload(*bind_table);
            body_center_ = transform_point(read_bind(binds.first(64)), body_center_);
            // Roof lids, slides, support arms, grippers and the carried missiles.
            constexpr int part_ids[] = {0x0c, 0x0d, 0x0e, 0x0f, 0x10, 0x11, 0x12, 0x1f, 0x20, 0x21};
            constexpr int deploy_tracks[] = {20, 25, 30, 35, 40, 45, 50, 59, 64, 69};
            const auto keys = [&](int index) {
                std::vector<TrackAnimatedPiece::Frame> frames;
                const auto* entry = carp.find("aq", index);
                if (!entry) return frames;
                const Bytes stream = carp.payload(*entry);
                for (std::size_t off = 0; off + 32 <= stream.size(); off += 32)
                    frames.push_back({{load<float>(stream, off), load<float>(stream, off + 4),
                                       load<float>(stream, off + 8), load<float>(stream, off + 12)},
                                      {load<float>(stream, off + 16), load<float>(stream, off + 20),
                                       load<float>(stream, off + 24)}});
                return frames;
            };
            for (std::size_t i = 0; i < island_launchers_.size(); ++i) {
                auto& launcher = island_launchers_[i];
                const auto part = std::ranges::find(parts, part_ids[i], &VehiclePart::id);
                if (part == parts.end()) continue;
                launcher.mesh = std::move(part->mesh);
                launcher.deploy = keys(deploy_tracks[i]);
                launcher.reload = keys(deploy_tracks[i] + 4);
                for (std::size_t off = 0; off + 64 <= binds.size(); off += 64)
                    if (load<std::uint16_t>(binds, off + 28) == part_ids[i]) {
                        launcher.bind = read_bind(binds.subspan(off, 64));
                        break;
                    }
            }
        }
        for (int wheel = 0; wheel < 4; ++wheel) {
            // The rear axle is at positive Z in the render bind. The stock
            // front wheel packet is additionally offset to the left in its own data.
            const auto part = std::ranges::find(parts, wheel < 2 ? rear_wheel : front_wheel, &VehiclePart::id);
            if (part == parts.end()) continue;
            wheels_[wheel] = part->mesh;
            const float center_x = (part->mesh.min[0] + part->mesh.max[0]) * 0.5f;
            const bool mirrored = wheel % 2 != 0;
            for (auto& batch : wheels_[wheel].batches) {
                for (auto& vertex : batch.vertices)
                    vertex.pos[0] = (vertex.pos[0] - center_x) * (mirrored ? -1.0f : 1.0f);
                if (mirrored)
                    for (std::size_t i = 0; i + 2 < batch.indices.size(); i += 3)
                        std::swap(batch.indices[i + 1], batch.indices[i + 2]);
            }
        }
    }
    if (vanquish && assembled_aston) {
        std::erase_if(parts, [](const VehiclePart& part) {
            return std::ranges::find(kVanquishExterior, part.id) == std::end(kVanquishExterior);
        });
        for (auto& part : parts)
            if (part.id == 0x0e)
                for (auto& batch : part.mesh.batches)
                    if (batch.shape == "glsd") {
                        // The original material selects its crack layer when
                        // damaged. Render the intact pane for the opening pass.
                        batch.shape = "glas";
                        batch.translucent = true;
                    }
        SceneMesh assembled = build_bound_vehicle_body(carp, parts, 0x29);
        if (!assembled.batches.empty()) {
            body_ = std::move(assembled);
            body_center_[1] += 0.70f;  // the exterior shell's offset in the Vanquish bind table
        }
    }
    if (kind_ == PlayerKind::Sled && stem == "supersnow") {
        const auto gun = std::ranges::find(parts, 0x0c, &VehiclePart::id);
        if (gun != parts.end()) mounted_gun_ = gun->mesh;
        const auto mount = std::ranges::find(parts, 0x0f, &VehiclePart::id);
        if (mount != parts.end()) gun_mount_ = mount->mesh;
        constexpr int gun_parts[] = {0x0c, 0x0d, 0x0f};
        SceneMesh assembled = build_bound_vehicle_body(carp, parts, 0x11);
        gunner_body_ = build_bound_vehicle_body(carp, parts, 0x11, gun_parts);
        if (!assembled.batches.empty()) {
            body_ = std::move(assembled);
            body_center_ = {0, Snowmobile::kRideHeight, 0};
        }
    }

    const PhysicsGlobals globals = PhysicsGlobals::load(
        Attributes::parse_flat(level.read_text("data\\tuning\\physics\\rigid\\default.tun")),
        Attributes::parse_flat(level.read_text("data\\tuning\\physics\\physical\\default.tun")));
    const VehicleParams params = VehicleParams::load(attrs);
    params_ = params;
    if (kind_ == PlayerKind::Car) {
        // A readable pace for the snowy bends: 135 km/h, with boost up to 162 km/h.
        RoadHandling handling;
        if (vanquished && car == level.desc().player_car)
            handling = {.speed_limit = 37.5f, .boost_headroom = 7.5f, .wall_slide = true, .require_ground = true};
        if (paris) handling.wall_slide = true;
        if (island_truck)
            handling = {.speed_limit = 36.0f, .wall_slide = true, .require_ground = true, .soft_launch = true};
        vehicle_ = std::make_unique<Vehicle>(params, globals, half, handling);
    }
    const float top_speed = params.gear_limit[5] > 0 ? params.gear_limit[5] : 60.0f;
    if (kind_ == PlayerKind::Sub) sub_ = std::make_unique<Submarine>(params, top_speed);
    if (kind_ == PlayerKind::Fly) fly_ = std::make_unique<Ultralight>(params, top_speed);
    if (kind_ == PlayerKind::Sled) sled_ = std::make_unique<Snowmobile>(params, top_speed);
    camera_ = std::make_unique<ChaseCamera>(camera_ini_, car);
    half_ = half;

    Vec3 start{0, 0, 0};
    float yaw = 0;
    GroundHit ground;
    if (level.desc().viv == "MIS11" && kind_ == PlayerKind::Sub) {
        // Original Deep Descent pose at handoff from the briefing. The road network begins
        // with AI routes and places the player hundreds of metres farther into the trench.
        start = {71.87824f, 17.69711f, 42.23138f};
        yaw = 0.4363323f;
    } else if (!road_start(level.carp(), start, yaw) ||
               !collision_.ground_below({start[0], start[1] + 3.0f, start[2]}, ground)) {
        floor_start(start);
    }
    place_at_start(start, yaw);
}

DriveSession::~DriveSession() = default;

void DriveSession::build_vanquish_sub(const CarpFile& carp, std::span<const VehiclePart> parts) {
    const auto* table = carp.find("in", 0);
    if (!table) return;

    // The CARP table supplies the hull, glazing, dive planes, rudders, and
    // four separate propeller discs. Hold those controls out of the hull.
    constexpr int fin_parts[]{0x09, 0x0f, 0x11, 0x12};
    constexpr int fan_first = 0x15, fan_last = 0x18;
    constexpr int movable[]{0x09, 0x0f, 0x11, 0x12, 0x15, 0x16, 0x17, 0x18};
    SceneMesh hull = build_bound_vehicle_body(carp, parts, fan_last, movable);
    if (hull.batches.empty()) return;
    body_ = std::move(hull);

    const Bytes binds = carp.payload(*table);
    Mat4 hull_bind = identity();
    for (std::size_t offset = 0; offset + 64 <= binds.size(); offset += 64) {
        const Bytes record = binds.subspan(offset, 64);
        if (load<std::uint16_t>(record, 30) != 0x6173) continue;
        const int part_id = load<std::uint16_t>(record, 28);
        const Mat4 bind = read_bind(record);
        if (part_id == kBodyPart) hull_bind = bind;
        if (std::ranges::find(movable, part_id) == std::end(movable)) continue;

        const auto part = std::ranges::find(parts, part_id, &VehiclePart::id);
        if (part == parts.end()) continue;
        SceneMesh bound = build_bound_vehicle_body(carp, std::span(&*part, 1), part_id);
        if (bound.batches.empty()) continue;
        Vec3 pivot{bind[12], bind[13], bind[14]};
        const auto fin = std::ranges::find(fin_parts, part_id);
        SubPartMotion motion = SubPartMotion::Propeller;
        if (fin != std::end(fin_parts)) {
            const auto slot = std::size_t(fin - std::begin(fin_parts));
            motion = slot % 2 == 0 ? SubPartMotion::DivePlane : SubPartMotion::Rudder;
            // The starboard plane's vertices are offset from its bind origin.
            // Use its inboard edge as the hinge when pitching that surface.
            if (part_id == 0x11)
                pivot = transform_point(bind, {0.23f, part->mesh.max[1], 0.0f});
            if (const auto* effect = carp.find("ef", int(slot == 0 ? 4 : slot + 5))) {
                const auto bytes = carp.payload(*effect);
                if (bytes.size() >= 64 && load<std::uint32_t>(bytes, 24) == 0x7372001a) {  // Cr_Vside
                    sub_fin_bindings_[slot] = {mul(bind, wake_pose(bytes)), sub_parts_.size(), true};
                }
            }
        }
        const float spin_direction = part_id == fan_first || part_id == fan_first + 2 ? -1.0f : 1.0f;
        sub_parts_.push_back({std::move(bound), pivot, motion, spin_direction});
    }
    body_center_ += Vec3{hull_bind[12], hull_bind[13], hull_bind[14]};

    if (const auto* effect = carp.find("ef", 1)) {
        const auto bytes = carp.payload(*effect);
        std::size_t slot = 0;
        for (std::size_t offset = 0; offset + 64 <= bytes.size() && slot < sub_propeller_bindings_.size(); offset += 64) {
            const Bytes record = bytes.subspan(offset, 64);
            if (load<std::uint32_t>(record, 24) == 0x7372000e)  // Cr_Vtail
                sub_propeller_bindings_[slot++] = {mul(hull_bind, wake_pose(record)), SIZE_MAX, true};
        }
    }
}

Mat4 DriveSession::player_body_matrix() const {
    Mat4 dyn;
    if (kind_ == PlayerKind::Sub) dyn = sub_->model_matrix();
    else if (kind_ == PlayerKind::Fly) dyn = fly_->model_matrix();
    else if (kind_ == PlayerKind::Sled) dyn = sled_->model_matrix();
    else dyn = vehicle_->model_matrix();
    return mul(dyn, translation(body_center_ * -1.0f));
}

Mat4 DriveSession::body_matrix() const { return player_body_matrix(); }

Mat4 DriveSession::island_launcher_matrix(std::size_t part, int deploy_ticks, int reload_ticks) const {
    const auto& launcher = island_launchers_[part];
    const bool reloading = reload_ticks >= 0 && reload_ticks < kIslandReloadTicks;
    const auto& keys = reloading ? launcher.reload : launcher.deploy;
    if (keys.empty()) return mul(body_matrix(), launcher.bind);
    const float progress = reloading ? float(reload_ticks) / kIslandReloadTicks
                                     : float(deploy_ticks) / kIslandDeployTicks;
    const float frame = std::clamp(progress, 0.0f, 1.0f) * float(keys.size() - 1);
    const auto index = std::size_t(frame);
    const auto& a = keys[index];
    const auto& b = keys[std::min(index + 1, keys.size() - 1)];
    const float t = frame - float(index);
    const Mat4 local = quat_trans_to_mat(slerp(a.rotation, b.rotation, t), a.position + (b.position - a.position) * t);
    return mul(body_matrix(), local);
}

Vec3 DriveSession::island_launcher_muzzle(std::size_t side) const {
    const auto part = side * kIslandLauncherParts + kIslandLauncherParts - 1;
    return transform_point(island_launcher_matrix(part, kIslandDeployTicks, -1), {0.0f, 0.0f, 0.32f});
}

Mat4 DriveSession::sub_part_matrix(std::size_t index) const {
    const SubPart& part = sub_parts_[index];
    // Steering drives the short rudders. Pitch deflects the two rear dive
    // planes. The meshes share a vehicle-space origin after bind assembly.
    Mat4 rotation;
    switch (part.motion) {
        case SubPartMotion::DivePlane: rotation = rot_x(-0.36f * sub_pitch_input_); break;
        case SubPartMotion::Rudder: rotation = rot_y(-0.40f * sub_yaw_input_); break;
        case SubPartMotion::Propeller: rotation = rot_z(sub_propeller_phase_ * part.spin_direction); break;
    }
    return mul(mul(player_body_matrix(), translation(part.pivot)), mul(rotation, translation(part.pivot * -1.0f)));
}

std::array<SubmarineWakeSocket, 4> DriveSession::sub_wakes(const std::array<SubWakeBinding, 4>& bindings) const {
    std::array<SubmarineWakeSocket, 4> wakes{};
    for (std::size_t i = 0; i < bindings.size(); ++i) {
        const auto& binding = bindings[i];
        if (!binding.present) continue;
        const bool moving = binding.part < sub_parts_.size();
        const Mat4 parent = moving ? sub_part_matrix(binding.part) : player_body_matrix();
        const Mat4 pose = mul(parent, binding.pose);
        const float control = moving ? std::abs(sub_parts_[binding.part].motion == SubPartMotion::DivePlane
                                                   ? sub_pitch_input_ : sub_yaw_input_) : 0.0f;
        // The stock effects emit along their local +Y axis. Their authored
        // quaternions point it downstream in the deployed vehicle pose.
        wakes[i] = {{pose[12], pose[13], pose[14]}, {pose[4], pose[5], pose[6]}, control};
    }
    return wakes;
}

std::array<SubmarineWakeSocket, 4> DriveSession::sub_propeller_wakes() const {
    return sub_wakes(sub_propeller_bindings_);
}

std::array<SubmarineWakeSocket, 4> DriveSession::sub_fin_wakes() const {
    return sub_wakes(sub_fin_bindings_);
}

Mat4 DriveSession::wheel_matrix(int w) const {
    if (kind_ != PlayerKind::Car) return player_body_matrix();  // sleds/subs/flyers have no wheels
    const WheelPose& p = vehicle_->wheels()[w];
    const Mat4 body_rot = vehicle_->model_matrix();   // body origin -> world (box centre)
    Mat4 m = mul(body_rot, translation(vehicle_->wheel_hub(std::size_t(w))));
    if (w < 2) m = mul(m, rot_y(p.steer_angle));
    m = mul(m, rot_x(p.spin_phase * 6.2831853f));
    return m;
}

bool DriveSession::has_wheels() const {
    for (const SceneMesh& w : wheels_)
        if (!w.batches.empty()) return true;
    return false;
}

Vec3 DriveSession::player_position() const {
    if (kind_ == PlayerKind::Sub) return sub_->position();
    if (kind_ == PlayerKind::Fly) return fly_->position();
    if (kind_ == PlayerKind::Sled) return sled_->position();
    return vehicle_->body().position();
}

Vec3 DriveSession::player_forward() const {
    if (kind_ == PlayerKind::Sub) return sub_->forward();
    if (kind_ == PlayerKind::Fly) return fly_->forward();
    if (kind_ == PlayerKind::Sled) return sled_->forward();
    return vehicle_->body().axes().forward;
}

float DriveSession::player_speed() const {
    if (kind_ == PlayerKind::Sub) return sub_->speed();
    if (kind_ == PlayerKind::Fly) return fly_->speed();
    if (kind_ == PlayerKind::Sled) return sled_->speed();
    return vehicle_->speed();
}

float DriveSession::player_rpm() const {
    if (kind_ == PlayerKind::Sub) return sub_->rpm();
    if (kind_ == PlayerKind::Fly) return fly_->rpm();
    if (kind_ == PlayerKind::Sled) return sled_->rpm();
    return vehicle_->rpm();
}

CameraTarget DriveSession::player_camera_target() const {
    if (kind_ == PlayerKind::Sub) return sub_->camera_target();
    if (kind_ == PlayerKind::Fly) return fly_->camera_target();
    if (kind_ == PlayerKind::Sled) return sled_->camera_target();
    return vehicle_->camera_target();
}

Submarine& DriveSession::sub() { return *sub_; }
Ultralight& DriveSession::fly() { return *fly_; }
Snowmobile& DriveSession::sled() { return *sled_; }

void DriveSession::set_player_damage(float grip_front, float grip_rear, float drag) {
    if (kind_ == PlayerKind::Car) vehicle_->set_damage_state(grip_front, grip_rear, drag);
}

void DriveSession::trigger_player_boost() {
    if (kind_ == PlayerKind::Car) vehicle_->enable_rocket_boost();
    else if (kind_ == PlayerKind::Sub) sub_->set_boost(3.0f);
    else if (kind_ == PlayerKind::Fly) fly_->set_boost(3.0f);
    else sled_->set_boost(3.0f);
}

void DriveSession::hit_track_props(const Vec3& from, const Vec3& to) {
    const Vec3 travel{to[0] - from[0], 0, to[2] - from[2]};
    const float distance = length(travel);
    const float speed = distance / kTickDt;
    for (std::size_t i = 0; i < track_impacts_.size(); ++i) {
        auto& impact = track_impacts_[i];
        if (impact.age >= 0) {
            impact.age += kTickDt;
            continue;
        }
        if (speed < 1.5f) continue;
        const auto hit = swept_prop_contact(track_props_[i], vehicle_->body().axes(), half_, from, to);
        if (!hit) continue;
        SegmentHit obstruction;
        if (collision_.segment_hit(from, *hit, obstruction) && obstruction.t < 0.97f) continue;
        impact = {0, travel * (1.0f / distance), speed};
    }
}

void DriveSession::tick(const PadState& pad, bool trim_sub_pitch) {
    pad_.push(pad);
    const PadActions actions = actions_from_pad(pad_);
    const FlightInput flight{actions.drive.steer, pad_stick_axis(pad_.now.ly), actions.drive.gas,
                             actions.drive.brake};
    if (kind_ == PlayerKind::Sub) {
        sub_->step(flight, collision_, trim_sub_pitch);
        sub_pitch_input_ = std::lerp(sub_pitch_input_, flight.pitch, 0.18f);
        sub_yaw_input_ = std::lerp(sub_yaw_input_, flight.steer, 0.18f);
        sub_propeller_phase_ = std::remainder(sub_propeller_phase_ + sub_->speed() * 0.044f, 6.2831853f);
    }
    else if (kind_ == PlayerKind::Fly) fly_->step(flight, collision_);
    else if (kind_ == PlayerKind::Sled) sled_->step(actions.drive, collision_);
    else {
        const Vec3 before = vehicle_->body().position();
        vehicle_->step(actions.drive, collision_);
        if (!track_props_.empty()) hit_track_props(before, vehicle_->body().position());
    }
    if (actions.change_camera) camera_->cycle_view();
    camera_->set_look_back(actions.look_back);
    camera_pose_ = camera_->update(player_camera_target(), rays_.get());
    ++ticks_;
}

void DriveSession::place_at_start(const Vec3& position, float yaw) {
    Vec3 p = position;
    if (kind_ == PlayerKind::Sub) {
        sub_->reset(p, yaw);  // swim paths (rs) already run at water depth
        sub_pitch_input_ = sub_yaw_input_ = sub_propeller_phase_ = 0.0f;
    } else if (kind_ == PlayerKind::Fly) {
        GroundHit ground;
        if (collision_.ground_below({p[0], p[1] + 3.0f, p[2]}, ground)) p[1] = ground.point[1];
        p[1] += 40.0f;  // airborne start [INFERENCE]
        fly_->reset(p, yaw);
    } else if (kind_ == PlayerKind::Sled) {
        GroundHit ground;
        if (collision_.ground_below({p[0], p[1] + 3.0f, p[2]}, ground)) p[1] = ground.point[1];
        p[1] += 0.5f;  // sled ride height
        sled_->reset(p, yaw);
    } else {
        GroundHit ground;
        if (collision_.ground_below({p[0], p[1] + 3.0f, p[2]}, ground)) p[1] = ground.point[1];
        // Grounded placement (rest height + margin): starts and routine resets land ready
        // to drive. Guarantees 0.3 m of droop so stiff suspensions (race cobra, rest 0.03)
        // still reach the ground instead of hovering 2 cm up with spinning wheels.
        // Recovery from beaching uses the drop variant below instead.
        p[1] += half_[1] + std::max(vehicle_->params().spring_rest_length, 0.3f) + 0.2f;
        vehicle_->reset(p, yaw);
    }
    camera_->reset(player_camera_target());
    camera_pose_ = camera_->update(player_camera_target(), rays_.get());
}

void DriveSession::set_scene_car_pose(const Mat4& pose, const Vec3& velocity, bool rejoin) {
    if (kind_ != PlayerKind::Car) return;
    const Axes axes{{-pose[8], -pose[9], -pose[10]}, {pose[4], pose[5], pose[6]}, {pose[0], pose[1], pose[2]}};
    vehicle_->set_scene_pose({pose[12], pose[13], pose[14]}, axes, velocity);
    if (rejoin) {
        camera_->reset(player_camera_target());
        camera_pose_ = camera_->update(player_camera_target(), rays_.get());
    }
}

void DriveSession::place_dropped(const Vec3& position, float yaw) {
    if (kind_ != PlayerKind::Car) {
        place_at_start(position, yaw);
        return;
    }
    Vec3 p = position;
    p[1] += 2.0f;  // above the walk node; gravity settles it (no grounding snap)
    vehicle_->reset(p, yaw);
    camera_->reset(player_camera_target());
    camera_pose_ = camera_->update(player_camera_target(), rays_.get());
}

}  // namespace nf::driving

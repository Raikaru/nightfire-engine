#include "driving/mission_data.hpp"

#include <algorithm>
#include <charconv>
#include <cstdio>
#include <cstring>
#include <map>
#include <optional>

namespace nf::driving {
namespace {

float f32(Bytes b, std::size_t o) {
    float f;
    std::memcpy(&f, &b[o], 4);
    return f;
}
std::uint32_t u32(Bytes b, std::size_t o) {
    std::uint32_t v;
    std::memcpy(&v, &b[o], 4);
    return v;
}
std::uint16_t u16(Bytes b, std::size_t o) {
    std::uint16_t v;
    std::memcpy(&v, &b[o], 2);
    return v;
}

// Yaw facing from orthonormal basis rows (X = right, Z = forward): forward = (m8, m10).
float yaw_of(Bytes b, std::size_t o) {
    const float fx = f32(b, o + 8), fz = f32(b, o + 10);
    if (fx == 0 && fz == 0) return 0;
    return std::atan2(fx, fz);
}

std::string printable_run(Bytes b, std::size_t o, std::size_t n) {
    std::string s;
    for (std::size_t k = 0; k < n; ++k) {
        const char ch = static_cast<char>(b[o + k]);
        if (ch == 0) break;
        if (ch < 32 || ch >= 127) return "";
        s += ch;
    }
    return s;
}

std::optional<int> record_index(std::string_view name, std::string_view prefix, int stride) {
    if (!name.starts_with(prefix)) return std::nullopt;
    name.remove_prefix(prefix.size());
    int offset = -1;
    const auto [end, error] = std::from_chars(name.data(), name.data() + name.size(), offset);
    if (error != std::errc{} || end != name.data() + name.size() || offset < 0 || offset % stride != 0)
        return std::nullopt;
    return offset / stride;
}

}  // namespace

std::string_view power_up_kind(std::string_view name) {
    if (!name.starts_with("PHYS::PowerUp")) return {};
    name.remove_prefix(std::string_view("PHYS::PowerUp").size());
    if (name == "Missiles") return "missiles";
    if (name == "Rockets") return "rockets";
    if (name == "OilSlick") return "oil";
    if (name == "Smokescreen") return "smoke";
    if (name == "EMP") return "emp";
    if (name == "Booster") return "boost";
    if (name == "Shield") return "shield";
    if (name == "Health") return "health";
    if (name == "TankCannon") return "cannon";
    if (name == "007") return "bonus";
    return {};
}

MissionData MissionData::load(const CarpFile& carp) {
    MissionData md;
    const auto& entries = carp.entries();
    // Mission group = the head whose members hold Rule/MSet (group 495 in Paris; found dynamically).
    int mission_group = -1;
    for (const CarpEntry& e : entries)
        if (!e.is_head && (e.tag == "Rule" || e.tag == "MSet")) mission_group = e.group;
    // Namespace strings for sr-link resolution (group 495 only).
    std::map<int, std::string> sr;
    for (const CarpEntry& e : entries)
        if (e.tag == "sr" && e.group == mission_group && e.index >= 0 && !e.is_head)
            sr[e.index] = std::string(load_cstr(carp.payload(e), 0));
    auto sr_name = [&](std::uint16_t idx) -> std::string {
        const auto it = sr.find(idx);
        return it == sr.end() ? "" : it->second;
    };
    const auto reference_name = [&](std::uint32_t reference) {
        return (reference >> 16) == 0x7372 ? sr_name(std::uint16_t(reference)) : std::string{};
    };

    for (const CarpEntry* x : carp.find("MSet")) {
        const Bytes b = carp.payload(*x, x->size ? x->size : 760);
        if (b.size() < 32) throw FormatError("MSet too short");
        md.mset_name = std::string(load_cstr(b, 0));
        for (std::size_t k = 32; k + 4 <= b.size(); k += 4) md.mset_words.push_back(u32(b, k));
    }
    Bytes controllers;
    for (const CarpEntry* x : carp.find("AICo"))
        if (x->group == mission_group && x->size % 160 == 0) controllers = carp.payload(*x);
    for (const CarpEntry* x : carp.find("AIEl")) {
        const Bytes b = carp.payload(*x, x->size);
        for (std::size_t k = 0; k + 256 <= b.size(); k += 256) {
            // Only kind==1 slots with a car name are live roster entries; kind==0 slots are
            // dormant/empty (verified: all named MIS3/13A entries have kind 1, all empty kind 0).
            if (static_cast<std::int32_t>(u32(b, k + 0x44)) != 1) continue;
            AiSpawn s;
            s.roster_slot = static_cast<int>(k / 256);
            s.pos = {f32(b, k + 0x30), f32(b, k + 0x34), f32(b, k + 0x38)};
            s.yaw = md.mset_name == "vanquishalps" || md.mset_name == "helicopter" ||
                    md.mset_name == "vanquishsub" || md.mset_name == "jungle_truck"
                ? std::atan2(f32(b, k + 0x20), f32(b, k + 0x28))
                : yaw_of(b, k);
            s.id = static_cast<std::int32_t>(u32(b, k + 0x40));
            s.kind = 1;
            s.wake = f32(b, k + 0x4C);
            s.car = printable_run(b, k + 0x54, 32);
            if (s.car.empty()) continue;
            s.health = static_cast<std::int32_t>(u32(b, k + 0x90));
            // +0xF8 {u16, 'sr'}: tag bytes are stored reversed ('r','s' on disk = "sr").
            if (b[k + 0xFA] == 'r' && b[k + 0xFB] == 's') s.link = sr_name(u16(b, k + 0xF8));
            md.ai.push_back(std::move(s));
        }
    }
    for (const CarpEntry* x : carp.find("AICo"))
        if (x->size % 160 == 0) md.ai_controllers += x->size / 160;
    for (const CarpEntry* x : carp.find("AISp")) {
        const Bytes b = carp.payload(*x, x->size);
        for (std::size_t k = 0; k + 112 <= b.size(); k += 112) {
            AiSpawnPoint p;
            p.pos = {f32(b, k + 0x30), f32(b, k + 0x34), f32(b, k + 0x38)};
            p.yaw = md.mset_name == "vanquishsub"
                ? std::atan2(f32(b, k + 0x20), f32(b, k + 0x28))
                : yaw_of(b, k);
            // Inline path name: longest printable run in the tail half of the stride.
            std::string best;
            for (std::size_t j = 64; j < 112; ++j) {
                if (b[k + j] == 0) continue;
                std::string s = printable_run(b, k + j, 112 - j);
                if (s.size() > best.size()) best = std::move(s);
            }
            p.path = best;
            md.spawns.push_back(std::move(p));
        }
    }
    for (const CarpEntry* x : carp.find("Rule")) {
        const Bytes b = carp.payload(*x, x->size);
        for (std::size_t k = 0; k + 32 <= b.size(); k += 32) {
            MissionRule r;
            r.type = u32(b, k);
            r.a = u32(b, k + 4);
            r.b = u32(b, k + 8);
            if (b[k + 0x0E] == 'l' && b[k + 0x0F] == 'e') r.element = u16(b, k + 0x0C);
            for (std::size_t i = 0; i < r.parameters.size(); ++i) r.parameters[i] = u32(b, k + 16 + 4 * i);
            md.rules.push_back(r);
        }
    }
    for (const CarpEntry* x : carp.find("Trgr")) {
        const Bytes b = carp.payload(*x, x->size);
        for (std::size_t k = 0; k + 64 <= b.size(); k += 64) {
            Trigger t;
            t.pos = {f32(b, k), f32(b, k + 4), f32(b, k + 8)};
            t.radius = f32(b, k + 12);
            t.flags = u32(b, k + 16);
            if (b[k + 0x1A] == 'l' && b[k + 0x1B] == 'e') t.element = u16(b, k + 0x18);
            t.right = {f32(b, k + 0x20), f32(b, k + 0x24), f32(b, k + 0x28)};
            t.forward = {f32(b, k + 0x30), f32(b, k + 0x34), f32(b, k + 0x38)};
            t.half = {f32(b, k + 0x2C), f32(b, k + 0x14), f32(b, k + 0x3C)};
            md.triggers.push_back(t);
        }
    }
    md.cams = 0;
    for (const CarpEntry* x : carp.find("Cams")) md.cams += x->size / 64;
    md.windows = carp.find("wn").size();
    md.paths = carp.find("pt").size();
    for (const CarpEntry* x : carp.find("el")) {
        if (x->group != mission_group) continue;
        ++md.elements;
        const Bytes b = carp.payload(*x);
        if (b.size() < 16) continue;
        const std::size_t count = u32(b, 0);
        if (count > (b.size() - 16) / 16) continue;
        for (std::size_t i = 0; i < count; ++i) {
            const std::size_t header = 16 + i * 16;
            const auto opcode = u32(b, header);
            if (opcode != 0x2e && opcode != 0x41 && opcode != 0x42 && opcode != 0x43 &&
                opcode != 0xc0 && opcode != 0xca && opcode != 0xcc) continue;
            const std::size_t relative = u32(b, header + 8);
            const std::size_t length = u32(b, header + 4);
            if (relative > b.size() - header || length > b.size() - (header + relative) || length < 8) continue;
            const auto args = b.subspan(header + relative, length);
            if (opcode == 0x2e) {
                if (u32(args, 4) == 1) md.success_events.push_back(x->index);
                continue;
            }
            if (opcode == 0x41 && args.size() >= 16) {
                const auto controller = record_index(reference_name(u32(args, 4)), "CARP::<<Map>>::{AICo}::", 160);
                const auto slot = record_index(reference_name(u32(args, 12)), "CARP::<<Map>>::{AIEl}::", 256);
                if (controller && slot && std::size_t(*controller) < controllers.size() / 160) {
                    const std::size_t offset = std::size_t(*controller) * 160 + 0x40;
                    const Vec3 target{f32(controllers, offset), f32(controllers, offset + 4), f32(controllers, offset + 8)};
                    if (std::ranges::all_of(target, [](float value) { return std::isfinite(value); }))
                        md.actor_controllers.push_back({x->index, *slot, target});
                }
                continue;
            }
            if (opcode == 0xc0 && args.size() >= 16) {
                const auto trigger = record_index(reference_name(u32(args, 8)), "CARP::<<Map>>::{Trgr}::", 64);
                const float range = f32(args, 12);
                if (trigger && std::size_t(*trigger) < md.triggers.size() && std::isfinite(range) && range > 0)
                    md.vehicle_interactions.push_back({x->index, u32(args, 4), std::size_t(*trigger), range});
                continue;
            }
            if (opcode == 0xca && args.size() >= 12) {
                const auto spawn = record_index(reference_name(u32(args, 8)), "CARP::<<Map>>::{AISp}::", 112);
                if (spawn && std::size_t(*spawn) < md.spawns.size())
                    md.vehicle_paths.push_back({x->index, std::size_t(*spawn)});
                continue;
            }
            const auto name = reference_name(u32(args, 4));
            if (opcode == 0xcc) {
                if (const auto spawn = record_index(name, "CARP::<<Map>>::{AISp}::", 112);
                    spawn && std::size_t(*spawn) < md.spawns.size())
                    md.player_placements.push_back({x->index, std::size_t(*spawn)});
            } else if (const auto slot = record_index(name, "CARP::<<Map>>::{AIEl}::", 256)) {
                md.actor_activations.push_back({x->index, *slot, opcode == 0x42});
            }
        }
    }

    for (const CarpEntry* x : carp.find("rs")) {
        const Bytes b = carp.payload(*x, x->size ? x->size : 100);
        if (b.size() < 36) continue;
        RoadSeg s;
        s.a = {f32(b, 0), f32(b, 4), f32(b, 8)};
        s.b = {f32(b, 16), f32(b, 20), f32(b, 24)};
        s.flags = u32(b, 28);
        s.width = f32(b, 32);
        md.road.push_back(s);
    }
    // Routable route: `rn` positions in index order. (`rn` = {vec3 pos, u32 (self|road<<16),
    // u32 (prev|self<<16), ...}; the road id marks segment types, not routes — filtering by it
    // fragments the route at every junction, so all nodes are kept in index order. The walk
    // bridges the remaining gaps.)
    {
        struct Rn { int idx; Vec3 pos; };
        std::vector<Rn> all;
        for (const CarpEntry* x : carp.find("rn")) {
            const Bytes b = carp.payload(*x, x->size ? x->size : 32);
            if (b.size() < 12) continue;
            all.push_back({x->index, {f32(b, 0), f32(b, 4), f32(b, 8)}});
        }
        std::sort(all.begin(), all.end(), [](const Rn& p, const Rn& q) { return p.idx < q.idx; });
        for (const Rn& n : all) md.route.push_back(n.pos);
    }

    // Resolve the world Map instance table in its own sr namespace.
    // Pickup kinds are the PHYS bindings of those placed articles.
    std::map<std::string_view, std::string_view> pickup_articles;
    std::map<int, std::string_view> world_refs;
    const CarpEntry* world_instances = nullptr;
    for (const CarpEntry& head : entries) {
        if (!head.is_head) continue;
        if (head.tag == "Arti") {
            std::string_view article, kind;
            for (std::size_t j = head.first_member; j < head.first_member + head.count; ++j) {
                const auto& entry = entries[j];
                if (entry.tag == "Name") article = load_cstr(carp.payload(entry), 0);
                if (entry.tag != "sr") continue;
                if (const auto resolved = power_up_kind(load_cstr(carp.payload(entry), 0)); !resolved.empty())
                    kind = resolved;
            }
            if (!article.empty() && !kind.empty()) pickup_articles.emplace(article, kind);
        } else if (head.tag == "Map ") {
            for (std::size_t j = head.first_member; j < head.first_member + head.count; ++j) {
                const auto& entry = entries[j];
                if (entry.tag == "sr") world_refs[entry.index] = load_cstr(carp.payload(entry), 0);
                if (entry.tag == "in" && (!world_instances || entry.count > world_instances->count))
                    world_instances = &entry;
            }
        }
    }
    if (world_instances) {
        const Bytes instances = carp.payload(*world_instances);
        for (std::size_t base = 0; base + 64 <= instances.size(); base += 64) {
            const auto ref = world_refs.find(u16(instances, base + 28));
            if (ref == world_refs.end() || !ref->second.starts_with("CARP::")) continue;
            auto article = ref->second.substr(6);
            article = article.substr(0, article.find("::{as"));
            const auto kind = pickup_articles.find(article);
            if (kind != pickup_articles.end()) {
                md.powerups.push_back({{f32(instances, base + 48), f32(instances, base + 52), f32(instances, base + 56)},
                                       std::string(kind->second)});
            }
        }
    }
    return md;
}

std::string player_car_for(std::string_view viv, const MissionData& md) {
    // MSet corroboration + seat/type data (docs/driving-missions.md). Comparisons are lowercase.
    std::string m = md.mset_name;
    for (char& ch : m) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    if (viv == "MIS01") return "vanquish";
    if (viv == "MIS3") return "supersnow";
    if (viv == "MIS4") return "vanquishalps";
    if (viv == "MIS11") return "vanquishsub";
    if (viv == "MIS13A") return "jungle_truck";
    if (viv == "MIS13B") return "ultralight";
    if (viv == "MIS13C") return "fodbase";
    if (viv == "RACE") return "cobra_player";
    if (!m.empty()) return md.mset_name;
    return "vanquish";
}

const std::vector<DrivingMissionId>& driving_mission_ids() {
    // ACTION.ELF sp_level IDs and their localized mission names, matched to the DRIVING
    // archives. JungleA chains 13A->13B->13C via CHAIN_NEXT_MISSION.
    static const std::vector<DrivingMissionId> ids = {
        {0x9000001, "MIS01", "paris"},
        {0x9000002, "MIS11", "underwater"},
        {0x9000003, "MIS13A", "jungle1"},
        {0x9000005, "MIS3", "alps"},
        {0x9000006, "MIS4", "alps2"},
    };
    return ids;
}

const DrivingMissionId* driving_mission_for_id(std::uint32_t level_id) {
    for (const auto& m : driving_mission_ids())
        if (m.level_id == level_id) return &m;
    return nullptr;
}

const DrivingMissionId* driving_mission_for_viv(std::string_view viv) {
    for (const auto& m : driving_mission_ids())
        if (m.viv == viv) return &m;
    return nullptr;
}

std::size_t validate_mission(const CarpFile& carp, const std::string& label) {
    std::size_t failures = 0;
    auto fail = [&](const std::string& what) {
        std::printf("  FAIL %s: %s\n", label.c_str(), what.c_str());
        ++failures;
    };
    MissionData md;
    try {
        md = MissionData::load(carp);
    } catch (const std::exception& e) {
        fail(std::string("parse: ") + e.what());
        return failures;
    }
    if (md.mset_name.empty()) fail("empty MSet name");
    if (md.mset_words.size() != 182) fail("MSet words != 182");
    for (const MissionRule& r : md.rules)
        if (r.type > 14) fail("rule type out of range");
    for (const Trigger& t : md.triggers) {
        if (!(t.radius > 0 && t.radius < 1e4)) fail("trigger radius insane");
        if (t.element >= 0 && std::size_t(t.element) > md.elements + 32) fail("trigger el ref far out");
    }
    for (const AiSpawn& s : md.ai) {
        if (s.car.empty() || s.car.size() > 32) fail("AI car name bad");
        if (!(s.pos[1] > -2000 && s.pos[1] < 2000)) fail("AI spawn height insane");
    }
    if (md.road.empty())
        std::printf("  note %s: no road segments (roadless mission, e.g. jungle3)\n", label.c_str());
    // `ps` is opaque ped-spawn data (not all zeros); only its stride shape is validated.
    for (const CarpEntry* x : carp.find("ps")) {
        if (x->size % 32 != 0) fail("ps record stride not 32");
    }
    std::printf("  mission %s: MSet=%s ai=%zu spawns=%zu triggers=%zu rules=%zu powerups=%zu road=%zu\n",
                label.c_str(), md.mset_name.c_str(), md.ai.size(), md.spawns.size(), md.triggers.size(),
                md.rules.size(), md.powerups.size(), md.road.size());
    return failures;
}

}  // namespace nf::driving

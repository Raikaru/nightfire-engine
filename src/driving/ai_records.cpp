#include "driving/ai_records.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <map>

namespace nf::driving {
namespace {

// "CARP::<<Map>>::{AICo}::9120" -> 9120 / stride, or -1.
int record_of(std::string_view name, std::string_view tag, int stride) {
    const std::string key = "{" + std::string(tag) + "}::";
    const auto at = name.find(key);
    if (at == std::string_view::npos) return -1;
    name.remove_prefix(at + key.size());
    int offset = 0;
    const auto [end, error] = std::from_chars(name.data(), name.data() + name.size(), offset);
    if (error != std::errc{} || end != name.data() + name.size() || offset < 0 || offset % stride != 0) return -1;
    return offset / stride;
}

}  // namespace

int AiRecords::spline_index(std::string_view name) const {
    const auto it = std::ranges::find(splines, name);
    return it == splines.end() ? -1 : int(it - splines.begin());
}

AiRecords AiRecords::load(const CarpFile& track) {
    AiRecords out;
    // `{u16, "sr"}` words name another record through the mission group's string references.
    int mission_group = -1;
    for (const CarpEntry& e : track.entries())
        if (!e.is_head && (e.tag == "Rule" || e.tag == "MSet")) mission_group = e.group;
    std::map<int, std::string> names;
    for (const CarpEntry& e : track.entries())
        if (e.tag == "sr" && e.group == mission_group && e.index >= 0 && !e.is_head)
            names[e.index] = std::string(load_cstr(track.payload(e), 0));
    const auto reference = [&](std::uint32_t word, std::string_view tag, int stride) {
        if (word >> 16 != 0x7372) return -1;
        const auto found = names.find(int(word & 0xFFFF));
        return found == names.end() ? -1 : record_of(found->second, tag, stride);
    };
    const auto vec3 = [](Bytes b, std::size_t at) {
        return Vec3{nf::load<float>(b, at), nf::load<float>(b, at + 4), nf::load<float>(b, at + 8)};
    };
    const auto i32 = [](Bytes b, std::size_t at) { return int(nf::load<std::int32_t>(b, at)); };

    for (const CarpEntry* entry : track.find("AISp")) {
        const Bytes b = track.payload(*entry, entry->size);
        for (std::size_t k = 0; k + 112 <= b.size(); k += 112) out.splines.emplace_back(load_cstr(b.subspan(k, 112), 68));
    }
    for (const CarpEntry* entry : track.find("AICo")) {
        const Bytes b = track.payload(*entry, entry->size);
        for (std::size_t k = 0; k + 160 <= b.size(); k += 160) {
            AiCommand c;
            c.forward = vec3(b, k + 0x20);
            c.target = vec3(b, k + 0x40);
            c.min_distance = nf::load<float>(b, k + 0x4C);
            c.height = nf::load<float>(b, k + 0x58);
            c.speed_scaler = nf::load<float>(b, k + 0x5C);
            c.speed_limit = nf::load<float>(b, k + 0x60);
            c.rate_of_fire = nf::load<float>(b, k + 0x64);
            c.count = nf::load<float>(b, k + 0x68);
            c.lead_scaler = nf::load<float>(b, k + 0x6C);
            c.start_speed = nf::load<float>(b, k + 0x70);
            c.start_spin = nf::load<float>(b, k + 0x74);
            c.target_mode = b[k + 0x78];
            c.navigate = b[k + 0x79];
            c.attack = b[k + 0x7A];
            c.teleport = b[k + 0x7B] != 0;
            c.no_avoidance = b[k + 0x7C] != 0;
            c.glue = b[k + 0x7D] != 0;
            c.junction_exit = std::int8_t(b[k + 0x7E]);
            c.route = b[k + 0x7F];
            c.spline = reference(nf::load<std::uint32_t>(b, k + 0x80), "AISp", 112);
            c.guns = b[k + 0x87] != 0 || b[k + 0x92] != 0;
            c.rockets = b[k + 0x90] != 0;
            c.missiles = b[k + 0x91] != 0;
            c.accuracy = std::int8_t(b[k + 0x93]);
            c.damage = std::int8_t(b[k + 0x94]);
            out.commands.push_back(c);
        }
    }
    for (const CarpEntry* entry : track.find("AIEl")) {
        const Bytes b = track.payload(*entry, entry->size);
        for (std::size_t k = 0; k + 256 <= b.size(); k += 256) {
            AiElement e;
            e.forward = vec3(b, k + 0x20);
            e.position = vec3(b, k + 0x30);
            e.flags = nf::load<std::uint16_t>(b, k + 0x40);
            e.difficulty_filter = nf::load<std::uint16_t>(b, k + 0x42);
            e.kind = i32(b, k + 0x44);
            e.health = nf::load<float>(b, k + 0x4C);
            e.default_command = reference(nf::load<std::uint32_t>(b, k + 0xF8), "AICo", 160);
            if (e.kind == 1) {
                e.model = std::string(load_cstr(b.subspan(k, 256), 0x54));
                e.helicopter = b[k + 0x77] != 0;
                const int crew = std::clamp(i32(b, k + 0x7C), 0, 3);
                for (int r = 0; r < crew; ++r) {
                    const std::size_t at = k + 0x80 + std::size_t(r) * 0x20;
                    e.crew.push_back({.seat = i32(b, at), .model = i32(b, at + 4), .weapon = i32(b, at + 8),
                                      .damage_modifier = i32(b, at + 0x0C), .accuracy = i32(b, at + 0x10),
                                      .health = nf::load<float>(b, at + 0x14), .range_class = i32(b, at + 0x1C)});
                }
            } else {
                e.soldier_kind = i32(b, k + 0x58);
                e.character = i32(b, k + 0x5C);
                e.weapon = i32(b, k + 0x60);
                e.damage_modifier = i32(b, k + 0x64);
                e.accuracy = i32(b, k + 0x68);
                e.entry = i32(b, k + 0x70);
                e.range_class = i32(b, k + 0x74);
            }
            out.elements.push_back(std::move(e));
        }
    }
    return out;
}

}  // namespace nf::driving

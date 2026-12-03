#include "tools/nfdump_driving.hpp"

#include <map>
#include <cstring>
#include <cmath>
#include <algorithm>
#include <cstdio>
#include <exception>
#include <string>

#include "assets/big_archive.hpp"
#include "assets/carp_file.hpp"
#include "driving/attributes.hpp"
#include "driving/camera_ini.hpp"
#include "driving/driving_level.hpp"
#include "driving/event_names.hpp"
#include "driving/mission_data.hpp"
#include "driving/track_collision.hpp"

namespace nf {
namespace {

bool ends_with(const std::string& s, const char* suffix) {
    const std::string x(suffix);
    return s.size() >= x.size() && std::equal(x.rbegin(), x.rend(), s.rbegin(), [](char a, char b) { return std::tolower(a) == std::tolower(b); });
}

}  // namespace

std::size_t validate_driving(const std::filesystem::path& gamedir) {
    namespace fs = std::filesystem;
    if (!fs::exists(gamedir / "DRIVING")) {
        std::printf("driving: no DRIVING directory in %s, skipped\n", gamedir.string().c_str());
        return 0;
    }
    std::size_t failures = 0;
    auto fail = [&](const std::string& what, const std::exception& e) {
        std::printf("  FAIL %s: %s\n", what.c_str(), e.what());
        ++failures;
    };
    std::vector<std::string> archives;
    for (const auto& l : driving::driving_levels()) archives.emplace_back(l.viv);
    archives.push_back("MISC");

    for (const std::string& viv : archives) {
        const fs::path file = gamedir / "DRIVING" / (viv + ".VIV");
        std::size_t members = 0, crps = 0, cars = 0, texts = 0;
        try {
            BigArchive archive(file);
            for (const BigEntry& entry : archive.entries()) {
                try {
                    const std::vector<std::uint8_t> data = archive.read(entry);
                    ++members;
                    if (ends_with(entry.path, ".crp")) {
                        ++crps;
                        const CarpFile carp(data);
                        const ElfImage elf = carp.load_elf();
                        if (entry.path.find("\\track\\") != std::string::npos) {
                            const driving::CollisionStats stats = driving::validate_collision(carp);
                            const driving::SceneMesh scene = driving::build_track_scene(carp, elf);
                            std::printf("  %s: %zu instances (%zu without geometry), %zu collision triangles\n", entry.path.c_str(),
                                        scene.instances, scene.unresolved, stats.triangles);
                            failures += driving::validate_mission(carp, viv + ":" + entry.path);
                        } else if (entry.path.find("\\car\\model\\") != std::string::npos) {
                            ++cars;
                            const auto parts = driving::build_vehicle_parts(carp, elf);
                            // Tiny objects (e.g. `fodbase`) carry no mesh at all.
                            if (parts.empty() && elf.data.size() > 4096) throw FormatError("vehicle model has no geometry");
                        }
                    } else if (ends_with(entry.path, ".atr") || ends_with(entry.path, ".tun")) {
                        ++texts;
                        driving::Attributes::parse_flat(std::string(data.begin(), data.end()));
                    } else if (ends_with(entry.path, "camera.ini")) {
                        ++texts;
                        driving::CameraIni::parse(std::string(data.begin(), data.end()));
                    }
                } catch (const std::exception& e) {
                    fail(viv + ":" + entry.path, e);
                }
            }
        } catch (const std::exception& e) {
            fail(viv, e);
        }
        std::printf("driving %s: %zu members, %zu .crp (%zu vehicles), %zu text files\n", viv.c_str(), members, crps, cars, texts);
    }
    std::printf("driving: %zu failures\n", failures);
    return failures;
}

int dump_driving_script(const std::filesystem::path& gamedir, const std::string& level) {
    const driving::LevelDesc* desc = nullptr;
    for (const auto& l : driving::driving_levels())
        if (l.name == level) desc = &l;
    if (!desc) {
        std::printf("unknown driving level '%s'\n", level.c_str());
        return 2;
    }
    BigArchive archive(gamedir / "DRIVING" / (std::string(desc->viv) + ".VIV"));
    const BigEntry* entry = archive.find("data\\track\\" + std::string(desc->track) + ".crp");
    if (!entry) {
        std::printf("%s: no track file %s\n", level.c_str(), std::string(desc->track).c_str());
        return 1;
    }
    const std::vector<std::uint8_t> data = archive.read(*entry);
    const CarpFile carp(data);
    const auto u16 = [](Bytes b, std::size_t o) { return load<std::uint16_t>(b, o); };
    const auto u32 = [](Bytes b, std::size_t o) { return load<std::uint32_t>(b, o); };
    const auto f32 = [](Bytes b, std::size_t o) { return load<float>(b, o); };

    int mission_group = -1;
    for (const CarpEntry& e : carp.entries())
        if (!e.is_head && (e.tag == "Rule" || e.tag == "MSet")) mission_group = e.group;
    std::map<int, std::string> sr;
    for (const CarpEntry& e : carp.entries())
        if (e.tag == "sr" && e.group == mission_group && e.index >= 0 && !e.is_head)
            sr[e.index] = std::string(load_cstr(carp.payload(e), 0));
    // A reference word is {u16 index, two tag characters}: 'sr' names an object, 'el' an event list.
    const auto describe = [&](std::uint32_t word) -> std::string {
        char text[96];
        const std::uint32_t tag = word >> 16;
        if (tag == 0x7372) {
            const auto it = sr.find(int(word & 0xFFFF));
            return it == sr.end() ? "sr#" + std::to_string(word & 0xFFFF) + "(?)" : "<" + it->second + ">";
        }
        if (tag == 0x656c) return "el#" + std::to_string(word & 0xFFFF);
        float value;
        std::memcpy(&value, &word, 4);
        if (word != 0 && std::isfinite(value) && std::fabs(value) >= 1e-3f && std::fabs(value) < 1e6f) {
            std::snprintf(text, sizeof(text), "%g", value);
            return text;
        }
        if (word < 0x10000) return std::to_string(word);
        std::snprintf(text, sizeof(text), "0x%08x", word);
        return text;
    };

    std::printf("== %s (%s, %s): mission group %d, %zu sr names\n", level.c_str(), std::string(desc->viv).c_str(),
                std::string(desc->track).c_str(), mission_group, sr.size());
    std::size_t index = 0;
    for (const CarpEntry* x : carp.find("Trgr")) {
        const Bytes b = carp.payload(*x, x->size);
        for (std::size_t k = 0; k + 64 <= b.size(); k += 64, ++index) {
            std::printf("trigger %3zu  pos (%.1f %.1f %.1f) radius %.1f flags 0x%08x  half (%.1f %.1f %.1f)  events %s\n", index,
                        f32(b, k), f32(b, k + 4), f32(b, k + 8), f32(b, k + 12), u32(b, k + 16), f32(b, k + 0x2C),
                        f32(b, k + 0x14), f32(b, k + 0x3C), describe(u32(b, k + 0x18)).c_str());
        }
    }
    index = 0;
    for (const CarpEntry* x : carp.find("Rule")) {
        const Bytes b = carp.payload(*x, x->size);
        for (std::size_t k = 0; k + 32 <= b.size(); k += 32, ++index) {
            const std::string_view rule = driving::rule_name(u32(b, k));
            std::printf("rule %3zu  %-16s a %s  b %s  events %s  params", index,
                        rule.empty() ? "(unknown type)" : std::string(rule).c_str(), describe(u32(b, k + 4)).c_str(),
                        describe(u32(b, k + 8)).c_str(), describe(u32(b, k + 12)).c_str());
            for (std::size_t i = 0; i < 4; ++i) std::printf(" %s", describe(u32(b, k + 16 + 4 * i)).c_str());
            std::printf("\n");
        }
    }
    std::map<std::uint32_t, std::size_t> used;
    for (const CarpEntry* x : carp.find("el")) {
        if (x->group != mission_group) continue;
        const Bytes b = carp.payload(*x);
        if (b.size() < 16) continue;
        const std::size_t count = u32(b, 0);
        if (count > (b.size() - 16) / 16) continue;
        std::printf("el#%d  (%zu events)\n", x->index, count);
        for (std::size_t i = 0; i < count; ++i) {
            const std::size_t header = 16 + i * 16;
            const std::uint32_t id = u32(b, header), length = u32(b, header + 4), relative = u32(b, header + 8);
            const std::string_view name = driving::event_name(id);
            ++used[id];
            std::printf("    %3u %-28s", id, name.empty() ? "(unregistered)" : std::string(name).c_str());
            if (relative <= b.size() - header && length <= b.size() - (header + relative)) {
                const Bytes args = b.subspan(header + relative, length);
                for (std::size_t o = 0; o + 4 <= args.size(); o += 4) std::printf(" %s", describe(u32(args, o)).c_str());
            } else {
                std::printf(" (arguments out of range: length %u offset %u)", length, relative);
            }
            if (u32(b, header + 12) != 0) std::printf("   [header word 3 = 0x%x]", u32(b, header + 12));
            std::printf("\n");
        }
    }
    std::printf("event types used:");
    for (const auto& [id, n] : used) {
        const std::string_view name = driving::event_name(id);
        std::printf(" %s(%u)x%zu", name.empty() ? "?" : std::string(name).c_str(), id, n);
    }
    std::printf("\n");
    (void)u16;
    return 0;
}

}  // namespace nf

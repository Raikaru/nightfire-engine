#include "tools/nfdump_driving.hpp"

#include <map>
#include <vector>
#include <cstring>
#include <cmath>
#include <algorithm>
#include <cstdio>
#include <exception>
#include <string>

#include "assets/big_archive.hpp"
#include "assets/carp_file.hpp"
#include "driving/ai_records.hpp"
#include "driving/attributes.hpp"
#include "driving/camera_ini.hpp"
#include "driving/driving_level.hpp"
#include "driving/event_names.hpp"
#include "driving/script_runtime.hpp"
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
            // WTrigger::FireEvents (0x22c890): bit 0 of the halfword at +18 is "enabled"; with bit 1 set
            // the trigger disables itself after firing.
            const std::uint32_t flags = u32(b, k + 16);
            std::printf("trigger %3zu  pos (%.1f %.1f %.1f) radius %.1f  half (%.1f %.1f %.1f)  %s%s flags 0x%08x  ->  %s\n", index,
                        f32(b, k), f32(b, k + 4), f32(b, k + 8), f32(b, k + 12), f32(b, k + 0x2C), f32(b, k + 0x14),
                        f32(b, k + 0x3C), flags & 0x10000 ? "on" : "off", flags & 0x20000 ? " once" : "", flags,
                        describe(u32(b, k + 0x18)).c_str());
        }
    }
    index = 0;
    for (const CarpEntry* x : carp.find("Rule")) {
        const Bytes b = carp.payload(*x, x->size);
        for (std::size_t k = 0; k + 32 <= b.size(); k += 32, ++index) {
            // SMissionRule (0x209318) and DoRule (0x2096d0): word 1 holds three flags, word 2 the stage the
            // rule belongs to, word 3 the event list. An enabled rule runs its list when its test differs
            // from the negate flag, and a once rule then disables itself.
            const std::uint32_t type = u32(b, k), flags = u32(b, k + 4), stage = u32(b, k + 8);
            const std::string_view rule = driving::rule_name(type);
            std::printf("rule %3zu  stage %-3s %s%s%s  ", index, stage == 0xFFFFFFFFu ? "any" : std::to_string(stage).c_str(),
                        flags & 1 ? "on" : "off", flags & 2 ? " once" : "", flags & 4 ? " negated" : "");
            const std::uint32_t p0 = u32(b, k + 16), p1 = u32(b, k + 20), p2 = u32(b, k + 24), p3 = u32(b, k + 28);
            const auto target = [&] {   // SMissionRuleTarget (0x209738): kind 4 carries a reference
                return "target kind " + std::to_string(p0) + (p0 == 4 ? " " + describe(p1) : std::string{});
            };
            switch (type) {
            case 0: std::printf("SRuleAlways"); break;
            case 6: std::printf("SRuleProg(programmer event %u)", p0); break;
            case 9: {   // SRuleTimer (0x20a858, test 0x20a940): the timer's seconds cross the threshold
                float seconds;
                std::memcpy(&seconds, &p2, 4);
                std::printf("SRuleTimer(timer %u %s %g s)", p0, p1 ? "rises past" : "falls below", seconds);
                break;
            }
            case 13: std::printf("SRuleDifficulty(%u)", p0); break;
            case 14: std::printf("SRuleProgCounter(counter %u, %d, %d)", p0, std::int32_t(p1), std::int32_t(p2)); break;
            case 2: case 3: case 4: case 7: case 8: case 10: case 11: case 12:
                std::printf("%s(%s, %s, %s)", std::string(rule).c_str(), target().c_str(), describe(p2).c_str(),
                            describe(p3).c_str());
                break;
            default:
                std::printf("%s(%s, %s, %s, %s)", rule.empty() ? "(unknown type)" : std::string(rule).c_str(),
                            describe(p0).c_str(), describe(p1).c_str(), describe(p2).c_str(), describe(p3).c_str());
            }
            std::printf("  ->  %s\n", describe(u32(b, k + 12)).c_str());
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
            const driving::EventInfo* info = driving::event_info(id);
            ++used[id];
            std::printf("    %3u %s(", id, info ? std::string(info->name).c_str() : "(unregistered)");
            if (relative <= b.size() - header && length <= b.size() - (header + relative)) {
                const Bytes args = b.subspan(header + relative, length);
                // Parameter types from the symbol file label the fields when they line up one to one.
                std::vector<std::string_view> types;
                if (info && !info->context && info->params.find("...") == std::string_view::npos) {
                    std::string_view rest = info->params;
                    while (!rest.empty()) {
                        const auto comma = rest.find(", ");
                        types.push_back(rest.substr(0, comma));
                        rest = comma == std::string_view::npos ? std::string_view{} : rest.substr(comma + 2);
                    }
                    if (types.size() != info->fields.size()) types.clear();
                }
                const std::string_view fields = info ? info->fields : std::string_view{};
                bool first = true;
                for (std::size_t o = 4, field = 0; o + 4 <= args.size(); o += 4, ++field) {
                    const std::uint32_t word = u32(args, o);
                    std::string text;
                    const char kind = field < fields.size() ? fields[field] : '+';
                    char number[48];
                    if (kind == 'f') {
                        float value;
                        std::memcpy(&value, &word, 4);
                        std::snprintf(number, sizeof(number), "%g", value);
                        text = number;
                    } else if (kind == 'i') {
                        std::snprintf(number, sizeof(number), std::int32_t(word) > -65536 && std::int32_t(word) < 1000000 ? "%d" : "0x%08x",
                                      word);
                        text = number;
                    } else {
                        text = describe(word);
                        if (kind == '+') text = "+" + text;   // past the fields the constructor callback reads
                    }
                    if (field < types.size()) text = std::string(types[field]) + " " + text;
                    std::printf("%s%s", first ? "" : ", ", text.c_str());
                    first = false;
                }
                std::printf(")%s", info && info->context ? "  [also uses the firing context]" : "");
            } else {
                std::printf(" arguments out of range: length %u offset %u)", length, relative);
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

int dump_driving_ai(const std::filesystem::path& gamedir, const std::string& level) {
    const driving::LevelDesc* desc = nullptr;
    for (const auto& l : driving::driving_levels())
        if (l.name == level) desc = &l;
    if (!desc) {
        std::fprintf(stderr, "unknown driving level '%s'\n", level.c_str());
        return 1;
    }
    driving::DrivingLevel loaded(gamedir, *desc);
    const driving::AiRecords ai = driving::AiRecords::load(loaded.carp());
    for (std::size_t i = 0; i < ai.splines.size(); ++i) std::printf("spline %2zu %s\n", i, ai.splines[i].c_str());
    for (std::size_t i = 0; i < ai.elements.size(); ++i) {
        const auto& e = ai.elements[i];
        std::printf("element %2zu kind %d flags %02x diff %d hp %g at (%.1f, %.1f, %.1f) default %d", i, e.kind, e.flags,
                    e.difficulty_filter, e.health, e.position[0], e.position[1], e.position[2], e.default_command);
        if (e.kind == 1) {
            std::printf(" %s%s", e.model.c_str(), e.helicopter ? " (helicopter)" : "");
            for (const auto& c : e.crew)
                std::printf(" [seat %d model %d weapon %d dmg %d acc %d hp %g range %d]", c.seat, c.model, c.weapon,
                            c.damage_modifier, c.accuracy, c.health, c.range_class);
        } else {
            std::printf(" soldier kind %d char %d weapon %d dmg %d acc %d entry %d range %d", e.soldier_kind, e.character,
                        e.weapon, e.damage_modifier, e.accuracy, e.entry, e.range_class);
        }
        std::printf("\n");
    }
    for (std::size_t i = 0; i < ai.commands.size(); ++i) {
        const auto& c = ai.commands[i];
        std::printf("command %2zu nav %d attack %d target %d (%.1f, %.1f, %.1f) min %g height %g scaler %g limit %g rof %g "
                    "count %g start %g route %d spline %d%s%s%s%s acc %d dmg %d\n", i, c.navigate, c.attack, c.target_mode,
                    c.target[0], c.target[1], c.target[2], c.min_distance, c.height, c.speed_scaler, c.speed_limit,
                    c.rate_of_fire, c.count, c.start_speed, c.route, c.spline, c.teleport ? " teleport" : "",
                    c.guns ? " guns" : "", c.rockets ? " rockets" : "", c.missiles ? " missiles" : "", c.accuracy, c.damage);
    }
    return 0;
}

int dump_driving_vehicle(const std::filesystem::path& gamedir, const std::string& level, const std::string& car) {
    const driving::LevelDesc* desc = nullptr;
    for (const auto& l : driving::driving_levels())
        if (l.name == level) desc = &l;
    if (!desc) {
        std::fprintf(stderr, "unknown driving level '%s'\n", level.c_str());
        return 1;
    }
    driving::DrivingLevel loaded(gamedir, *desc);
    const driving::Attributes attrs = loaded.vehicle_attributes(car);
    for (const char* key : {"AIC_ESNOW_POS", "AIC_EVGUN_POS", "AIC_EVDRI_POS", "AIC_BOND_POS", "AIC_PASS_POS"})
        if (attrs.has(key)) {
            const auto v = attrs.get_vec4(key);
            std::printf("%s = (%.3f, %.3f, %.3f)\n", key, v[0], v[1], v[2]);
        }
    const auto bytes = loaded.read_file("data\\car\\model\\" + car + ".crp");
    const CarpFile carp(bytes);
    const auto parts = driving::build_vehicle_parts(carp, carp.load_elf(), true);
    const auto bounds = [](const driving::SceneMesh& mesh, const char* label, int id) {
        float lo[3] = {1e9f, 1e9f, 1e9f}, hi[3] = {-1e9f, -1e9f, -1e9f};
        std::size_t count = 0;
        for (const auto& batch : mesh.batches)
            for (const auto& v : batch.vertices) {
                for (int a = 0; a < 3; ++a) lo[a] = std::min(lo[a], v.pos[a]), hi[a] = std::max(hi[a], v.pos[a]);
                ++count;
            }
        std::printf("%s %02x  %5zu verts  x %.2f..%.2f  y %.2f..%.2f  z %.2f..%.2f\n", label, id, count, lo[0],
                    hi[0], lo[1], hi[1], lo[2], hi[2]);
    };
    for (const auto& part : parts) bounds(part.mesh, "part ", part.id);
    for (int last : {9, 0x11, 0x40})
        bounds(driving::build_bound_vehicle_body(carp, parts, last), "bound", last);
    if (const CarpEntry* table = carp.find("in", 0)) {
        const Bytes instances = carp.payload(*table);
        for (std::size_t i = 0; i < table->count && (i + 1) * 64 <= instances.size(); ++i) {
            const Bytes r = instances.subspan(i * 64, 64);
            std::printf("in %2zu part %02x tag %04x at (%.3f, %.3f, %.3f)\n", i, load<std::uint16_t>(r, 28),
                        load<std::uint16_t>(r, 30), load<float>(r, 48), load<float>(r, 52), load<float>(r, 56));
        }
    }
    return 0;
}

int run_driving_script(const std::filesystem::path& gamedir, const std::string& level, int trigger, float seconds) {
    const driving::LevelDesc* desc = nullptr;
    for (const auto& l : driving::driving_levels())
        if (l.name == level) desc = &l;
    if (!desc) {
        std::printf("unknown driving level '%s'\n", level.c_str());
        return 2;
    }
    BigArchive archive(gamedir / "DRIVING" / (std::string(desc->viv) + ".VIV"));
    const BigEntry* entry = archive.find("data\\track\\" + std::string(desc->track) + ".crp");
    if (!entry) return 1;
    const std::vector<std::uint8_t> data = archive.read(*entry);
    const CarpFile carp(data);
    driving::ScriptRuntime script(carp);

    struct Log : driving::ScriptRuntime::Host {
        const driving::ScriptRuntime* script = nullptr;
        float time = 0;
        std::size_t events = 0;
        void event(const driving::ScriptEvent& e, bool immediate) override {
            ++events;
            const driving::EventInfo* info = driving::event_info(e.id);
            std::printf("%7.2f s  stage %-2d %s %s(", time, script->stage(), immediate ? "now  " : "queue",
                        info ? std::string(info->name).c_str() : "?");
            for (std::size_t i = 0; i < e.args.size(); ++i) {
                const driving::ScriptArg& a = e.args[i];
                using Kind = driving::ScriptArg::Kind;
                const char kind = info && i < info->fields.size() ? info->fields[i] : '?';
                std::printf("%s", i ? ", " : "");
                switch (a.kind) {
                case Kind::Trigger: std::printf("trigger %d", a.index); break;
                case Kind::AiElement: std::printf("ai %d", a.index); break;
                case Kind::AiController: std::printf("controller %d", a.index); break;
                case Kind::AiSpline: std::printf("spline %d", a.index); break;
                case Kind::Text: std::printf("\"%s\"", a.text.c_str()); break;
                case Kind::Instance: std::printf("instance %s", a.text.substr(a.text.rfind(':') + 1).c_str()); break;
                case Kind::EventList: std::printf("el#%d", a.index); break;
                case Kind::Unknown: std::printf("ref?"); break;
                case Kind::Number:
                    if (kind == 'f') std::printf("%g", a.as_float());
                    else std::printf("%d", a.as_int());
                }
            }
            std::printf(")\n");
        }
    } log;
    log.script = &script;
    std::printf("== %s: %zu triggers, %zu rules, %zu event lists; firing trigger %d, then %.0f s\n", level.c_str(),
                script.triggers().size(), script.rules().size(), script.lists().size(), trigger, seconds);
    script.start(log);
    if (trigger >= 0) script.fire_trigger(std::size_t(trigger), log);
    int stage = script.stage();
    for (int tick = 0; tick < int(seconds * 60.0f); ++tick) {
        log.time = float(tick + 1) / 60.0f;
        script.tick(1.0f / 60.0f, log);
        if (script.stage() != stage) {
            stage = script.stage();
            std::printf("%7.2f s  -- stage %d --\n", log.time, stage);
        }
    }
    std::printf("== %zu events handed to the host; final stage %d; timers", log.events, script.stage());
    for (int t = 0; t < 8; ++t) std::printf(" %d:%.1f", t, script.timer_seconds(t));
    std::printf("\n");
    return 0;
}

}  // namespace nf

#include "driving/script_runtime.hpp"

#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>

#include "driving/event_names.hpp"

namespace nf::driving {
namespace {

std::uint32_t u32(Bytes b, std::size_t o) { return load<std::uint32_t>(b, o); }
float f32(Bytes b, std::size_t o) { return load<float>(b, o); }

// "CARP::<<Map>>::{Trgr}::4928" -> record 4928 / stride.
int record_index(std::string_view name, std::string_view tag, int stride) {
    const std::string prefix = "CARP::<<Map>>::{" + std::string(tag) + "}::";
    if (!name.starts_with(prefix)) return -1;
    name.remove_prefix(prefix.size());
    int offset = -1;
    const auto [end, error] = std::from_chars(name.data(), name.data() + name.size(), offset);
    if (error != std::errc{} || end != name.data() + name.size() || offset < 0 || offset % stride != 0) return -1;
    return offset / stride;
}

// Event ids the runtime executes itself.
enum : unsigned {
    kCallStage = 40, kChangeStage = 41, kSetTimer = 47, kStartTimer = 48, kStopTimer = 49,
    kDisableTrigger = 53, kEnableTrigger = 54, kIncMagicCounter = 185, kSetMagicCounter = 200,
    kSetMagicCounterThreshold = 201,
};

}  // namespace

float ScriptArg::as_float() const {
    float value;
    std::memcpy(&value, &word, 4);
    return value;
}

ScriptRuntime::ScriptRuntime(const CarpFile& track) {
    thresholds_.fill(-1);
    int mission_group = -1;
    for (const CarpEntry& e : track.entries())
        if (!e.is_head && (e.tag == "Rule" || e.tag == "MSet")) mission_group = e.group;
    std::map<int, std::string> names;
    for (const CarpEntry& e : track.entries())
        if (e.tag == "sr" && e.group == mission_group && e.index >= 0 && !e.is_head)
            names[e.index] = std::string(load_cstr(track.payload(e), 0));
    const auto arg = [&](std::uint32_t word) {
        ScriptArg a;
        a.word = word;
        const std::uint32_t tag = word >> 16;
        if (tag == 0x656c) {   // {u16, 'el'}
            a.kind = ScriptArg::Kind::EventList;
            a.index = int(word & 0xFFFF);
            return a;
        }
        if (tag != 0x7372) return a;   // not {u16, 'sr'}
        a.kind = ScriptArg::Kind::Unknown;
        const auto found = names.find(int(word & 0xFFFF));
        if (found == names.end()) return a;
        a.text = found->second;
        using Kind = ScriptArg::Kind;
        const std::pair<std::string_view, std::pair<int, Kind>> records[] = {
            {"Trgr", {64, Kind::Trigger}}, {"AIEl", {256, Kind::AiElement}},
            {"AICo", {160, Kind::AiController}}, {"AISp", {112, Kind::AiSpline}},
        };
        for (const auto& [tag_name, record] : records) {
            if (const int index = record_index(a.text, tag_name, record.first); index >= 0) {
                a.kind = record.second;
                a.index = index;
                return a;
            }
        }
        if (a.text.starts_with("CHAR::")) {
            a.kind = Kind::Text;
            a.text.erase(0, 6);
        } else if (a.text.starts_with("CARP::<<Map>>::{in  ")) {
            a.kind = Kind::Instance;
        }
        return a;
    };

    for (const CarpEntry* x : track.find("Trgr")) {
        const Bytes b = track.payload(*x, x->size);
        for (std::size_t k = 0; k + 64 <= b.size(); k += 64) {
            ScriptTrigger t;
            t.pos = {f32(b, k), f32(b, k + 4), f32(b, k + 8)};
            t.radius = f32(b, k + 12);
            t.flags = u32(b, k + 16);
            const ScriptArg list = arg(u32(b, k + 0x18));
            if (list.kind == ScriptArg::Kind::EventList) t.list = list.index;
            t.right = {f32(b, k + 0x20), f32(b, k + 0x24), f32(b, k + 0x28)};
            t.forward = {f32(b, k + 0x30), f32(b, k + 0x34), f32(b, k + 0x38)};
            t.half = {f32(b, k + 0x2C), f32(b, k + 0x14), f32(b, k + 0x3C)};
            triggers_.push_back(t);
        }
    }
    for (const CarpEntry* x : track.find("Rule")) {
        const Bytes b = track.payload(*x, x->size);
        for (std::size_t k = 0; k + 32 <= b.size(); k += 32) {
            // SMissionRule::SMissionRule (0x209318).
            ScriptRule r;
            r.type = u32(b, k);
            const std::uint32_t flags = u32(b, k + 4);
            r.enabled = flags & 1;
            r.once = flags & 2;
            r.negated = flags & 4;
            r.stage = std::int32_t(u32(b, k + 8));
            const ScriptArg list = arg(u32(b, k + 12));
            if (list.kind == ScriptArg::Kind::EventList) r.list = list.index;
            for (std::size_t i = 0; i < 4; ++i) r.params[i] = arg(u32(b, k + 16 + 4 * i));
            rules_.push_back(r);
        }
    }
    for (const CarpEntry* x : track.find("el")) {
        if (x->group != mission_group || x->index < 0) continue;
        const Bytes b = track.payload(*x);
        if (b.size() < 16) continue;
        const std::size_t count = u32(b, 0);
        if (count > (b.size() - 16) / 16) continue;
        if (lists_.size() <= std::size_t(x->index)) lists_.resize(std::size_t(x->index) + 1);
        for (std::size_t i = 0; i < count; ++i) {
            const std::size_t header = 16 + i * 16;
            const std::uint32_t length = u32(b, header + 4), relative = u32(b, header + 8);
            if (relative > b.size() - header || length > b.size() - (header + relative)) continue;
            const Bytes record = b.subspan(header + relative, length);
            ScriptEvent event;
            event.id = u32(b, header);
            for (std::size_t o = 4; o + 4 <= record.size(); o += 4) event.args.push_back(arg(u32(record, o)));
            lists_[std::size_t(x->index)].push_back(std::move(event));
        }
    }
}

float ScriptRuntime::timer_seconds(int timer) const {
    return timer >= 0 && timer < kTimers ? timers_[std::size_t(timer)].seconds : 0.0f;
}

void ScriptRuntime::raise_programmer_event(int event) {
    if (event < 0) return;
    if (programmer_events_.size() <= std::size_t(event)) programmer_events_.resize(std::size_t(event) + 1);
    programmer_events_[std::size_t(event)] = true;
}

// SMissionManager::IncMagicCounter (0x206990): reaching the counter's threshold raises the programmer event
// of the same number. Counters 12 and 14 also raise events 12/13 and 14/15/16 by value.
void ScriptRuntime::increment_counter(int index) {
    if (index < 0 || index >= kCounters) return;
    const int value = ++counters_[std::size_t(index)];
    if (const int threshold = thresholds_[std::size_t(index)]; threshold >= 0 && value >= threshold)
        raise_programmer_event(index);
    if (counters_[12] == 1) raise_programmer_event(12);
    else if (counters_[12] == 2) raise_programmer_event(13);
    if (counters_[14] >= 1 && counters_[14] <= 3) raise_programmer_event(13 + counters_[14]);
}

// The constructor callbacks: the event is built into the queue, and the few events whose constructors do
// the work act here.
void ScriptRuntime::construct(const ScriptEvent& event, Host& host) {
    const auto integer = [&](std::size_t i) { return i < event.args.size() ? event.args[i].as_int() : 0; };
    switch (event.id) {
    case kChangeStage:   // SMissionManager::ChangeStage (0x206338): takes effect after this frame's rules
        pending_stage_ = integer(0);
        break;
    case kSetTimer:      // ESetTimer (0x159178): the timer restarts from `seconds` (plus one tick)
        if (const int i = integer(0); i >= 0 && i < kTimers)
            timers_[std::size_t(i)].seconds = event.args.size() > 1 ? event.args[1].as_float() : 0.0f;
        break;
    case kStartTimer:    // SMissionTimer start (0x209c08): no effect on a running timer
        if (const int i = integer(0); i >= 0 && i < kTimers && !timers_[std::size_t(i)].running) {
            timers_[std::size_t(i)].running = true;
            timers_[std::size_t(i)].scale = float(integer(1));
        }
        break;
    case kStopTimer:     // 0x209c38
        if (const int i = integer(0); i >= 0 && i < kTimers) timers_[std::size_t(i)].running = false;
        break;
    default: {
        const EventInfo* info = event_info(event.id);
        if (info && info->acts_on_construct) host.event(event, true);
    }
    }
    queue_.push_back(event);
}

// The destructors, run as the queue drains.
void ScriptRuntime::destroy(const ScriptEvent& event, Host& host) {
    const auto integer = [&](std::size_t i) { return i < event.args.size() ? event.args[i].as_int() : 0; };
    const auto trigger = [&]() -> ScriptTrigger* {
        if (event.args.empty() || event.args[0].kind != ScriptArg::Kind::Trigger) return nullptr;
        const int i = event.args[0].index;
        return i >= 0 && std::size_t(i) < triggers_.size() ? &triggers_[std::size_t(i)] : nullptr;
    };
    switch (event.id) {
    case kCallStage:          // SMissionManager::CallStage (0x206310): run that stage's rules once, now
        process_rule_list(integer(0), host);
        break;
    case kEnableTrigger:      // 0x14bcd8
        if (ScriptTrigger* t = trigger()) t->flags |= 0x10000;
        break;
    case kDisableTrigger:     // 0x14b790
        if (ScriptTrigger* t = trigger()) t->flags &= ~0x10000u;
        break;
    case kIncMagicCounter:
        increment_counter(integer(0));
        break;
    case kSetMagicCounter:    // 0x206ad0: stores value - 1, then increments
        if (const int i = integer(0); i >= 0 && i < kCounters) {
            counters_[std::size_t(i)] = integer(1) - 1;
            increment_counter(i);
        }
        break;
    case kSetMagicCounterThreshold:
        if (const int i = integer(0); i >= 0 && i < kCounters) thresholds_[std::size_t(i)] = integer(1);
        break;
    case kChangeStage: case kStartTimer: case kStopTimer:
        break;   // acted when constructed
    default: {
        const EventInfo* info = event_info(event.id);
        if (!info || info->acts_on_destroy) host.event(event, false);
    }
    }
}

void ScriptRuntime::drain(Host& host) {
    // A destroyed event can run more lists (ECallStage), which queue more events behind it.
    for (int guard = 0; !queue_.empty() && guard < 100000; ++guard) {
        const ScriptEvent event = std::move(queue_.front());
        queue_.pop_front();
        destroy(event, host);
    }
}

void ScriptRuntime::run_list(int list, Host& host) {
    if (list < 0 || std::size_t(list) >= lists_.size()) return;
    for (const ScriptEvent& event : lists_[std::size_t(list)]) construct(event, host);
}

void ScriptRuntime::start(Host& host) {
    running_ = true;
    for (std::size_t i = 0; i < triggers_.size(); ++i) {
        const int list = triggers_[i].list;
        if (list < 0 || std::size_t(list) >= lists_.size()) continue;
        if (std::ranges::any_of(lists_[std::size_t(list)], [](const ScriptEvent& e) { return e.id == 22; }))
            fire_trigger(i, host);
    }
}

namespace {

// Separating-axis test of two oriented boxes: centres, unit axes and half-extents.
bool boxes_overlap(const Vec3& ca, const Vec3 (&a)[3], const Vec3& ha, const Vec3& cb, const Vec3 (&b)[3],
                   const Vec3& hb) {
    float r[3][3], ar[3][3];
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) {
            r[i][j] = dot(a[i], b[j]);
            ar[i][j] = std::abs(r[i][j]) + 1e-5f;
        }
    const Vec3 d = cb - ca;
    const float t[3] = {dot(d, a[0]), dot(d, a[1]), dot(d, a[2])};
    for (int i = 0; i < 3; ++i)
        if (std::abs(t[i]) > ha[i] + hb[0] * ar[i][0] + hb[1] * ar[i][1] + hb[2] * ar[i][2]) return false;
    for (int j = 0; j < 3; ++j)
        if (std::abs(t[0] * r[0][j] + t[1] * r[1][j] + t[2] * r[2][j]) >
            ha[0] * ar[0][j] + ha[1] * ar[1][j] + ha[2] * ar[2][j] + hb[j]) return false;
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) {
            const int i1 = (i + 1) % 3, i2 = (i + 2) % 3, j1 = (j + 1) % 3, j2 = (j + 2) % 3;
            const float ra = ha[i1] * ar[i2][j] + ha[i2] * ar[i1][j];
            const float rb = hb[j1] * ar[i][j2] + hb[j2] * ar[i][j1];
            if (std::abs(t[i2] * r[i1][j] - t[i1] * r[i2][j]) > ra + rb) return false;
        }
    return true;
}

// WTrigger's vehicle test (0x22eb28).
bool touches(const ScriptTrigger& t, const ScriptToucher& v) {
    const Vec3 d = t.pos - v.pos;
    const float reach = (v.radius + t.radius) * (v.radius + t.radius);
    const bool heading = !(t.bits() & 0x800) || dot(t.forward, v.velocity) >= 0;
    const float height = t.half[1];
    switch (t.shape()) {
    case 2:
        return dot(d, d) < reach && heading;
    case 3:
        return d[0] * d[0] + d[2] * d[2] < reach && heading &&
               t.pos[1] <= v.pos[1] + v.radius && v.pos[1] - v.radius < t.pos[1] + height;
    case 1: {
        if (!(d[0] * d[0] + d[2] * d[2] < reach && heading)) return false;
        const Vec3 up = t.bits() & 0x1000 ? cross(t.forward, t.right) : Vec3{0, 1, 0};
        const Vec3 trigger_axes[3] = {t.right, up, t.forward};
        const Vec3 vehicle_axes[3] = {v.right, v.up, v.forward};
        return boxes_overlap(t.pos + up * (height * 0.5f), trigger_axes,
                             {t.half[0] * 0.5f, height * 0.5f, t.half[2] * 0.5f}, v.pos, vehicle_axes, v.half);
    }
    default:
        return false;   // the original reports an unsupported shape
    }
}

// A segment against the trigger's shape. The original's test is 0x22e3a0; this is the same geometry
// written out, not a transcription of it.
bool crosses(const ScriptTrigger& t, const Vec3& from, const Vec3& to) {
    const float height = t.half[1];
    const Vec3 travel = to - from;
    switch (t.shape()) {
    case 2: {
        const float span = dot(travel, travel);
        const float along = span > 0 ? std::clamp(dot(t.pos - from, travel) / span, 0.0f, 1.0f) : 0.0f;
        const Vec3 nearest = from + travel * along - t.pos;
        return dot(nearest, nearest) < t.radius * t.radius;
    }
    case 1:
    case 3: {
        // Slab test in the shape's own frame. The cylinder is tested as its bounding box first.
        const bool box = t.shape() == 1;
        const Vec3 up = box && (t.bits() & 0x1000) ? cross(t.forward, t.right) : Vec3{0, 1, 0};
        const Vec3 axes[3] = {box ? t.right : Vec3{1, 0, 0}, up, box ? t.forward : Vec3{0, 0, 1}};
        const Vec3 half = box ? Vec3{t.half[0] * 0.5f, height * 0.5f, t.half[2] * 0.5f}
                              : Vec3{t.radius, height * 0.5f, t.radius};
        const Vec3 start = from - (t.pos + up * (height * 0.5f));
        float enter = 0, leave = 1;
        for (int a = 0; a < 3; ++a) {
            const float s = dot(start, axes[a]), d = dot(travel, axes[a]);
            if (std::abs(d) < 1e-6f) {
                if (std::abs(s) > half[a]) return false;
                continue;
            }
            float t0 = (-half[a] - s) / d, t1 = (half[a] - s) / d;
            if (t0 > t1) std::swap(t0, t1);
            enter = std::max(enter, t0);
            leave = std::min(leave, t1);
            if (enter > leave) return false;
        }
        if (box) return true;
        // Closest approach of the clipped span to the cylinder's axis, in the ground plane.
        const Vec3 a = start + travel * enter, b = travel * (leave - enter);
        const float span = b[0] * b[0] + b[2] * b[2];
        const float along = span > 0 ? std::clamp(-(a[0] * b[0] + a[2] * b[2]) / span, 0.0f, 1.0f) : 0.0f;
        const float x = a[0] + b[0] * along, z = a[2] + b[2] * along;
        return x * x + z * z < t.radius * t.radius;
    }
    default:
        return false;
    }
}

}  // namespace

void ScriptRuntime::shoot(const Vec3& from, const Vec3& to, unsigned type, Host& host) {
    for (std::size_t i = 0; i < triggers_.size(); ++i) {
        const ScriptTrigger& t = triggers_[i];
        if (!t.enabled() || (t.bits() & 0x2000) || !(t.bits() & type)) continue;
        if (crosses(t, from, to)) fire_trigger(i, host);
    }
}

void ScriptRuntime::blast(const Vec3& pos, float radius, Host& host) {
    for (std::size_t i = 0; i < triggers_.size(); ++i) {
        const ScriptTrigger& t = triggers_[i];
        if (!t.enabled() || (t.bits() & 0x2000) || !(t.bits() & kBlast)) continue;
        const float dx = t.pos[0] - pos[0], dz = t.pos[2] - pos[2], reach = radius + t.radius;
        if (dx * dx + dz * dz < reach * reach && t.pos[1] <= pos[1] + radius && pos[1] - radius < t.pos[1] + t.half[1])
            fire_trigger(i, host);
    }
}

void ScriptRuntime::touch(const ScriptToucher& vehicle, unsigned type, Host& host) {
    for (std::size_t i = 0; i < triggers_.size(); ++i) {
        const ScriptTrigger& t = triggers_[i];
        // The gate every pass shares (0x22d4b4): enabled, not 0x2000, of this type. Bit 0x400 only blocks
        // while the manager's word +8 is zero, and load sets that word to 1.
        if (!t.enabled() || (t.bits() & 0x2000) || !(t.bits() & type)) continue;
        if (touches(t, vehicle)) fire_trigger(i, host);
    }
}

void ScriptRuntime::fire_trigger(std::size_t index, Host& host) {
    if (index >= triggers_.size()) return;
    ScriptTrigger& t = triggers_[index];
    if (!t.enabled()) return;
    run_list(t.list, host);
    if (t.flags & 0x20000) t.flags &= ~0x10000u;   // WTrigger::FireEvents (0x22c890): fire once
    drain(host);
}

bool ScriptRuntime::test(ScriptRule& rule, Host& host) {
    const auto& p = rule.params;
    // Crossing tests fire on the tick a value passes the threshold, by comparing with the previous value.
    const auto crossed = [&](float value, float threshold, bool rising) {
        const bool had = rule.has_previous;
        const float before = rule.previous;
        rule.previous = value;
        rule.has_previous = true;
        if (!had) return false;
        return rising ? threshold < value && before <= threshold : value < threshold && threshold <= before;
    };
    const int target_kind = p[0].as_int(), target = p[1].index;
    switch (rule.type) {
    case 0: return true;                                                        // SRuleAlways (0x209df0)
    case 2: {                                                                   // SRuleDamage (0x209ff0)
        // More than the threshold of health lost since the last look.
        const float health = host.target_health(target_kind, target);
        const float lost = rule.has_previous ? rule.previous - health : 0.0f;
        rule.previous = health;
        rule.has_previous = true;
        return float(p[2].as_int()) < lost;
    }
    case 3: return host.target_health(target_kind, target) == 0;                // SRuleDeath (0x20a108)
    case 4:                                                                     // SRuleHealth (0x20a1f8)
        return crossed(host.target_health(target_kind, target), float(p[3].as_int()), p[2].as_int() != 0);
    case 6: {                                                                   // SRuleProg (0x20a420)
        const int event = p[0].as_int();
        return event >= 0 && std::size_t(event) < programmer_events_.size() && programmer_events_[std::size_t(event)];
    }
    case 7: {                                                                   // SRuleRange (0x20a5f0)
        // The whole units between the target and the player's vehicle, below the threshold (mode 0) or
        // above it. A level test: it holds for as long as the distance does. Target kind 3 is not read.
        const auto there = host.target_position(target_kind, target), here = host.target_position(0, -1);
        if (!there || !here || target_kind == 3) return false;
        const int range = int(length(*there - *here)), threshold = p[3].as_int();
        return p[2].as_int() == 0 ? range < threshold : range > threshold;
    }
    case 8: {                                                                   // SRuleSpeed (0x20a788)
        // Fires on the tick the target's whole speed passes the threshold: downwards (mode 0) or upwards.
        const int speed = int(host.target_speed(target_kind, target)), threshold = p[3].as_int();
        // The remembered speed starts at zero, so a vehicle standing still at the start does not count as
        // having just slowed down.
        const int before = int(rule.previous);
        rule.previous = float(speed);
        if (p[2].as_int() == 0) return speed < threshold && !(before < threshold);
        return speed > threshold && !(before > threshold);
    }
    case 9: {                                                                   // SRuleTimer (0x20a940)
        const int timer = p[0].as_int();
        if (timer < 0 || timer >= kTimers || !timers_[std::size_t(timer)].running) return false;
        return crossed(timers_[std::size_t(timer)].seconds, p[2].as_float(), p[1].as_int() != 0);
    }
    case 10: return host.target_property(target_kind, target, p[2].word, p[3].as_int());   // SRuleProperty
    case 13: {                                                                  // SRuleDifficulty (0x20aac0)
        // A mask: bit 0 easy, bit 1 medium, bit 2 hard.
        const std::uint32_t mask = p[0].word;
        return (mask & 1 && difficulty_ == 0) || (mask & 2 && difficulty_ == 1) || (mask & 4 && difficulty_ == 2);
    }
    case 14: {                                                                  // SRuleProgCounter (0x20af78)
        const int value = counter(p[0].as_int()), against = p[2].as_int();
        switch (p[1].as_int()) {
        case 0: return value == against;
        case 1: return value > against;
        case 2: return value < against;
        case 3: return (value & against) != 0;
        case 4: return (value & against) == 0;
        default: return false;
        }
    }
    // Not implemented yet: ammo, PIP, player dir. SRuleCollision (type 11, 0x20aec0)
    // is `return 0` in the original.
    default: return false;
    }
}

// SMissionManager::ProcessRuleList (0x206228) over the rules of one stage, each through SMissionRule::DoRule
// (0x2096d0).
void ScriptRuntime::process_rule_list(int stage, Host& host) {
    for (ScriptRule& rule : rules_) {
        if (rule.stage != stage || !rule.enabled) continue;
        if (test(rule, host) == rule.negated) continue;
        run_list(rule.list, host);
        if (rule.once) rule.enabled = false;
    }
}

void ScriptRuntime::call_stage(int stage, Host& host) {
    process_rule_list(stage, host);
    drain(host);
}

void ScriptRuntime::tick(float seconds, Host& host) {
    for (Timer& timer : timers_)
        if (timer.running) timer.seconds += timer.scale * seconds;
    // SMissionManager::ProcessRules (0x206340): the every-stage rules, then the current stage's, and only
    // then does a requested stage change take effect.
    if (running_) {
        process_rule_list(-1, host);
        process_rule_list(stage_, host);
        stage_ = pending_stage_;
    }
    drain(host);
}

}  // namespace nf::driving

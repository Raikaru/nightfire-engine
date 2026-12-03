#pragma once

#include <array>
#include <cstdint>
#include <deque>
#include <functional>
#include <string>
#include <vector>

#include "assets/carp_file.hpp"
#include "core/math.hpp"

namespace nf::driving {

// The driving game's mission script, run the way the original runs it (see docs/status.md, "How a script
// runs"): triggers and rules fire event lists; the mission manager keeps stages, timers, counters and
// programmer events. Everything here is read from DRIVING.ELF; addresses are in the definitions.
//
// The runtime owns the control flow. Events that only change that state (stages, timers, counters, trigger
// enables) are executed here. Every other event is handed to the host with its decoded arguments.

// One argument word of an event or rule, with any `sr` reference resolved.
struct ScriptArg {
    enum class Kind { Number, Trigger, AiElement, AiController, AiSpline, Instance, Text, EventList, Unknown };
    Kind kind = Kind::Number;
    std::uint32_t word = 0;   // the raw word (integer, or float bits)
    int index = -1;           // record index for Trigger / AiElement / AiController / AiSpline / EventList
    std::string text;         // the reference's name: the string for Text, the full name otherwise
    float as_float() const;
    std::int32_t as_int() const { return std::int32_t(word); }
};

struct ScriptEvent {
    unsigned id = 0;               // event_info(id) names it
    std::vector<ScriptArg> args;   // the words after the id
};

struct ScriptTrigger {
    Vec3 pos{}, right{}, forward{}, half{};
    float radius = 0;
    std::uint32_t flags = 0;       // bit 16 enabled, bit 17 disable after firing
    int list = -1;
    bool enabled() const { return flags & 0x10000; }
};

struct ScriptRule {
    unsigned type = 0;             // rule_name(type)
    bool enabled = false, once = false, negated = false;
    int stage = -1;                // -1 = every stage
    int list = -1;
    std::array<ScriptArg, 4> params{};
    float previous = 0;            // last value seen by the crossing tests (timer seconds, health)
    bool has_previous = false;
};

class ScriptRuntime {
public:
    static constexpr int kTimers = 16, kCounters = 64, kStages = 64;

    // What the script needs from the game.
    struct Host {
        virtual ~Host() = default;
        // An event the runtime does not execute itself. `immediate` is true when the original acts in the
        // event's constructor, false when it acts as the event queue drains (same frame, in order).
        virtual void event(const ScriptEvent& event, bool immediate) = 0;
        // SMissionRuleTarget::GetHealth (0x209820). `kind` 4 names an AI element by index.
        virtual float target_health(int kind, int ai_element) { (void)kind, (void)ai_element; return 1; }
        // SMissionRuleTarget::GetProperty (0x209aa0) compared by SRuleProperty.
        virtual bool target_property(int kind, int ai_element, std::uint32_t property, std::int32_t value) {
            (void)kind, (void)ai_element, (void)property, (void)value;
            return false;
        }
    };

    explicit ScriptRuntime(const CarpFile& track);

    // SMissionManager::Start: rules begin to run. Stage starts at 0.
    void start() { running_ = true; }
    // WTrigger::FireEvents for trigger `index`, if it is enabled.
    void fire_trigger(std::size_t index, Host& host);
    // One simulation tick of `seconds`: advances the timers, runs SMissionManager::ProcessRules and drains
    // the event queue (EventManager::RunEvents).
    void tick(float seconds, Host& host);

    int stage() const { return stage_; }
    float timer_seconds(int timer) const;
    int counter(int index) const { return index >= 0 && index < kCounters ? counters_[std::size_t(index)] : 0; }
    const std::vector<ScriptTrigger>& triggers() const { return triggers_; }
    const std::vector<ScriptRule>& rules() const { return rules_; }
    const std::vector<std::vector<ScriptEvent>>& lists() const { return lists_; }
    // Programmer events are raised by counters reaching their threshold and by game code.
    void raise_programmer_event(int event);

private:
    struct Timer {
        bool running = false;
        float seconds = 0;   // accumulated
        float scale = 1;     // EStartTimer's second argument: +1 counts up, -1 down
    };

    void run_list(int list, Host& host);
    void construct(const ScriptEvent& event, Host& host);
    void destroy(const ScriptEvent& event, Host& host);
    void drain(Host& host);
    void process_rule_list(int stage, Host& host);
    bool test(ScriptRule& rule, Host& host);
    void increment_counter(int index);

    std::vector<ScriptTrigger> triggers_;
    std::vector<ScriptRule> rules_;
    std::vector<std::vector<ScriptEvent>> lists_;   // indexed by `el` number
    std::deque<ScriptEvent> queue_;
    std::array<Timer, kTimers> timers_{};
    std::array<int, kCounters> counters_{};
    std::array<int, kCounters> thresholds_{};
    std::vector<bool> programmer_events_;
    bool running_ = false;
    int stage_ = 0, pending_stage_ = 0;
};

}  // namespace nf::driving

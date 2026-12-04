#pragma once

#include <array>
#include <cstdint>
#include <deque>
#include <functional>
#include <optional>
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
    std::uint32_t flags = 0;       // the word at +0x10: shape in byte 1, the flag halfword in the top half
    int list = -1;
    bool enabled() const { return flags & 0x10000; }
    // 1 oriented box (base at `pos`, `half` holds the full width, height and depth), 2 sphere,
    // 3 upright cylinder of `radius` and height `half[1]`.
    unsigned shape() const { return (flags >> 8) & 0xff; }
    // Halfword +0x12: 0x1 enabled, 0x2 disable after firing, 0x800 only when moving along `forward`,
    // 0x1000 box tilts with its axes, 0x2000 never tested. 0x4 / 0x8 / 0x40 select which vehicles fire it
    // (kToucher*), 0x10 / 0x80 characters, 0x200 the third object table, 0xC0 shots.
    unsigned bits() const { return flags >> 16; }
};

// A vehicle offered to the triggers each tick (the objects of WTriggerManager's first pass, 0x22d240).
struct ScriptToucher {
    Vec3 pos{}, velocity{};
    float radius = 0;                    // bounding radius (obj+124)
    Vec3 right{1, 0, 0}, up{0, 1, 0}, forward{0, 0, 1}, half{};   // its box, for box triggers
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
        // Where a rule's target is, for SRuleRange: kind 0 (with any element) is the player's vehicle, kind 4
        // an AI element. No answer means the rule cannot fire.
        virtual std::optional<Vec3> target_position(int kind, int ai_element) {
            (void)kind, (void)ai_element;
            return std::nullopt;
        }
        // SMissionRuleTarget::GetSpeed (0x209758): the length of the target's velocity, units a second.
        virtual float target_speed(int kind, int ai_element) { (void)kind, (void)ai_element; return 0; }
        virtual bool target_property(int kind, int ai_element, std::uint32_t property, std::int32_t value) {
            (void)kind, (void)ai_element, (void)property, (void)value;
            return false;
        }
    };

    explicit ScriptRuntime(const CarpFile& track);

    // Trigger type bits for `touch`. Which vehicle class each bit means is inferred: 225 of the 297 Alpine
    // triggers carry 0x4, so that is taken to be the player's vehicle.
    static constexpr unsigned kToucherPlayer = 0x4, kToucherAi = 0x8, kToucherOther = 0x40;

    // Rules begin to run and the load-time pass (0x22cd30) fires every trigger whose list holds
    // EStartMission. Stage starts at 0.
    void start(Host& host);
    // WTriggerManager's per-frame vehicle pass (0x22d240 with the test at 0x22eb28): fires every enabled
    // trigger of type `type` that the vehicle touches.
    void touch(const ScriptToucher& vehicle, unsigned type, Host& host);
    // The segment pass (0x22def0 with the test at 0x22e3a0): fires every enabled trigger of type `type`
    // that the segment from `from` to `to` crosses. The player's shots are offered as kShotPlayer.
    static constexpr unsigned kShotPlayer = 0xC0, kShotOther = 0x40;
    void shoot(const Vec3& from, const Vec3& to, unsigned type, Host& host);
    // The second object pass (0x22dae8 with the cylinder test at 0x22eec0), offered an explosion: fires
    // every enabled trigger of type 0x10 within reach. That the pass's objects are explosions is inferred:
    // these triggers sit on the barrel clusters whose blast brings down the tower and the ammo shack.
    static constexpr unsigned kBlast = 0x10;
    void blast(const Vec3& pos, float radius, Host& host);
    // WTrigger::FireEvents for trigger `index`, if it is enabled.
    void fire_trigger(std::size_t index, Host& host);
    // One simulation tick of `seconds`: advances the timers, runs SMissionManager::ProcessRules and drains
    // the event queue (EventManager::RunEvents).
    void tick(float seconds, Host& host);

    // SMissionManager::CallStage (0x206310): run that stage's rules once, now. Props call it from their own
    // event lists (the castle gate's door calls stage 16 when it is destroyed).
    void call_stage(int stage, Host& host);
    // 0 easy, 1 medium, 2 hard (manager +952), read by SRuleDifficulty.
    void set_difficulty(int difficulty) { difficulty_ = difficulty; }
    // Whether a timer is running (timer_seconds gives its value; it counts down when started with scale -1).
    bool timer_running(int timer) const { return timer >= 0 && timer < kTimers && timers_[std::size_t(timer)].running; }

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
    int stage_ = 0, pending_stage_ = 0, difficulty_ = 0;
};

}  // namespace nf::driving

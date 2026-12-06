#include "game/objects.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <utility>

#include "assets/nav_data.hpp"
#include "assets/anim.hpp"
#include "assets/character.hpp"
#include "assets/collision.hpp"  // parse_collision (script-driven mover bounds)
#include "assets/cutscene.hpp"  // spline_eval3d / slerp_acc (framelist eval)
#include "game/damage.hpp"
#include "game/player.hpp"
#include "game/player_basis.hpp"
#include "game/script_player.hpp"
#include "game/sp_common.hpp"  // SwitchChannels
#include "game/weapons.hpp"

namespace nf {

namespace {

// Param keys: Create functions read `level_tag+0x2c+4*key`, i.e. StaticInstance::param(key).
std::uint32_t uparam(const StaticInstance& s, std::int32_t key) { return s.param(key); }
 std::uint16_t uparam16(const StaticInstance& s, std::int32_t key) {
     return std::uint16_t(s.param(key) & 0xFFFF);
 }
 // `Mine_Create` reads damage/radius as ints: exact float conversion, except negative odds
 // round up (`(v & 1 | v >> 1) * 2`, arithmetic shift). Params are non-negative on the disc.
 float mine_param_float(std::int32_t v) {
     if (v >= 0) return float(v);
     const std::int32_t h = (v & 1) | (v >> 1);
     return float(h) + float(h);
 }

float dist2(const std::array<float, 3>& a, const std::array<float, 3>& b) {
    const float dx = a[0] - b[0], dy = a[1] - b[1], dz = a[2] - b[2];
    return dx * dx + dy * dy + dz * dz;
}

// Volume classes for the touch tests (model collision at the static transform; exits
// (232) and movies (244) carry authored box volumes like the other triggers).
constexpr std::uint32_t kCountdownBase = 0x07000014;
constexpr std::uint16_t kControlCenterEntered = 8;
constexpr std::uint16_t kRookScene = 9;
constexpr std::array<std::uint16_t, 6> kCountdownReturnPlates{12, 15, 17, 18, 33, 42};
constexpr std::uint16_t kRookDeployment = 74;
constexpr std::uint16_t kRookApproach = 13;
constexpr std::uint32_t kDeltaSector = 0x07000015;
constexpr std::uint32_t kOmegaSector = 0x07000016;
constexpr std::uint16_t kOmegaControlConsole = 36;
constexpr std::uint16_t kKikoHandoff = 27;
constexpr std::uint16_t kKikoStop = 144;
constexpr std::uint16_t kControlCenterSealed = 72;
constexpr std::uint16_t kControlCenterReleased = 133;
constexpr std::uint16_t kGeneratorPowerCut = 140;
constexpr std::uint16_t kGeneratorConsole = 160;

constexpr std::uint16_t kOfficeLaserTest = 0x37;
constexpr std::uint16_t kExecutiveLaserTest = 0x3b;
constexpr std::uint32_t kOfficeLaserConsoleScript = 0x06000667;
constexpr std::uint32_t kExecutiveLaserConsoleScript = 0x06000664;
constexpr float kLaserTestDuration = 4 * 60 * FrameTiming::kReferenceHz;
constexpr float kLaserHandoverDelay = 8 * FrameTiming::kReferenceHz;

constexpr std::uint32_t kVolumeClasses[] = {32, 40, 41, 46, 48, 49, 51, 52, 53, 217, 219, 220, 225,
                                            226, 228, 232, 234, 235, 240, 244, 249, 251, 253, 254};
bool is_volume_class(std::uint32_t cls) {
    for (std::uint32_t c : kVolumeClasses)
        if (c == cls) return true;
    return false;
}

}  // namespace

SpObjects::SpObjects(Level& level, std::uint32_t level_id, sp::SwitchChannels& channels, int difficulty)
    : level_(level), level_id_(level_id), difficulty_(difficulty), channels_(channels), trigger_volumes_(make_volumes(level)) {
    // Level-load draws (e.g. searchlight sweep phases) go to the process-global stream.
}

CollisionWorld SpObjects::make_volumes(Level& level) {
    return CollisionWorld::of_objects(level, std::span<const std::uint32_t>(kVolumeClasses, std::size(kVolumeClasses)));
}

const StaticInstance* SpObjects::statics(std::size_t placement) const {
    const MapChunk* map = level_.map() ? &level_.map()->chunk : nullptr;
    if (!map) return nullptr;
    const Placement& p = level_.placements()[placement];
    return p.instance < map->statics.size() ? &map->statics[p.instance] : nullptr;
}

std::array<float, 3> SpObjects::placement_pos(std::size_t placement) const {
    const Placement& p = level_.placements()[placement];
    return {p.transform[12], p.transform[13], p.transform[14]};
}

bool SpObjects::touch_triggers_momentary(std::uint32_t level) {
    // Development override, as for the script-player path: NF_TOUCH_MOMENTARY=all|none.
    if (const char* mode = std::getenv("NF_TOUCH_MOMENTARY")) {
        if (std::string_view(mode) == "all") return true;
        if (std::string_view(mode) == "none") return false;
    }
    switch (level) {
    case 0x0700000b:  // Night Shift, executive floor and roof
        return true;
    default:
        return false;
    }
}

bool SpObjects::sp_generic_script_players(std::uint32_t level) {
    // Development override, so a map can be tried before its entry is added below.
    if (const char* list = std::getenv("NF_SP_GENERIC")) {
        if (std::strcmp(list, "all") == 0) return true;
        if (std::strcmp(list, "none") == 0) return false;
        for (const char* at = list; *at;) {
            char* end = nullptr;
            if (std::strtoul(at, &end, 16) == level) return true;
            if (end == at) break;
            at = *end ? end + 1 : end;
        }
        return false;
    }
    switch (level) {
    case 0x07000002:  // Double Cross, second section (played and confirmed)
    case 0x07000003:  // Double Cross, third section (played and confirmed)
    case 0x07000004:  // Double Cross, assassin fight (played and confirmed)
    case 0x07000001:  // Double Cross, first section (played and confirmed)
    case 0x07000005:  // The Exchange, first section (played and confirmed)
    case 0x07000008:  // The Exchange, last section (played and confirmed)
    case 0x07000007:  // The Exchange, third section (played and confirmed)
    case 0x07000006:  // The Exchange, second section (played and confirmed)
    case 0x07000011:  // Phoenix Fire, first section (played and confirmed)
    case 0x0700000d:  // Island Infiltration, last section (played and confirmed)
    case 0x07000013:  // Phoenix Fire, third section (played and confirmed)
    case 0x0700004a:  // Phoenix Fire, lift shaft (played and confirmed)
    case 0x07000012:  // Phoenix Fire, second section (played and confirmed)
    case 0x0700000c:  // two looping players, no channels (played and confirmed)
    case 0x07000015:  // no script players
    case 0x07000014:  // Countdown, first section (played; switches confirmed)
    case 0x07000016:  // Countdown, Omega sector (played and confirmed)
    case 0x0700000a:  // Night Shift, executive floor (played and confirmed)
    case 0x0700000b:  // Night Shift, rooftop (played and confirmed)
    case 0x07000009:  // Night Shift, first section (played and confirmed)
    case 0x0700001b:  // Equinox, the space station
        return true;
    default:
        return false;
    }
}

void SpObjects::build() {
    const MapChunk* map = level_.map() ? &level_.map()->chunk : nullptr;
    if (!map) return;
    const bool phoenix_upper = level_id_ == 0x07000011;
    const bool phoenix_office = level_id_ == 0x07000012;
    {
        // Locks_Init builds four-digit codes from a mission seed. Keep the
        // code stream separate from the simulation's shared RNG.
        GameRng codes(game_rng().seed_x(), game_rng().seed_y());
        for (auto& code : keypad_codes_)
            for (char& digit : code) digit = char('0' + codes.random() % 9);
    }
    if (level_id_ >= 0x07000009 && level_id_ <= 0x0700000b) {
        transient_channels_[kOfficeLaserTest] = true;
        transient_channels_[kExecutiveLaserTest] = true;
    }
    if (level_id_ == kOmegaSector) {
        // The launch track pulses the blast volume and reuses the lift controls.
        for (unsigned channel : {80u, 141u, 148u, 243u})
            transient_channels_[channel] = true;
    }
    for (std::size_t i = 0; i < level_.placements().size(); ++i) {
        const Placement& p = level_.placements()[i];
        if (p.instance >= map->statics.size()) continue;
        const StaticInstance& s = map->statics[p.instance];
        if ((s.flags & 0x8000) != 0) continue;  // world cel, not an object
        const std::uint32_t cls = s.object_class();
        switch (cls) {
        case 0x3b: {  // DynamicObject_Create / Update
            const auto show = uparam16(s, 0);
            DynamicBlocker blocker{i, show, uparam16(s, 1), uparam(s, 3) != 0, show == 0, false, {}};
            dynamic_blockers_.push_back(blocker);
            break;
        }
        case 219: {  // Door_Create: p0 flags, p1 group, p2 unlock, p3 lock, p5/6/7 sounds
            DoorObject d;
            d.placement = i;
            d.flags = uparam16(s, 0);
            d.group = uparam16(s, 1);
            d.unlock_channel = uparam16(s, 2);
            d.lock_channel = uparam16(s, 3);
            // Door_IsLocked (0x136810): locked while the p3 channel is off, on every level. Channel 200 is
            // never set by anything, which is how the authored "Door_Locked" leaves stay shut.
            d.player_blocked = (uparam(s, 11) & 0xFF) != 0;  // DOORINFO+119: Action from a player does nothing
            d.open_sound = uparam16(s, 5);
            d.close_sound = uparam16(s, 6);
            d.locked_sound = uparam16(s, 7);
            if (d.open_sound == 0xFFFF) d.open_sound = 0;  // -1 = silent
            if (d.close_sound == 0xFFFF) d.close_sound = 0;
            if (d.locked_sound == 0xFFFF) d.locked_sound = 0;
            d.rate = 1.0f / 60.0f;  // full swing in ~1 s at 30 Hz (see `Door_Interp` advance)
            d.spline = uparam(s, 4) != 0;  // `+112 & 1`: spline vs keyframe framelist eval
            d.auto_door = (d.flags & 2) != 0;  // `obj+244 & 2`: proximity doors (data: p0 = 2)
            if (level_id_ == 0x0700004a && d.auto_door) d.drone_only = true;
            const auto state_flags = uparam(s, 8) | uparam(s, 9);
            d.opening = (state_flags & 4) != 0;
            d.progress = d.opening ? 1.0f : 0.0f;
            d.hold_open = (state_flags & 0x20) != 0;
            if (d.opening && d.unlock_channel != 0) channels_.set(d.unlock_channel, true);
            doors_.push_back(d);
            break;
        }
        case 220:
        case 234:
        case 235: {  // Trigger_Create / TouchOnce(→1) / Touch(→2)
            if ((level_id_ == 0x0700000a || level_id_ == 0x0700000b) && cls == 235 && uparam(s, 7) == 1 && uparam16(s, 0) != 0 && uparam16(s, 0) < 256) {
                laser_trips_.push_back({i, uparam16(s, 0), uparam16(s, 6), {}, 0});
                transient_channels_[uparam16(s, 0)] = true;
                break;
            }
            TriggerObject t;
            t.placement = i;
            t.type = cls == 234 ? 1 : 2;
            if (cls == 220) t.type = uparam16(s, 0);
            // Base triggers read out at key1; the Touch wrappers shuffle editor key0 there.
            t.out_channel = cls == 220 ? uparam(s, 1) : uparam(s, 0);
            for (int k = 0; k < 8; ++k) t.inputs[std::size_t(k)] = uparam16(s, 2 + k);
            t.gate_channel = uparam16(s, 10);
            t.extra = uparam16(s, 11);
            if (cls != 220) {
                // The touch wrappers move the editor class mask and shutoff into Trigger_Create's fields.
                t.touch_mask = uparam16(s, 1);
                t.disable_channel = uparam16(s, cls == 234 ? 7 : 6);
                t.gate_channel = 0;
            }
            if (level_id_ == kCountdownBase && t.out_channel == kGeneratorConsole && (t.touch_mask & 4)) {
                t.type = 1;
                t.gate_channel = kGeneratorPowerCut;
            }
            if (level_id_ == kCountdownBase && t.type == 2 && (t.touch_mask & 8) &&
                std::find(kCountdownReturnPlates.begin(), kCountdownReturnPlates.end(), t.out_channel) !=
                    kCountdownReturnPlates.end()) {
                t.momentary = true;
                transient_channels_[t.out_channel] = true;
            }
            // Trigger_Calc (0x1b1900) clears the output of every type-2 trigger each update before
            // Trigger_Update ORs the touches back in, so a Touch trigger (class 235) is on only while
            // something is inside it; TouchOnce (class 234) is the latch. The port latched both. This
            // is switched on per map, like the script-player path, so each can be replayed.
            if (cls == 235 && t.type == 2 && touch_triggers_momentary(level_id_) && t.out_channel != 0 &&
                t.out_channel < 256) {
                t.momentary = true;
                transient_channels_[t.out_channel] = true;
            }
            if (level_id_ == 0x0700000b && t.out_channel == 53 && (t.touch_mask & 4))
                t.gate_channel = 79;
            if (phoenix_office && t.out_channel == 73 && (t.touch_mask & 4))
                t.disable_channel = 0;  // the elevator reminder does not lock the security console
            if (phoenix_office && t.out_channel == 31 && (t.touch_mask & 8))
                t.gate_channel = 73;  // entering the elevator ends the floor after the override
            triggers_.push_back(t);
            break;
        }
        case 232: {  // Trigger_LoadLevelCreate (→ type 10)
            TriggerObject t;
            t.placement = i;
            t.type = 10;
            t.level_id = uparam(s, 0);  // destination bin hash (verified: all placed exits)
            t.out_channel = uparam(s, 1);
            for (int k = 0; k < 8; ++k) t.inputs[std::size_t(k)] = uparam16(s, 2 + k);
            if (level_id_ == kCountdownBase && t.level_id == kDeltaSector)
                t.touch_mask = 4;  // Delta is an Action exit with no separate activation switch.
            if (level_id_ == kDeltaSector && t.level_id == kOmegaSector && t.inputs[0] == 0) t.touch_mask = 4;
            if (phoenix_upper && t.level_id == 0x07000012) {
                // The overlapping channel-30 load point shows a false denial on approach.
                // The visible stairwell door is the exit operated by Action.
                if (t.out_channel == 30 && t.inputs[0] == 0) break;
                if (t.inputs[0] == 31) t.touch_mask = 4;
            }
            t.gate_channel = uparam16(s, 10);
            triggers_.push_back(t);
            break;
        }
        case 244: {  // Trigger_MoviePlayer (→ type 13)
            TriggerObject t;
            t.placement = i;
            t.type = 13;
            t.script_hash = uparam(s, 0);  // type-7 script hash (verified: resolves on-disc)
            t.gate_channel = uparam16(s, 10);
            triggers_.push_back(t);
            break;
        }
        case 236:
        case 237:
        case 238:
        case 239: {  // Multiplex variants: out = param 0, inputs = params 1..
            TriggerObject t;
            t.placement = i;
            t.type = cls == 236 ? 3 : cls == 237 ? 4 : cls == 238 ? 5 : 12;
            t.out_channel = uparam(s, 0);
            for (int k = 0; k < 8; ++k) t.inputs[std::size_t(k)] = uparam16(s, 1 + k);
            multiplex_.push_back(t);
            break;
        }
        case 41: {  // Switch_Create: init channels[channel] = param 3
            Switch sw;
            sw.placement = i;
            sw.channel = uparam16(s, 0);
            sw.gate = uparam16(s, 5);
            if (sw.channel != 0) channels_.set(int(sw.channel), uparam16(s, 3) != 0);
            const auto script = uparam(s, 1);
            const bool has_script = (script >> 24) == 6 && (script & 0x00ffffff) != 0;
            if (sp_generic_script_players(level_id_)) {
                // Switch_Create (0x1adcc0). Its player comes from SP_Create (0x1dc7e0): the script in
                // param 1, both modes 8, mask 4, never removed, and the switch as its linked object.
                // [INFERENCE: the original deletes a switch whose player could not be made; the port
                // keeps a switch without a script as a plain channel toggle.]
                sw.generic = true;
                sw.delay = uparam16(s, 2);
                sw.initial = sw.state = uparam16(s, 3) != 0;
                sw.one_shot = (uparam(s, 4) & 0xff) != 0;
                if (has_script) {
                    sw.anchor = script_players_.size();
                    ScriptPlayerAnchor& anchor = script_players_.emplace_back();
                    anchor.placement = i;
                    anchor.generic = anchor.switch_owned = true;
                    anchor.switch_starts_on = sw.initial;
                    anchor.hash = script;
                    anchor.hashes = {script, 0};
                    anchor.modes = {8, 8};
                    anchor.flags = 4;
                    anchor.state = 8;
                }
                switches_.push_back(sw);
                break;
            }
            switches_.push_back(sw);
            if (has_script) {
                ScriptPlayerAnchor& anchor = script_players_.emplace_back();
                anchor.placement = i;
                anchor.hash = script;
                anchor.trigger_channel = sw.channel;
                anchor.preload = true;
                anchor.switch_visual = true;
                anchor.laser_console = script == kOfficeLaserConsoleScript || script == kExecutiveLaserConsoleScript;
            }
            break;
        }
        case 226: {  // SS_Create (0x1a9c58): mode = p0, one play only = p1, operate mask = p2, value channel = p3
            // SS_Update (0x1a9948): mode 1 plays the object's own key path from the start, mode 8
            // loops it, mode 64 waits until it is operated and then plays. It is operated by a
            // touch from a class in the mask (2 bullet, 8 player, 16 drone) or by the value channel
            // being on; Action (mask 4, SS_Activate 0x1a9ea8) starts it and turns the channel on.
            // Ported here: mode 64 on its channel, mode 64 on Action, and mode 1. Not ported: mode 8,
            // operation by touch (every placed one that uses it is shot, mask 2), p1 = 0 (replay)
            // and the stop time in p5. Those objects stay still.
            const auto mode = uparam(s, 0);
            const auto mask = uparam(s, 2);
            const bool by_channel = mode == 0x40 && uparam(s, 3) != 0;
            const bool by_action = mode == 0x40 && (mask & 4) != 0;
            if ((by_channel || by_action || mode == 1) && (mask & 0x1a) == 0) {
                DoorObject motion;
                motion.placement = i;
                motion.signal_driven = true;
                motion.action_opens = (mask & 4) != 0;  // SS_Activate
                motion.open_signal = uparam16(s, 3);
                motion.open_sound = uparam16(s, 4);
                motion.spline = uparam(s, 6) != 0;
                motion.opening = mode == 1;  // plays from the first update
                doors_.push_back(motion);
            }
            // The object never writes to a channel numbered by its mode. An earlier reading made
            // every other one a touch trigger on channel p0, which on 0700000b was channel 64, the
            // one the parachute exit waits for.
            break;
        }
        case 32: {  // Break_Create (0x12c230): p0 type (2 = glass), p1 hit points, p2 collision filter
            Breakable b;
            b.placement = i;
            b.is_break = true;
            b.break_type = uparam(s, 0);
            // Break_Update / Break_ApplyDamage subtract the hit's damage and break once the total goes
            // below zero. Every pane on the disc has 0 hit points, so any damaging hit breaks it.
            b.hp = float(std::int32_t(uparam(s, 1)));
            // The object is hit through its own collision mesh and found by its world sphere
            // (Break_DoBreak). Many panes are modelled far from their placement origin, so the origin
            // is no use for either.
            const auto& model = level_.chunks()[p.chunk].chunk.models[p.model];
            b.precise_hits = !model.collision.empty();
            const Vec3 centre = transform_point(p.transform, {model.params[0], model.params[1], model.params[2]});
            b.center = {centre[0], centre[1], centre[2]};
            b.radius = std::max(model.params[3], 0.1f);
            breakables_.push_back(b);
            break;
        }
        case 225: {  // Destroy_Create: gate = param 1, out = param 0
            Breakable b;
            b.placement = i;
            b.hp = float(std::max(1u, uparam(s, 3)));
            b.gate = uparam16(s, 1);
            b.out_channel = uparam16(s, 0);
            b.sound = uparam(s, 4);
            if (level_id_ == 0x0700000d && b.gate == 31 && b.out_channel == 31) {
                // C5's panels share their break signal. GunImp rounds hurt the door
                // through Destroy_CollisionHandler before Destroy_Update sees channel 31.
                b.mounted_laser_gate = true;
                b.sound = 0; // p4 filters impact classes; the destruction has its own explosion cue.
            }
            b.center = placement_pos(i);
            const auto& models = level_.chunks()[p.chunk].chunk.models;
            b.precise_hits = !models[p.model].collision.empty();
            // Destroy_Smash starts the blast immediately and only publishes p0
            // after the countdown in p6. Preserve the generator room's cascade.
            const auto instance = p.instance;
            const bool control_center_prop = (instance >= 387 && instance <= 388) ||
                (instance >= 400 && instance <= 404) || instance == 787 ||
                (instance >= 826 && instance <= 828) || (instance >= 1009 && instance <= 1011);
            const bool rook_corridor_blast = instance == 923 || instance == 925;
            if (level_id_ == kCountdownBase && (control_center_prop || rook_corridor_blast)) {
                b.sound = 0;  // p4 is a filter mask for this class.
                b.signal_frames = float(uparam(s, 6)) * FrameTiming::kReferenceHz;
                b.blast_radius = float(uparam(s, 5)) * .01f;
                b.blast_power = std::uint8_t(uparam(s, 2));
                if (models[p.model].linked_lod >= 0) {
                    const auto& mesh = level_.mesh(p.chunk, p.model);
                    b.center = transform_point(p.transform, (mesh.bbox_min + mesh.bbox_max) * .5f);
                }
            }
            const auto replacement = models[p.model].linked_lod;
            if (replacement >= 0 && std::size_t(replacement) < models.size() && std::size_t(replacement) != p.model) {
                b.damaged_model = std::size_t(replacement);
            }
            // Estate B's computer swaps to hash 0x020001d9 (Destroy_Smash).
            // Its wreck is stored as a disabled map placement with no LOD link.
            if (level_id_ == 0x07000002 && std::uint32_t(models[p.model].hash) == 0x020001d8) {
                const auto& placements = level_.placements();
                const auto wreck = std::find_if(placements.begin(), placements.end(), [&](const Placement& candidate) {
                    return candidate.chunk == p.chunk && (map->statics[candidate.instance].flags & 0x2000) != 0 &&
                           std::uint32_t(models[candidate.model].hash) == 0x020001d9;
                });
                if (wreck != placements.end()) {
                    b.damaged_model = wreck->model;
                    b.damaged_placement = std::size_t(wreck - placements.begin());
                }
            }
            breakables_.push_back(b);
            break;
        }
        case 40: {  // Sensor_Create: alarm = param 3, gate = param 4
            Sensor se;
            se.placement = i;
            se.alarm_channel = uparam16(s, 3);
            se.gate_channel = uparam16(s, 4);
            se.group = uparam16(s, 6);
            se.eye = placement_pos(i);
            // The lens looks along the object's +Z. With the Euler-built matrix that points down into the
            // room for every camera on the disc.
            se.forward = normalised(Vec3{p.transform[8], p.transform[9], p.transform[10]});
            if (level_id_ == 0x07000014) se.eye += se.forward * .25f;
            se.range = float(std::max<std::int32_t>(1, std::int32_t(uparam(s, 2))));
            se.half_sin = std::sin(float(uparam(s, 1)) * 0.0087266f);
            sensors_.push_back(se);
            break;
        }
        case 222: {  // Searchlight_Create: head (1), impact pool (2), and beam (3).
            if (uparam(s, 0) != 1) break;
            Searchlight light;
            light.head = i;
            light.on = uparam16(s, 1);
            light.off = uparam16(s, 2);
            light.alarm = uparam16(s, 3);
            const float lo = float(std::min(uparam(s, 4), uparam(s, 5))) * 0.017453294f;
            const float hi = float(std::max(uparam(s, 4), uparam(s, 5))) * 0.017453294f;
            light.base_yaw = std::atan2(p.transform[8], p.transform[10]);
            light.base_pitch = -(lo + hi) * 0.5f;
            light.amp = (hi - lo) * 0.5f;
            light.yaw = light.base_yaw;
            light.pitch = light.base_pitch;
            light.phase = float(game_rng().rand_int(480));
            searchlights_.push_back(light);
            break;
        }
        case 52: {  // GunImp_Create: the ST-3 laser installation
            add_mounted_gun(i, uparam16(s, 1));
            break;
        }
        case 224: {  // Creature: scripted shooter
            Turret t;
            t.placement = i;
            t.kind = cls;
            t.range = cls == 210 ? 40.0f : 30.0f;
            t.damage = cls == 47 ? 15.0f : 10.0f;
            t.period = 60.0f;
            t.timer = t.period;
            turrets_.push_back(t);
            break;
        }
        case 228: {  // Hurt_Create: p0 type, p1 damage, p2 enable channel.
            Volume v;
            v.placement = i;
            v.kind = cls;
            // Hurt_Create (0x17e870) reads the same layout on every level; Hurt_Update only enables the
            // volume while the p2 channel is on. The volume is the placed mesh.
            v.uses_trigger_mesh = true;
            v.gate_channel = uparam16(s, 2);
            v.damage = float(std::int32_t(uparam(s, 1)));
            if (!(v.damage > 0)) v.damage = 6.0f;
            v.radius = 2.0f;
            volumes_.push_back(v);
            break;
        }
        case 254: {  // Mine_Create: damage = float(p0), blast radius = float(p1); p5 is the
            // explosion script (0x06000052 on the disc: the grenade blast NIS, whose
            // visual/sound the shared explosion event covers like every weapon blast)
            Volume v;
            v.placement = i;
            v.kind = cls;
            v.damage = mine_param_float(std::int32_t(uparam(s, 0)));
            v.radius = mine_param_float(std::int32_t(uparam(s, 1)));
            v.script = uparam(s, 5);
            v.uses_trigger_mesh = level_id_ == kDeltaSector;
            if (v.uses_trigger_mesh) {
                // The map model has a material-6 mine casing and a separate,
                // much larger trip volume. Only the casing stops bullets.
                if (!mine_targets_) mine_targets_.emplace();
                mine_targets_->add_model(level_, i, p.chunk, p.model, p.transform, 6);
            }
            volumes_.push_back(v);
            break;
        }
        case 53: {  // PCQWorm_Create: p1 is the output and p3 enables gadget hits.
            const auto channel = uparam16(s, 1);
            if (channel != 0 && channel < 256 && uparam(s, 3) != 0)
                q_worm_computers_.push_back({i, channel});
            const auto code = uparam16(s, 0);
            if (code > 0 && code < keypad_codes_.size() && uparam(s, 3) == 0)
                code_readers_.push_back({i, code, channel});
            break;
        }
        case 46:  // Lock_Create: p0 = lock type, p1 = key, p5 = unlocked channel
            // A keypad is any type-0 lock with an unlock channel; no level list.
            if (uparam(s, 0) == 0 && uparam16(s, 5) != 0 &&
                uparam16(s, 1) < keypad_codes_.size()) {
                const Mat4 pose = instance_transform(s);
                const Vec3 face = transform_point(pose, {0, 0, .04f});
                keypads_.push_back({i, uparam16(s, 5), uparam16(s, 1), pose, face});
                // Lock_Create (0x1ae1f8): p6 marks the locks that start open on the easiest difficulty.
                if (difficulty_ == 1 && uparam(s, 6) != 0) channels_.set(uparam16(s, 5), true);
                break;
            }
            if (uparam(s, 0) == 1) {
                DoorObject bolt;
                bolt.placement = i;
                bolt.signal_driven = true;
                bolt.laser_lock = true;
                bolt.cut_signal = uparam16(s, 5);
                bolt.spline = true;
                doors_.push_back(bolt);
                break;
            }
            [[fallthrough]];
        case 48: {
            if (cls == 48) {  // Monitor_Create: p0 = the camera group it shows
                monitors_.push_back({i, uparam16(s, 0)});
                break;
            }
            Switch sw;
            sw.placement = i;
            sw.gate = uparam16(s, 0);
            sw.out = uparam16(s, 1);
            switches_.push_back(sw);
            break;
        }
        case 49: {
            // FuseBox_Create (0x1b0448): script p0 supplies two groups of wires. Cutting every wire of
            // group 0 sets p1 and p3, group 1 sets p2 and p4. Only the 0x06000a1b cabinet has its wire
            // positions modelled; on the others the laser on the box itself counts as group 0.
            fuse_boxes_.push_back({i, uparam16(s, 1), uparam16(s, 2), uparam16(s, 3), uparam16(s, 4),
                                   uparam(s, 0) == 0x06000a1b});
            break;
        }
        case 65: {  // InverterTrigger_Update (0x1b30a8) clears p1 while p0 is held.
            const auto gate = uparam16(s, 0), out = uparam16(s, 1);
            if (gate > 0 && gate < 256 && out > 0 && out < 256) {
                channel_clears_.emplace_back(gate, out);
                transient_channels_[out] = true;
            }
            break;
        }
        case 51: {  // Hint_Create: label = p0, sfx = p1, difficulty = p2, channels = p3/p4
            const auto restriction = uparam(s, 2);
            if ((restriction >= 5 && restriction <= 7 && int(restriction) - 4 != difficulty_) ||
                (restriction != 0 && restriction < 5 && int(restriction) < difficulty_)) break;
            Switch sw;
            sw.placement = i;
            sw.label = uparam(s, 0);
            sw.sound = uparam16(s, 1);
            sw.gate = uparam16(s, 3);
            sw.disable = uparam16(s, 4);
            switches_.push_back(sw);
            break;
        }
        case 249: {  // SoundTrigger_Create: chA = p0, chB = p4, sfx = p2 (one-shot)
            Switch sw;
            sw.placement = i;
            sw.channel = uparam16(s, 0);
            sw.gate = uparam16(s, 4);
            sw.sound = uparam16(s, 2);
            switches_.push_back(sw);
            break;
        }
        case 251: {  // MusicTrigger_Create: start, stop, event, one-shot
            const auto channel = uparam16(s, 0);
            const auto event = uparam(s, 2);
            if (channel != 0 && event != 0xff)
                music_triggers_.push_back({channel, uparam16(s, 1), event, (uparam(s, 3) & 0xff) != 0});
            break;
        }
        case 231: {  // ThirdCam_Create: camera anchor, id = p0
            thirdcams_.push_back({i, uparam(s, 0)});
            break;
        }
        case 253: {  // CamSubject_Create: photograph writes p0.
            thirdcams_.push_back({i, 0xFFFFFFFF});
            const auto channel = uparam16(s, 0);
            if (channel > 0 && channel < 256) photo_subjects_.push_back({i, channel});
            break;
        }
        case 217: {  // SP_CreateScriptPlayer: hash = p0, mode = p2, trigger = p6
            // The missile controller owns the coupling's three staged hit reactions.
            // (Old path only. On the generic path a coupling is an ordinary player: enabled by its
            // bay's exposure channel, three holds each released by 20 points of damage.)
            if (level_id_ == 0x0700001b && !sp_generic_script_players(level_id_) && uparam(s, 7) == 20 &&
                uparam(s, 9) >= 31 && uparam(s, 9) <= 38) break;
            ScriptPlayerAnchor sp;
            sp.placement = i;
            sp.hash = uparam(s, 0);
            const auto mode = uparam(s, 2);
            sp.garage_lift = level_id_ == 0x07000009 && (sp.hash == 0x0600007d || sp.hash == 0x0600007e);
            sp.preload = mode == 0x40;
            sp.trigger_channel = uparam16(s, 6);
            sp.flags = uparam16(s, 5);
            // SP_LoadScript immediately starts an autonomous mode-8 anchor with the loop bit.
            sp.repeat = mode == 8 && sp.flags == 0 && sp.trigger_channel == 0;
            sp.auto_play = mode == 1 || sp.repeat;
            if (level_id_ == 0x0700001b) {
                if (sp.hash == 0x06000645 && uparam(s, 1) == 0x060008ce)
                    sp.hash = uparam(s, 1);  // reflector breaks apart when the overload fires
                if (sp.hash == 0x06000928) sp.auto_play = false;  // bay four's deployment track
                if (sp.hash == 0x06000a31) {
                    sp.auto_play = false;
                    sp.trigger_channel = uparam16(s, 9);  // the next attack waits for the first wave
                }
            }
            if (level_id_ == kOmegaSector) {
                // These tracks are posed at load, then wait for the launch or lift cue.
                if (sp.hash == 0x0600090a || sp.hash == 0x060009e9) {
                    sp.auto_play = false;
                    sp.preload = true;
                }
                // Mode 8 picks the alternate exhaust track for the actual launch burn.
                if (sp.hash == 0x0600090c && uparam(s, 1) == 0x060008bc)
                    sp.hash = uparam(s, 1);
            }
            const auto scale = uparam(s, 10);
            if (sp.repeat && scale != 0) sp.translation_scale = float(scale) * 0.01f;
            // SP_Update state 1 writes the switch on Action. Param 4 controls
            // what happens after playback, including whether the script can run again.
            sp.latch_on_action = sp.preload && sp.trigger_channel != 0 && (sp.flags & 5) == 4;
            if (sp_generic_script_players(level_id_)) {
                // SP_CreateScriptPlayer (0x1db9a8) field for field; none of the per-level edits above apply.
                sp.generic = true;
                sp.hashes = {uparam(s, 0), uparam(s, 1)};
                sp.hash = sp.hashes[0];
                sp.modes = {uparam16(s, 2), uparam16(s, 3)};
                sp.remove_after = (uparam(s, 4) & 0xff) != 0;
                sp.trigger_channel = uparam16(s, 6);
                sp.damage_threshold = float(uparam(s, 7));
                sp.hit_filter = std::uint16_t(uparam(s, 8) & 0xff);
                sp.enable_channel = uparam16(s, 9);
                sp.translation_scale = scale != 0 ? float(scale) * 0.01f : 1.0f;
                // garage_lift stays set: it only tells the Action picker to measure to the lift's buttons.
                sp.auto_play = sp.preload = sp.repeat = sp.latch_on_action = false;
                sp.state = sp.modes[0] == 1 ? 7 : sp.flags == 0 ? 6 : 0;
                // Any other non-zero mode loads at creation; update_script_player does that from state 8.
                if (sp.modes[0] != 1 && sp.modes[0] != 0) sp.state = 8;
            }
            script_players_.push_back(sp);
            break;
        }
        case 113: {  // rotor_init: spinning rotor
            rotors_.push_back({i, 0});
            break;
        }
        case 218: {  // Car_Create: parked car, solid with zero displacement
            DoorObject d;
            d.placement = i;
            d.rate = 0;  // never moves (scripted cars are a Driving-slice concern)
            d.swing = true;
            doors_.push_back(d);
            break;
        }
        case 240: {  // Pickup_Create: kind = p0, id = p1, amount = p2, channel = p3, sound = p4
            PickupObj pk;
            pk.placement = i;
            pk.kind = uparam16(s, 0);
            pk.arg0 = uparam(s, 1);
            pk.arg1 = uparam(s, 2);
            pk.channel = uparam16(s, 3);
            pk.sound = uparam(s, 4);
            if (pk.sound == 0xFFFF) pk.sound = 245;
            if (pk.kind != 6) pk.respawn_units = uparam16(s, 5);
            pickups_.push_back(pk);
            break;
        }
        default:
            statics_.push_back({i, cls});
            break;
        }
    }
    // Countdown's cabinet covers share the automatic-door class, but are
    // opened with Action in the retail game.
    if (!fuse_boxes_.empty()) {
        for (auto& door : doors_) {
            const Vec3 center = placement_pos(door.placement);
            if (std::any_of(fuse_boxes_.begin(), fuse_boxes_.end(), [&](const FuseBox& fuse) {
                    if (!fuse.wired) return false;
                    const auto& pose = level_.placements()[fuse.placement].transform;
                    return dist2(center, transform_point(pose, {0, 1.54f, .19f})) < .45f * .45f;
                })) door.auto_door = false;
        }
    }
    for (auto& anchor : script_players_) {
        if (anchor.generic) continue;
        // SP_CreateScriptPlayer mode 1 still waits for its switch when attached to a Q-Worm PC.
        if (std::any_of(q_worm_computers_.begin(), q_worm_computers_.end(), [&](const QWormComputer& pc) {
                return anchor.trigger_channel == pc.install_channel;
            }))
            anchor.auto_play = false;
    }
    // Breakable bounds for the damage tests.
    // Door spline tracks (`static_path_refs` by static index; swing otherwise).
    const std::vector<PathTrack> tracks = parse_path_data(*map);
    for (const StaticPathRef& ref : static_path_refs(*map)) {
        if (ref.count == 0 || ref.path_index >= tracks.size()) continue;
        for (LaserTrip& beam : laser_trips_) {
            if (level_.placements()[beam.placement].instance != ref.static_index ||
                tracks[ref.path_index].keys.size() < 2) continue;
            beam.path = tracks[ref.path_index].keys;
            beam.duration = float(ref.aux == 0 ? 240 : ref.aux);
        }
        for (DoorObject& d : doors_) {
            const Placement& dp = level_.placements()[d.placement];
            if (dp.instance == ref.static_index && tracks[ref.path_index].keys.size() >= 2) {
                d.path = tracks[ref.path_index].keys;
                d.has_path = true;
                d.swing = false;
                // Door_SetupSwing starts manual hinges at the midpoint. The tower's
                // three keys describe two open sides with the closed pose between them.
                d.swings_both_ways = ((level_id_ >= 0x07000009 && level_id_ <= 0x0700000b) || phoenix_upper) &&
                    !d.signal_driven && d.flags == 0 && d.path.size() == 3;
                if (d.signal_driven) d.rate = 1.0f / (ref.aux == 0 ? 75.0f : float(ref.aux));
            }
        }
    }
    // These outputs are driven by the object circuit. The drone-side channel
    // mirror must not latch a previous frame's trip or camera signal back on.
    if (!laser_trips_.empty() || level_id_ == 0x07000014 || touch_triggers_momentary(level_id_)) {
        for (const Sensor& sensor : sensors_)
            if (sensor.alarm_channel < 256) transient_channels_[sensor.alarm_channel] = true;
        for (const TriggerObject& mux : multiplex_) {
            if ((mux.type == 3 || mux.type == 12) && mux.out_channel < 256 &&
                std::any_of(std::begin(mux.inputs), std::end(mux.inputs), [&](int input) {
                    return input != 0 && input < 256 && transient_channels_[std::size_t(input)];
                })) transient_channels_[mux.out_channel] = true;
        }
        transient_channels_[0] = false;
    }
    for (Searchlight& light : searchlights_) {
        float beam_distance = 9.0f, pool_distance = 9.0f;
        for (std::size_t i = 0; i < level_.placements().size(); ++i) {
            const StaticInstance* part = statics(i);
            if (!part || part->object_class() != 222) continue;
            const Vec3 delta = placement_pos(i) - placement_pos(light.head);
            const float distance = dot(delta, delta);
            if (uparam(*part, 0) == 3 && distance < beam_distance) {
                light.beam = i;
                beam_distance = distance;
            } else if (uparam(*part, 0) == 2 && distance < pool_distance) {
                light.pool = i;
                pool_distance = distance;
            }
        }
    }
    trigger_meshes_.resize(level_.placements().size());
    // Cache world-space bounds per placement with collision (touch tests + movers run per tick).
    for (std::size_t i = 0; i < trigger_volumes_.solid_count(); ++i) {
        const auto solid = trigger_volumes_.solid(i);
        if (solid.collision.tris.empty()) continue;
        trigger_meshes_[solid.placement] = true;
        const bool fresh = bounds_.count(solid.placement) == 0;
        auto& slot = bounds_[solid.placement];
        bool init = fresh;
        for (const CollisionTri& tri : solid.collision.tris) {
            for (const Vec3& v : tri.v) {
                const Vec3 w = transform_point(solid.transform, v);
                if (init) {
                    slot.first = w;
                    slot.second = w;
                    init = false;
                } else {
                    for (int k = 0; k < 3; ++k) {
                        slot.first[std::size_t(k)] = std::min(slot.first[std::size_t(k)], w[std::size_t(k)]);
                        slot.second[std::size_t(k)] = std::max(slot.second[std::size_t(k)], w[std::size_t(k)]);
                    }
                }
            }
        }
    }
    // Fallback for volume classes whose model carries no collision (`Control_BuildWorldSph`
    // builds the original's volume from the render bounds): mesh bbox to world. Only when the
    // mesh itself is missing does the touch test fall back to its 2 m box (`object_bounds`).
    for (std::size_t i = 0; i < level_.placements().size(); ++i) {
        if (bounds_.count(i) != 0) continue;
        const Placement& pl = level_.placements()[i];
        const StaticInstance* st = statics(i);
        if (!st || !is_volume_class(st->object_class())) continue;
        try {
            const GfxMesh& mesh = level_.mesh(pl.chunk, pl.model);
            const Placement& plc = level_.placements()[i];
            auto& slot = bounds_[i];
            bool init = true;
            for (int corner = 0; corner < 8; ++corner) {
                const Vec3 q = {corner & 1 ? mesh.bbox_max[0] : mesh.bbox_min[0],
                                corner & 2 ? mesh.bbox_max[1] : mesh.bbox_min[1],
                                corner & 4 ? mesh.bbox_max[2] : mesh.bbox_min[2]};
                // Placement transform is column-major model -> world (`instance_transform`).
                const std::array<float, 16>& m = plc.transform;
                const Vec3 w = {m[0] * q[0] + m[4] * q[1] + m[8] * q[2] + m[12],
                                m[1] * q[0] + m[5] * q[1] + m[9] * q[2] + m[13],
                                m[2] * q[0] + m[6] * q[1] + m[10] * q[2] + m[14]};
                if (init) {
                    slot.first = w;
                    slot.second = w;
                    init = false;
                } else {
                    for (int k = 0; k < 3; ++k) {
                        slot.first[std::size_t(k)] = std::min(slot.first[std::size_t(k)], w[std::size_t(k)]);
                        slot.second[std::size_t(k)] = std::max(slot.second[std::size_t(k)], w[std::size_t(k)]);
                    }
                }
            }
        } catch (const std::exception&) {
        }
    }
    for (Breakable& b : breakables_) {
        std::array<float, 3> mn{}, mx{};
        object_bounds(b.placement, mn, mx);
        b.center = {(mn[0] + mx[0]) * 0.5f, (mn[1] + mx[1]) * 0.5f, (mn[2] + mx[2]) * 0.5f};
        const float dx = mx[0] - mn[0], dy = mx[1] - mn[1], dz = mx[2] - mn[2];
        b.radius = 0.5f * std::sqrt(dx * dx + dy * dy + dz * dz);
    }
    // Model-space door bounds (rotated by the live pose each tick for correct swing AABBs).
    for (std::size_t i = 0; i < trigger_volumes_.solid_count(); ++i) {
        const auto solid = trigger_volumes_.solid(i);
        if (solid.collision.tris.empty()) continue;
        for (DoorObject& d : doors_) {
            if (d.placement != solid.placement) continue;
            for (const CollisionTri& tri : solid.collision.tris) {
                for (const Vec3& v : tri.v) {
                    if (!d.has_local) {
                        d.local_mn = v;
                        d.local_mx = v;
                        d.has_local = true;
                    } else {
                        for (int k = 0; k < 3; ++k) {
                            d.local_mn[std::size_t(k)] = std::min(d.local_mn[std::size_t(k)], v[std::size_t(k)]);
                            d.local_mx[std::size_t(k)] = std::max(d.local_mx[std::size_t(k)], v[std::size_t(k)]);
                        }
                    }
                }
            }
        }
    }
}
void SpObjects::object_bounds(std::size_t placement, std::array<float, 3>& mn,
                              std::array<float, 3>& mx) const {
    const auto it = bounds_.find(placement);
    if (it != bounds_.end()) {
        mn = it->second.first;
        mx = it->second.second;
        return;
    }
    mn = placement_pos(placement);  // no model at all: a 2 m box at the marker
    mx = mn;
    for (int k = 0; k < 3; ++k) {
        mn[std::size_t(k)] -= 1.0f;
        mx[std::size_t(k)] += 1.0f;
    }
}

bool SpObjects::touch_test(std::size_t placement, const Toucher& t) const {
    std::array<float, 3> mn{}, mx{};
    object_bounds(placement, mn, mx);
    // Horizontal closeness + vertical overlap (the capsule vs the volume's world AABB).
    const float cx = std::clamp(t.pos[0], mn[0], mx[0]);
    const float cz = std::clamp(t.pos[2], mn[2], mx[2]);
    const float dx = t.pos[0] - cx, dz = t.pos[2] - cz;
    if (dx * dx + dz * dz > (t.radius + 0.3f) * (t.radius + 0.3f)) return false;
    const float top = t.pos[1] + t.height, bottom = t.pos[1] - 0.5f;
    // Volumes are often flat floor plates: step tolerance in Y.
    return top + 0.3f >= mn[1] && bottom - 0.6f <= mx[1];
}

void SpObjects::door_pose(DoorObject& d, std::array<float, 16>& out) const {
    const StaticInstance* s = statics(d.placement);
    const Placement& p = level_.placements()[d.placement];
    if (!d.has_path || d.path.size() < 2) {
        // No framelist: procedural yaw about the model's hinge edge (`Door_SetupSwing`
        // doors). The slab spans x wider than z, so the hinge is a vertical (y) edge and
        // the opening side picks it; the swing angle scale is authored per door.
        const float ang = d.progress * 1.75f * d.direction;
        const float c = std::cos(ang), sn = std::sin(ang);
        float px = 0;
        if (d.has_local) px = d.direction > 0 ? d.local_mn[0] : d.local_mx[0];
        Mat4 rot = identity();
        rot[0] = c;
        rot[2] = -sn;
        rot[8] = sn;
        rot[10] = c;
        rot[12] = px - c * px;
        rot[14] = sn * px;
        std::array<float, 16> base{};
        if (s) base = instance_transform(*s);
        else base = p.transform;
        out = mul(base, rot);
        return;
    }
    // Framelist doors (`Door_Interp`): linear (`KeyFrame_Interp`) or spline (`Spline_Interp`)
    // over the path keys by open progress; rotation slerps (`Quat_Slerp_Acc`).
    const std::size_t n = d.path.size();
    const float opening = d.swings_both_ways ? .5f + d.progress * d.direction * .5f : d.progress;
    const float fi = std::clamp(opening, 0.0f, 1.0f) * float(n - 1);
    const std::size_t i = std::min(n - 2, std::size_t(fi));
    const float f = fi - float(i);
    const PathKey& a = d.path[i];
    const PathKey& b = d.path[i + 1];
    std::array<float, 3> pos;
    std::array<float, 4> q;
    if (d.spline && i > 0 && i + 2 < n) {
        const PathKey& p0 = d.path[i - 1];
        const PathKey& p3 = d.path[i + 2];
        pos = spline_eval3d(p0.pos, a.pos, b.pos, p3.pos, f);
        q = slerp_acc(a.quat, b.quat, f);
    } else {
        const float w0 = 1.0f - f;
        for (int k = 0; k < 3; ++k) pos[std::size_t(k)] = a.pos[std::size_t(k)] * w0 + b.pos[std::size_t(k)] * f;
        q = slerp_acc(a.quat, b.quat, f);
    }
    const float x = q[0], y = q[1], z = q[2], w = q[3];
    Mat4 m = identity();
    m[0] = 1 - 2 * (y * y + z * z);
    m[1] = 2 * (x * y + z * w);
    m[2] = 2 * (x * z - y * w);
    m[4] = 2 * (x * y - z * w);
    m[5] = 1 - 2 * (x * x + z * z);
    m[6] = 2 * (y * z + x * w);
    m[8] = 2 * (x * z + y * w);
    m[9] = 2 * (y * z - x * w);
    m[10] = 1 - 2 * (x * x + y * y);
    // The left skybridge shutters slide with the orientation of their placements.
    // The translation tracks' quaternions turn these meshes 90 degrees out of their frame.
    if (level_id_ == 0x07000012 && d.open_signal == 88 && (p.instance == 657 || p.instance == 676))
        m = p.transform;
    m[12] = pos[0];
    m[13] = pos[1];
    m[14] = pos[2];
    out = m;
}

void SpObjects::update_script_entities(const std::vector<ScriptEntity>& ents, bool hide_templates) {
    // Script-driven solids (`SP_SetPosRot`): an entity pose whose model hash matches a
    // placement drives that placement's collision like a mover (`Door_Interp` poses do for
    // doors). Key poses are offsets composed with the placement transform.
    if (ents.empty()) return;
    const MapChunk* map = level_.map() ? &level_.map()->chunk : nullptr;
    if (!map) return;
    std::vector<std::size_t> published;  // one draw override per placement (streams may share a hash);
    // movers are per solid leaf so stacked shaft segments ride/displace independently
    for (const ScriptEntity& e : ents) {
        for (std::size_t i = 0; i < level_.placements().size(); ++i) {
            const Placement& p = level_.placements()[i];
            if (p.instance >= map->statics.size() || p.chunk >= level_.chunks().size()) continue;
            const auto& models = level_.chunks()[p.chunk].chunk.models;
            if (p.model >= models.size()) continue;
            const Model& md = models[p.model];
            if (md.hash < 0 || std::uint32_t(md.hash) != e.hash || md.collision.empty()) continue;
            bool seen = false;
            for (std::size_t q : published)
                if (q == i) {
                    seen = true;
                    break;
                }
            if (seen) continue;
            published.push_back(i);
            // A placement flagged as a script template (0x2000 without 0x8000) is only the source of
            // the model: Script_CreateEntity (0x1d8968) makes a new object, gives it the model by
            // hash (Control_SetGList) and poses it from the script alone, never from the template's
            // own position. The script draws and collides that copy where it plays
            // (MissionSystem::update_script_models), so nothing is posed here.
            if (hide_templates && (map->statics[p.instance].flags & 0xa000) == 0x2000) {
                hides_.push_back(i);
                continue;
            }
            // Model-space solid leaves, parsed once (BVH leaves with non-pass-through
            // tris; `Collide_Filter` skips 0xC0 material the same way).
            auto sit = script_solids_.find(i);
            if (sit == script_solids_.end()) {
                Collision coll;
                try {
                    coll = parse_collision(md.collision);
                } catch (...) {
                    continue;
                }
                ScriptSolid solid;
                for (const CollisionBox& box : coll.boxes) {
                    if (!box.leaf) continue;
                    bool init = true;
                    std::array<float, 3> mn{}, mx{};
                    for (std::uint32_t ti = box.first_tri; ti < box.end_tri && ti < coll.tris.size(); ++ti) {
                        const CollisionTri& tri = coll.tris[ti];
                        if (tri.material & 0xC0) continue;
                        for (const Vec3& v : tri.v) {
                            if (init) {
                                mn = v;
                                mx = v;
                                init = false;
                            } else {
                                for (int k = 0; k < 3; ++k) {
                                    mn[std::size_t(k)] = std::min(mn[std::size_t(k)], v[std::size_t(k)]);
                                    mx[std::size_t(k)] = std::max(mx[std::size_t(k)], v[std::size_t(k)]);
                                }
                            }
                        }
                    }
                    if (init) continue;
                    solid.leaves.emplace_back(mn, mx);
                }
                if (solid.leaves.empty()) continue;
                script_solids_[i] = std::move(solid);
                sit = script_solids_.find(i);
            }
            // World matrix = placement transform composed with the key pose (same quat
            // convention as the door poses).
            const float x = e.quat[0], y = e.quat[1], z = e.quat[2], w = e.quat[3];
            Mat4 local = identity();
            local[0] = 1 - 2 * (y * y + z * z);
            local[1] = 2 * (x * y + z * w);
            local[2] = 2 * (x * z - y * w);
            local[4] = 2 * (x * y - z * w);
            local[5] = 1 - 2 * (x * x + z * z);
            local[6] = 2 * (y * z + x * w);
            local[8] = 2 * (x * z + y * w);
            local[9] = 2 * (y * z - x * w);
            local[10] = 1 - 2 * (x * x + y * y);
            local[12] = e.pos[0];
            local[13] = e.pos[1];
            local[14] = e.pos[2];
            const StaticInstance* st = statics(i);
            std::array<float, 16> base = st ? instance_transform(*st) : p.transform;
            const Mat4 world = mul(base, local);
            ScriptSolid& solid = sit->second;
            // World-space box per leaf, then back together: adjacent leaves of one deck
            // (tops within 0.25, XZ touching) merge into their union. The BVH split leaves
            // phantom internal edges that shove the capsule sideways (seen: the 0700004a
            // car deck grazed Bond off at its z = -4.69 leaf seam); the original tests
            // triangles, where coplanar neighbours form one continuous floor. Union is a
            // superset of the solids, so this only removes false edges; the top rounds up
            // by at most the bucket epsilon (inside the ride window).
            std::vector<std::pair<Vec3, Vec3>> boxes;
            boxes.reserve(solid.leaves.size());
            for (const auto& leaf : solid.leaves) {
                Vec3 mn{}, mx{};
                bool init = true;
                for (int cx = 0; cx < 8; ++cx) {
                    const Vec3 corner{cx & 1 ? leaf.second[0] : leaf.first[0],
                                      cx & 2 ? leaf.second[1] : leaf.first[1],
                                      cx & 4 ? leaf.second[2] : leaf.first[2]};
                    const Vec3 v = transform_point(world, corner);
                    if (init) {
                        mn = v;
                        mx = v;
                        init = false;
                    } else {
                        for (int k = 0; k < 3; ++k) {
                            mn[std::size_t(k)] = std::min(mn[std::size_t(k)], v[std::size_t(k)]);
                            mx[std::size_t(k)] = std::max(mx[std::size_t(k)], v[std::size_t(k)]);
                        }
                    }
                }
                // Greedy first-fit over leaf order (deterministic, rigid-invariant grouping).
                bool placed = false;
                for (auto& g : boxes) {
                    if (std::abs(g.second[1] - mx[1]) > 0.25f) continue;
                    const float xgap = std::max(g.first[0] - mx[0], mn[0] - g.second[0]);
                    const float zgap = std::max(g.first[2] - mx[2], mn[2] - g.second[2]);
                    if (xgap > 0.6f || zgap > 0.6f) continue;
                    for (int k = 0; k < 3; ++k) {
                        g.first[std::size_t(k)] = std::min(g.first[std::size_t(k)], mn[std::size_t(k)]);
                        g.second[std::size_t(k)] = std::max(g.second[std::size_t(k)], mx[std::size_t(k)]);
                    }
                    placed = true;
                    break;
                }
                if (!placed) boxes.emplace_back(mn, mx);
            }
            const bool first = solid.last_max.size() != boxes.size();
            if (first) solid.last_max.assign(boxes.size(), Vec3{});
            for (std::size_t bi = 0; bi < boxes.size(); ++bi) {
                Mover m;
                m.min = boxes[bi].first;
                m.max = boxes[bi].second;
                m.id = std::uint32_t(i);
                if (first) {
                    solid.last_max[bi] = m.max;
                } else {
                    m.displacement = {m.max[0] - solid.last_max[bi][0], m.max[1] - solid.last_max[bi][1],
                                      m.max[2] - solid.last_max[bi][2]};
                    solid.last_max[bi] = m.max;
                }
                movers_.push_back(m);
            }
            DrawOverride dr;
            dr.placement = i;
            dr.transform = world;
            draws_.push_back(dr);
            hides_.push_back(i);
        }
    }
}

bool SpObjects::door_locked(const DoorObject& d) const {
    if (level_id_ == kCountdownBase && d.lock_channel == kControlCenterReleased)
        return (channels_.on(kControlCenterEntered) || channels_.on(kControlCenterSealed)) &&
            !channels_.on(kControlCenterReleased);
    return d.lock_channel != 0 && !channels_.on(d.lock_channel);
}

void SpObjects::set_door_target(DoorObject& door, bool open, const Vec3& from) {
    if (open && door.swings_both_ways && door.progress == 0) {
        const Vec3 local_center = (door.local_mn + door.local_mx) * .5f;
        const auto center_at = [&](const PathKey& key) {
            const auto& q = key.quat;
            return transform_point(quat_trans_to_mat({q[0], q[1], q[2], q[3]}, key.pos), local_center);
        };
        const Vec3 closed = center_at(door.path[1]);
        const Vec3 sweep = center_at(door.path.back()) - center_at(door.path.front());
        door.direction = dot(sweep, from - closed) > 0 ? -1.0f : 1.0f;
    }
    door.opening = open;
}

bool SpObjects::use_door(DoorObject& d, const Vec3& from) {
    if (d.drone_only) return false;
    if (d.signal_driven) {
        if (!d.action_opens || d.opening) return false;
        if (d.open_signal != 0) {
            channels_.set(d.open_signal, true);
        } else {
            // SS_Activate with no value channel: the mode goes to 1 and nothing else is told.
            d.opening = true;
            if (d.open_sound != 0 && d.open_sound != 0xffff)
                sounds_.push_back({d.open_sound, placement_pos(d.placement), true});
        }
        return true;
    }
    if (d.player_blocked) return false;
    const auto center = placement_pos(d.placement);
    // Door_Activate (0x135be0): a locked door that is shut only plays its p7 sound (the handle rattle on
    // the hinged doors, a denied beep on the sliding ones). An open one can still be closed.
    if (door_locked(d) && !d.opening && d.progress <= 0.0f) {
        if (d.locked_sound != 0 && d.rattle_cooldown <= 0.0f) {
            sounds_.push_back({d.locked_sound, center, true});
            d.rattle_cooldown = 20.0f;
        }
        return true;
    }
    d.locked_shown = false;
    set_door_target(d, !d.opening, from);
    return true;
}

bool SpObjects::sensor_enabled(const Sensor& sensor) const {
    return sensor.gate_channel == 0 ||
        (channels_.on(sensor.gate_channel) != (level_id_ == 0x07000014));
}

std::optional<SpObjects::SecurityFeed> SpObjects::security_feed() const {
    if (!viewed_sensor_) return std::nullopt;
    const Sensor& active = sensors_[*viewed_sensor_];
    unsigned number = 0, count = 0;
    for (const Sensor& sensor : sensors_) {
        if (sensor.group != active.group || !sensor_enabled(sensor)) continue;
        ++count;
        if (&sensor == &active) number = count;
    }
    if (number == 0) return std::nullopt;
    return SecurityFeed{active.eye, active.forward, number, count};
}

std::optional<std::size_t> SpObjects::security_monitor_at(const Vec3& center, float radius, const Vec3&) const {
    std::optional<std::size_t> match;
    float nearest = radius * radius;
    for (const auto& monitor : monitors_) {
        // Monitor_Activate (0x1b0058) has no facing test.
        const Vec3 origin = placement_pos(monitor.placement);
        const float distance = dist2(center, origin);
        if (distance >= nearest) continue;
        for (std::size_t i = 0; i < sensors_.size(); ++i) {
            if (sensors_[i].group != monitor.group || !sensor_enabled(sensors_[i])) continue;
            match = i;
            nearest = distance;
            break;
        }
    }
    return match;
}

void SpObjects::advance_security_feed() {
    if (!viewed_sensor_) return;
    const auto group = sensors_[*viewed_sensor_].group;
    for (std::size_t i = *viewed_sensor_ + 1; i < sensors_.size(); ++i) {
        if (sensors_[i].group != group || !sensor_enabled(sensors_[i])) continue;
        viewed_sensor_ = i;
        return;
    }
    close_security_feed();
}

void SpObjects::add_fuse_colliders(CollisionWorld& collision) const {
    for (const FuseBox& fuse : fuse_boxes_) {
        const auto& p = level_.placements()[fuse.placement];
        collision.add_model(level_, fuse.placement, p.chunk, p.model, p.transform);
    }
}

void SpObjects::append_fuse_models(std::vector<Placement>& draws, const CharacterBank& bank) const {
    for (const FuseBox& fuse : fuse_boxes_) {
        if (!fuse.wired) continue;
        const auto& pose = level_.placements()[fuse.placement].transform;
        const auto& chunks = level_.chunks();
        const std::array hashes{
            fuse.green_cut ? 0x02000aa0u : 0x02000aa1u,
            fuse.alarm_cut ? 0x02000aa3u : 0x02000aa4u};
        for (const auto hash : hashes) {
            const auto ref = bank.find_model(hash);
            if (ref && ref->chunk < chunks.size() &&
                chunks[ref->chunk].entry.hash == bank.chunks()[ref->chunk].entry.hash)
                draws.push_back({ref->chunk, ref->model, fuse.placement, pose});
        }
    }
}

std::uint16_t SpObjects::alarm_switch_near(const Vec3& point) const {
    std::uint16_t channel = 0;
    float nearest = 3.0f * 3.0f;
    for (const Switch& sw : switches_) {
        const StaticInstance* s = statics(sw.placement);
        if (!s || s->object_class() != 41 || sw.channel == 0 || uparam(*s, 6) != 0) continue;
        const float d2 = dist2(placement_pos(sw.placement), point);
        if (d2 >= nearest) continue;
        nearest = d2;
        channel = sw.channel;
    }
    return channel;
}

void SpObjects::update_switch(Switch& sw) {
    // Switch_Update (0x1adea8). SP_UnPause lets the switch's looping script run to its next hold.
    if (sw.one_shot && sw.moves != 0) return;
    const auto let_go = [&] {
        ++sw.moves;
        if (sw.anchor < script_players_.size()) script_players_[sw.anchor].action_requested = true;
    };
    if (sw.channel != 0 && channels_.on(int(sw.channel)) != sw.state) {
        sw.state = !sw.state;
        let_go();
    }
    if (sw.delay == 0 || channels_.on(int(sw.channel)) == sw.initial) return;
    if (sw.timer++ <= sw.delay) return;
    let_go();
    if (sw.channel != 0) channels_.set(int(sw.channel), !channels_.on(int(sw.channel)));
    sw.timer = 0;
}

bool SpObjects::use_switch(Switch& sw) {
    const StaticInstance* s = statics(sw.placement);
    const std::uint32_t cls = s ? s->object_class() : 0;
    if (cls == 41) {  // `Switch_Activate`: use toggles the channel (gated)
        if (sw.generic) {
            // Switch_Activate (0x1b02a8): a spent one-shot, the player on channel 97, a switch whose
            // script has not caught up with the channel, and a script still moving all refuse.
            if (sw.one_shot && sw.moves != 0) return false;
            if (sw.channel == 0 || sw.channel == 97 || channels_.on(int(sw.channel)) != sw.state) return false;
            if (sw.anchor < script_players_.size()) {
                const ScriptPlayerAnchor& anchor = script_players_[sw.anchor];
                const CutscenePlayer* info = anchor.info[anchor.index];
                if (info && !info->paused()) return false;  // SP_GetState (0x1dc900) != 0
            }
        }
        if (sw.gate != 0 && channels_.on(int(sw.gate))) return false;
        if (level_id_ == kOmegaSector && sw.channel == kKikoStop) {
            if (!channels_.on(kKikoHandoff)) return false;
            channels_.set(sw.channel, true);
        } else if (level_id_ == 0x0700000b && sw.channel == 9) {
            channels_.set(sw.channel, true);
        } else if (level_id_ == 0x07000009 && sw.channel == kOfficeLaserTest) {
            const bool start = !channels_.on(sw.channel);
            laser_tests_.office_remaining = start ? kLaserTestDuration : 0;
            channels_.set(sw.channel, start);
            sounds_.push_back({start ? 0x2a2u : 0x2a4u, {}, false});
        } else if (level_id_ == 0x0700000a && sw.channel == kExecutiveLaserTest) {
            const bool start = !channels_.on(sw.channel);
            channels_.set(sw.channel, start);
            if (!start) {
                laser_tests_.executive_remaining = laser_tests_.handover_remaining = 0;
                sounds_.push_back({0x431, {}, false});
            } else if (channels_.on(kOfficeLaserTest)) {
                // SSys_Monitor cancels the earlier test before starting the next countdown.
                laser_tests_.office_remaining = 0;
                channels_.set(kOfficeLaserTest, false);
                laser_tests_.handover_remaining = kLaserHandoverDelay;
                sounds_.push_back({0x2a4, {}, false});
            } else {
                laser_tests_.executive_remaining = kLaserTestDuration;
                sounds_.push_back({0x438, {}, false});
            }
        } else {
            channels_.set(int(sw.channel), !channels_.on(int(sw.channel)));
        }
        return true;
    }
    if (cls == 46 || cls == 48 || cls == 49) {  // Lock/Monitor/FuseBox: use sets out
        if (sw.gate != 0 && !channels_.on(int(sw.gate))) return false;
        if (sw.out != 0) channels_.set(int(sw.out), true);
        return true;
    }
    return false;
}

const TriggerObject* SpObjects::load_door_at(const Vec3& center, float radius) const {
    for (const auto& trigger : triggers_) {
        if (trigger.type != 10 || !(trigger.touch_mask & 4)) continue;
        Vec3 lo, hi;
        object_bounds(trigger.placement, lo, hi);
        if (center[0] >= lo[0] - radius && center[0] <= hi[0] + radius &&
            center[1] >= lo[1] - radius && center[1] <= hi[1] + radius &&
            center[2] >= lo[2] - radius && center[2] <= hi[2] + radius)
            return &trigger;
    }
    return nullptr;
}

bool SpObjects::can_open_load_door(const Vec3& center, float radius) const {
    return load_door_at(center, radius) != nullptr;
}

bool SpObjects::activate_at(const Vec3& center, float radius, std::optional<Vec3> actor_pos) {
    if (mounted_gun_ || request_mounted_gun(center, actor_pos.value_or(center), radius)) return true;
    // The probe tests against object volumes (`Collide_SphereIntersect` radius 1.0), not centers.
    const std::array<float, 3> c{center[0], center[1], center[2]};
    auto dist_to = [&](std::size_t placement) {
        std::array<float, 3> mn{}, mx{};
        object_bounds(placement, mn, mx);
        float d2 = 0;
        for (int k = 0; k < 3; ++k) {
            const float v = c[std::size_t(k)];
            const float lo = mn[std::size_t(k)] - radius, hi = mx[std::size_t(k)] + radius;
            if (v < lo) d2 += (lo - v) * (lo - v);
            else if (v > hi) d2 += (v - hi) * (v - hi);
        }
        return d2;
    };
    if (level_id_ == 0x07000014 && actor_pos) {
        for (auto& hatch : script_players_) {
            if (hatch.hash != 0x06000a3b || hatch.started || hatch.action_requested ||
                level_.placements()[hatch.placement].instance != 266) continue;
            const Vec3 offset = *actor_pos - placement_pos(hatch.placement);
            if (std::abs(offset[0]) < .65f && offset[1] > .40f && offset[1] < 1.45f &&
                offset[2] > -.25f && offset[2] < 1.70f) {
                hatch.action_requested = true;
                return true;
            }
        }
    }
    if (viewed_sensor_) return true;
    if (const auto monitor = security_monitor_at(center, radius, actor_pos.value_or(center))) {
        viewed_sensor_ = monitor;
        return true;
    }
    std::optional<std::size_t> closest_keypad;
    float keypad_distance = radius * radius;
    for (std::size_t i = 0; i < keypads_.size(); ++i) {
        const auto& pad = keypads_[i];
        const float dd = dist2(center, pad.face);
        if (channels_.on(pad.unlock_channel) || dd >= keypad_distance) continue;
        if (actor_pos && dot(*actor_pos - pad.face, Vec3{pad.pose[8], pad.pose[9], pad.pose[10]}) < -.05f)
            continue;
        closest_keypad = i;
        keypad_distance = dd;
    }
    if (closest_keypad) {
        active_keypad_ = closest_keypad;
        keypad_actor_ = actor_pos.value_or(center);
        return true;
    }
    for (const auto& reader : code_readers_) {
        if (dist_to(reader.placement) != 0) continue;
        const auto& code = keypad_codes_[reader.code_index];
        keypad_hint_ = std::string(code.data(), code.size());
        if ((level_id_ == 0x07000011 || level_id_ == 0x07000012) && reader.read_channel != 0)
            channels_.set(reader.read_channel, true);
        return true;
    }
    for (const auto& target : script_action_triggers_) {
        const float reach = radius + target.reach;
        if (channels_.on(target.channel) || dist2(center, target.center) > reach * reach) continue;
        channels_.set(target.channel, true);
        return true;
    }
    if (const auto* door = load_door_at(center, radius)) {
        if (door->inputs[0] != 0) channels_.set(door->inputs[0], true);
        else activate_load_level(*door, false);
        return true;
    }
    for (auto& trigger : triggers_) {
        if ((trigger.type != 1 && trigger.type != 2) || !(trigger.touch_mask & 4) ||
            trigger.out_channel == 0 || trigger.once_fired || channels_.on(trigger.disable_channel) ||
            (trigger.gate_channel != 0 && !channels_.on(trigger.gate_channel)) || dist_to(trigger.placement) != 0)
            continue;
        if (trigger.type == 1) trigger.once_fired = true;
        channels_.set(int(trigger.out_channel), true);
        // Trigger_Activate (0x1b2318) writes the channel and Trigger_Calc clears it on its next pass,
        // so everything updated in between sees it once. The port's clear comes first in its update;
        // this carries the press over it.
        trigger.activated = true;
        // The duplicated lift control volumes in the security room share one terminal.
        if (level_id_ == 0x07000012 && (trigger.out_channel == 73 || trigger.out_channel == 89)) {
            channels_.set(73, true);
            channels_.set(89, true);
        }
        return true;
    }
    if (level_id_ == 0x0700000b) {
        for (auto& sw : switches_) {
            if (sw.channel == 9 && dist2(center, placement_pos(sw.placement)) < radius * radius)
                return use_switch(sw);
        }
    }
    if (level_id_ == kOmegaSector && channels_.on(kKikoHandoff)) {
        // The final switch sits alongside a door. A probe aimed at the
        // switch must reach it before the broad door query can take Action.
        for (auto& sw : switches_) {
            if (sw.channel == kKikoStop && dist2(center, placement_pos(sw.placement)) < radius * radius)
                return use_switch(sw);
        }
    }
    DoorObject* best_door = nullptr;
    float best_d = radius * radius;
    for (DoorObject& d : doors_) {
        if (d.drone_only || (d.signal_driven && (!d.action_opens || d.opening))) continue;
        float dd = dist_to(d.placement);
        if (d.swings_both_ways && d.has_local) {
            Mat4 pose;
            door_pose(d, pose);
            const Vec3 delta = center - Vec3{pose[12], pose[13], pose[14]};
            const Vec3 local{dot(delta, Vec3{pose[0], pose[1], pose[2]}),
                             dot(delta, Vec3{pose[4], pose[5], pose[6]}),
                             dot(delta, Vec3{pose[8], pose[9], pose[10]})};
            // Pick the visible door leaf instead of the editor placement AABB.
            Vec3 nearest;
            for (std::size_t k = 0; k < 3; ++k)
                nearest[k] = std::clamp(local[k], d.local_mn[k], d.local_mx[k]);
            dd = dist2(local, nearest);
        }
        if (dd < best_d) {
            best_d = dd;
            best_door = &d;
        }
    }
    ScriptPlayerAnchor* best_script = nullptr;
    for (ScriptPlayerAnchor& script : script_players_) {
        // SP_Activate (0x1dc338) has no state test: a generic player takes Action until it is removed.
        if ((script.generic ? script.state == 5 : script.started) || script.action_requested ||
            (script.flags & 4) == 0) continue;
        // SP_Activate hands Action on a switch's player to Switch_Activate; the switch loop below does that.
        if (script.switch_owned) continue;
        if (script.garage_lift) {
            // Old path: only a staged lift takes Action. Generic path: only a lift standing at a hold.
            if (!script.staged || !(script.generic ? script.staged->paused() : script.staged->staged())) continue;
            for (const auto& part : script.staged->entities()) {
                if (part.hash != 0x020006b2 && part.hash != 0x020006b3) continue;
                const Vec3 button{part.transform[12], part.transform[13], part.transform[14]};
                const float dd = dist2(center, button);
                if (dd < best_d) {
                    best_d = dd;
                    best_script = &script;
                }
            }
            continue;
        }
        if ((script.flags & 1) != 0 && script.trigger_channel != 0 && !channels_.on(script.trigger_channel))
            continue;
        const float dd = dist_to(script.placement);
        if (dd < best_d) {
            best_d = dd;
            best_script = &script;
        }
    }
    if (best_script) {
        best_script->action_requested = true;
        return true;
    }
    if (best_door) return use_door(*best_door, actor_pos.value_or(center));
    Switch* best_sw = nullptr;
    best_d = radius * radius;
    for (Switch& sw : switches_) {
        const StaticInstance* s = statics(sw.placement);
        const std::uint32_t cls = s ? s->object_class() : 0;
        if (cls != 41 && cls != 46 && cls != 48 && cls != 49) continue;
        const float dd = dist_to(sw.placement);
        if (dd < best_d) {
            best_d = dd;
            best_sw = &sw;
        }
    }
    if (best_sw) return use_switch(*best_sw);
    return false;
}
void SpObjects::add_script_action_trigger(std::uint16_t channel, const Vec3& center, float reach) {
    if (channel == 0 || channel >= 256 || std::any_of(script_action_triggers_.begin(), script_action_triggers_.end(),
            [channel](const ScriptActionTrigger& target) { return target.channel == channel; })) return;
    script_action_triggers_.push_back({channel, center, reach});
}

void SpObjects::unlock_keypad(const Keypad& pad, const Vec3& from) {
    channels_.set(pad.unlock_channel, true);
    sounds_.push_back({0x5da, pad.face, false});
    // Lock_Unlock opens the associated door from Bond's side.
    for (auto& door : doors_) {
        if (door.lock_channel == pad.unlock_channel)
            set_door_target(door, true, from);
    }
}

bool SpObjects::submit_keypad(std::string_view code) {
    const auto selection = std::exchange(active_keypad_, std::nullopt);
    if (!selection) return false;
    const auto& pad = keypads_[*selection];
    const auto& expected = keypad_codes_[pad.code_index];
    if (code != std::string_view(expected.data(), expected.size())) return false;
    unlock_keypad(pad, keypad_actor_);
    return true;
}

std::string SpObjects::decryptor_display() const {
    if (!decryptor_target_) return {};
    const auto& pad = keypads_[*decryptor_target_];
    std::string display(4, '*');
    std::copy_n(keypad_codes_[pad.code_index].begin(), pad.digits, display.begin());
    if (pad.digits < int(display.size()))
        display[pad.digits] = char('0' + int(pad.progress / 4) % 10);
    return display;
}

std::optional<std::string> SpObjects::take_keypad_hint() {
    return std::exchange(keypad_hint_, std::nullopt);
}

void SpObjects::restore_laser_tests(const LaserTestState& state) {
    if (level_id_ < 0x07000009 || level_id_ > 0x0700000b) return;
    laser_tests_ = state;
    if (level_id_ == 0x0700000b) laser_tests_.office_remaining = 0;
    channels_.set(kOfficeLaserTest, laser_tests_.office_remaining > 0);
    channels_.set(kExecutiveLaserTest, laser_tests_.executive_remaining > 0 ||
                                        laser_tests_.handover_remaining > 0);
}

void SpObjects::update_laser_tests(float frames) {
    auto tick_test = [&](float& remaining, std::uint16_t channel, std::uint32_t completion_sound) {
        if (remaining <= 0) return;
        constexpr std::array<std::pair<float, std::uint32_t>, 4> announcements{{
            {180, 0x295}, {120, 0x296}, {60, 0x297}, {10, 0x298},
        }};
        const float next = std::max(0.0f, remaining - frames);
        for (const auto& [seconds, sound] : announcements) {
            const float threshold = seconds * FrameTiming::kReferenceHz;
            if (remaining > threshold && next <= threshold) sounds_.push_back({sound, {}, false});
        }
        remaining = next;
        if (remaining == 0) {
            channels_.set(channel, false);
            sounds_.push_back({completion_sound, {}, false});
        }
    };
    tick_test(laser_tests_.office_remaining, kOfficeLaserTest, 0x2a3);
    tick_test(laser_tests_.executive_remaining, kExecutiveLaserTest, 0x43d);
    if (laser_tests_.handover_remaining > 0) {
        laser_tests_.handover_remaining = std::max(0.0f, laser_tests_.handover_remaining - frames);
        if (laser_tests_.handover_remaining == 0) {
            laser_tests_.executive_remaining = kLaserTestDuration;
            sounds_.push_back({0x438, {}, false});
        }
    }
}

void SpObjects::update_keypads(const WeaponEvents& weapons, float frames) {
    decryptor_target_.reset();
    for (std::size_t i = 0; i < keypads_.size(); ++i) {
        auto& pad = keypads_[i];
        const auto& placed = level_.placements()[pad.placement];
        if (!channels_.on(pad.unlock_channel)) {
            const WeaponEvents::DecryptorUse* aimed = nullptr;
            const Vec3 normal{pad.pose[8], pad.pose[9], pad.pose[10]};
            const Vec3 right{pad.pose[0], pad.pose[1], pad.pose[2]};
            const Vec3 up{pad.pose[4], pad.pose[5], pad.pose[6]};
            for (const auto& shot : weapons.decryptor_uses) {
                const Vec3 ray = shot.to - shot.from;
                const float span = length(ray);
                if (span < 1e-4f) continue;
                const Vec3 direction = ray * (1.0f / span);
                const float approach = -dot(normal, direction);
                const float front = dot(normal, shot.from - pad.face);
                if (approach < .05f || front <= 0) continue;
                const float distance = front / approach;
                // Target the faceplate instead of its individual collision triangles.
                // The trace is clipped to obstructions, with a small tolerance for
                // the wall immediately behind the keypad.
                if (distance > span + .045f) continue;
                const Vec3 offset = shot.from + direction * distance - pad.face;
                if (std::abs(dot(offset, right)) > .14f || std::abs(dot(offset, up)) > .16f) continue;
                aimed = &shot;
                break;
            }
            if (aimed) {
                decryptor_target_ = i;
                pad.aim_grace = .25f * FrameTiming::kReferenceHz;
                pad.progress += float(aimed->weapon == 87 ? 3 : 1) * frames;
                if (pad.progress > 40.0f * float(4 - pad.digits)) {
                    ++pad.digits;
                    if (pad.digits == 4) unlock_keypad(pad, aimed->from);
                    else sounds_.push_back({0x5db, pad.face, false});
                    pad.progress = 5;
                }
            } else if (pad.aim_grace > 0) {
                // Brief reticle slips pause the scan rather than eating work.
                pad.aim_grace -= frames;
            } else {
                pad.progress = std::max(0.0f, pad.progress - 4.0f * frames);
                if (pad.progress == 0) pad.digits = 0;
            }
        }
        std::size_t unlocked_model = SIZE_MAX;
        if (channels_.on(pad.unlock_channel)) {
            const auto& models = level_.chunks()[placed.chunk].chunk.models;
            const auto open = std::find_if(models.begin(), models.end(), [](const Model& model) {
                return model.hash == 0x02000378;
            });
            if (open != models.end()) unlocked_model = std::size_t(open - models.begin());
        }
        hides_.push_back(pad.placement);
        draws_.push_back({.placement = pad.placement, .transform = pad.pose, .model = unlocked_model});
    }
}

void SpObjects::register_photos(const WeaponEvents& events) {
    if (photo_subjects_.empty()) return;
    for (const auto& photo : events.photos) {
        for (const auto& hit : trigger_volumes_.ray_hits(photo.from, photo.to, pick::kIgnoreGhost)) {
            const auto subject = std::find_if(photo_subjects_.begin(), photo_subjects_.end(),
                [&](const PhotoSubject& target) { return target.placement == hit.placement; });
            if (subject == photo_subjects_.end()) continue;
            channels_.set(subject->channel, true);
        }
    }
}

std::uint16_t SpObjects::q_worm_target(const Vec3& from, const Vec3& to) const {
    if (q_worm_computers_.empty()) return 0;
    for (const auto& hit : trigger_volumes_.ray_hits(from, to, pick::kIgnoreGhost)) {
        const auto pc = std::find_if(q_worm_computers_.begin(), q_worm_computers_.end(),
                                     [&](const QWormComputer& target) { return target.placement == hit.placement; });
        if (pc != q_worm_computers_.end())
            return channels_.on(pc->install_channel) ? 0 : pc->install_channel;
    }
    return 0;
}

std::size_t SpObjects::door_count() const { return doors_.size(); }

bool SpObjects::any_door_open() const {
    for (const DoorObject& d : doors_)
        if (d.progress > 0.05f) return true;
    return false;
}

void SpObjects::smash(Breakable& b, WeaponSystem* weapons) {
    b.broken = true;
    if (b.signal_frames <= 0) channels_.set(b.out_channel, true);
    if (b.is_break) {
        // Break_Kill (0x12b970): glass always plays 46; anything else draws one of two smash sounds.
        const std::uint32_t sound = b.break_type == 2 ? 46u : game_rng().random() % 100 < 41 ? 1522u : 1523u;
        sounds_.push_back({sound, b.center, true});
        if (b.break_type == 2) {
            shattered_.push_back(b.placement);
        } else {
            // Debris_Create_Loop (0x1ed548): a chunk leaves every third collision triangle along that
            // triangle's normal. The original takes the material from the hit that broke the object
            // (16 when it has none); the triangle's own material stands in for it here.
            const Placement& p = level_.placements()[b.placement];
            const Bytes data = level_.chunks()[p.chunk].chunk.models[p.model].collision;
            if (!data.empty()) {
                const Collision shape = parse_collision(data);
                for (std::size_t i = 0; i < shape.tris.size() && break_debris_.size() < 96; i += 3) {
                    const CollisionTri& tri = shape.tris[i];
                    const Vec3 middle = (tri.v[0] + tri.v[1] + tri.v[2]) * (1.0f / 3.0f);
                    const Mat4& m = p.transform;
                    const Vec3 n = tri.normal;
                    const Vec3 world_normal{m[0] * n[0] + m[4] * n[1] + m[8] * n[2], m[1] * n[0] + m[5] * n[1] + m[9] * n[2],
                                            m[2] * n[0] + m[6] * n[1] + m[10] * n[2]};
                    const int surface = (tri.material & 0x3F) != 0 ? tri.material & 0x3F : 16;
                    break_debris_.push_back({transform_point(m, middle), normalised(world_normal), surface});
                }
            }
        }
    }
    if (b.sound != 0 && b.sound != 0xFFFF) sounds_.push_back({b.sound, b.center, true});
    if (weapons && b.blast_power != 0) {
        WeaponDef blast;
        blast.blast_radius = b.blast_radius;
        blast.damage = float(b.blast_power) * 10.0f;
        constexpr std::uint32_t kSmallBlast = 0x06000027;
        constexpr std::uint32_t kElectricalBlast = 0x0600004f;
        constexpr std::uint32_t kLargeBlast = 0x06000052;
        const auto script = b.blast_power == 1 ? kSmallBlast : b.blast_power == 2 ? kElectricalBlast : kLargeBlast;
        weapons->explode_at(b.center, blast, -1, 1.0f, script);
    }
}

void SpObjects::break_near(const std::array<float, 3>& pos) {
    for (Breakable& b : breakables_) {
        if (b.broken) continue;
        if (dist2(b.center, pos) < (b.radius + 1.0f) * (b.radius + 1.0f)) smash(b);
    }
}

void SpObjects::set_link_byte(const std::array<float, 3>& pos, std::uint8_t value) {
    // Event 11 writes the linked door's lock byte: lock/unlock the nearest door [INFERENCE].
    DoorObject* best = nullptr;
    float best_d = 0;
    for (DoorObject& d : doors_) {
        const auto pp = placement_pos(d.placement);
        const float dd = dist2(pp, pos);
        if (!best || dd < best_d) {
            best = &d;
            best_d = dd;
        }
    }
    if (!best) return;
    if (value != 0) {
        best->locked_shown = true;  // freeze shut like `Door_Activate`'s denied path
        best->opening = false;
    } else {
        best->locked_shown = false;
    }
}

bool SpObjects::activate_load_level(const TriggerObject& trigger, bool signalled) {
    const auto requirement = trigger.out_channel;
    if (requirement != 0 && !channels_.on(int(requirement))) {
        // Bond can reach the Delta vestibule without crossing the A5 plate.
        // After Rook's deployment scene, trying the hatch calls him over too.
        if (level_id_ == kCountdownBase && trigger.level_id == kDeltaSector) {
            if (channels_.on(kRookDeployment)) channels_.set(kRookApproach, true);
            else if (channels_.on(kControlCenterReleased)) channels_.set(kRookScene, true);
        }
        texts_.push_back({0x02000021, 180, 1});  // "you can't leave yet"
        return false;
    }
    exit_channel_ = trigger.inputs[signalled ? 2 : 1];
    // Several sections end on an objective that nothing placed in the map completes, and the next
    // section's opening objective waits for exactly that channel (Night Shift 75, Chain Reaction 35,
    // Phoenix Fire 77 and 74, Countdown 142). Leaving through the load point is what completes it.
    // [INFERENCE: the routine that sets it in the original was not found.]
    if (exit_channel_ == 0) {
        if (const auto handoff = section_handoffs_.find(trigger.level_id); handoff != section_handoffs_.end())
            exit_channel_ = handoff->second;
    }
    if (exit_channel_ != 0) channels_.set(exit_channel_, true);
    consumed_exit_channel_ = signalled ? trigger.inputs[0] : 0;
    load_level_ = trigger.level_id;
    return true;
}

std::uint32_t SpObjects::take_load_level() {
    const std::uint32_t out = load_level_;
    load_level_ = 0;
    return out;
}

std::uint32_t SpObjects::take_movie() {
    const std::uint32_t out = movie_;
    movie_ = 0;
    return out;
}

std::vector<SoundRequest> SpObjects::take_sounds() {
    std::vector<SoundRequest> out;
    out.swap(sounds_);
    return out;
}

std::vector<std::uint32_t> SpObjects::take_music() {
    std::vector<std::uint32_t> out;
    out.swap(music_);
    return out;
}

std::vector<SpObjects::Text> SpObjects::take_texts() {
    std::vector<Text> out;
    out.swap(texts_);
    return out;
}

SpObjects::Census SpObjects::census() const {
    Census c;
    const MapChunk* map = level_.map() ? &level_.map()->chunk : nullptr;
    if (!map) {
        c.issues.push_back("no Map entry");
        return c;
    }
    for (std::size_t i = 0; i < level_.placements().size(); ++i) {
        const Placement& p = level_.placements()[i];
        if (p.instance >= map->statics.size()) continue;
        const StaticInstance& s = map->statics[p.instance];
        if ((s.flags & 0x8000) != 0) continue;
        const std::uint32_t cls = s.object_class();
        if (cls < 256) c.per_class[cls]++;
    }
    return c;
}


void SpObjects::tick(const std::vector<Toucher>& touchers, const std::vector<bool>& use_pressed,
                     const WeaponEvents& weapon_events, float dt_frames, WeaponSystem* weapons,
                     const HurtSink& hurt, const CollisionWorld* world, const CollisionWorld* moving) {
    movers_.clear();
    draws_.clear();
    hides_.clear();
    ++tick_;
    auto rising = [&](int ch) { return ch > 0 && ch < 256 && channels_.on(ch) && !prev_[std::size_t(ch)]; };
    auto touching = [&](std::size_t placement, bool players_only) {
        for (const Toucher& t : touchers) {
            if (players_only && !t.is_player) continue;
            if (touch_test(placement, t)) return true;
        }
        return false;
    };
    update_laser_tests(dt_frames);
    for (LaserTrip& beam : laser_trips_) {
        channels_.set(beam.output, false);
        const bool active = !channels_.on(beam.disable);
        trigger_volumes_.set_model_enabled(beam.placement, active);
        hides_.push_back(beam.placement);
        if (!active) continue;
        Mat4 pose = level_.placements()[beam.placement].transform;
        if (beam.duration > 0) {
            const auto last = beam.path.size() - 1;
            const float key = beam.phase / beam.duration * float(last);
            beam.phase = std::fmod(beam.phase + dt_frames, beam.duration);
            const auto index = std::min(std::size_t(key), last - 1);
            const PathKey& a = beam.path[index];
            const PathKey& b = beam.path[index + 1];
            const float t = key - float(index);
            const Vec3 pos = spline_eval3d(beam.path[index > 0 ? index - 1 : 0].pos, a.pos, b.pos,
                                           beam.path[std::min(index + 2, last)].pos, t);
            const auto q = slerp_acc(a.quat, b.quat, t);
            pose = quat_trans_to_mat({q[0], q[1], q[2], q[3]}, pos);
            trigger_volumes_.move_model(beam.placement, pose);
        }
        draws_.push_back({.placement = beam.placement, .transform = pose,
                          .tint = {3.5f, 1, 1}, .night_sight_only = true});
    }
    std::vector<bool> touched_meshes(trigger_meshes_.size());
    bool has_capsule = false;
    for (const Toucher& t : touchers) {
        if (!t.is_player || !t.capsule) continue;
        has_capsule = true;
        CylinderQuery capsule = *t.capsule;
        capsule.pick = 0;
        capsule.hit = hitflag::kNoPushOut;
        for (const auto& hit : trigger_volumes_.cylinder(capsule).hits)
            touched_meshes[hit.placement] = true;
    }
    auto use_near = [&](std::size_t placement, float radius) {
        const auto pp = placement_pos(placement);
        for (const Toucher& t : touchers) {
            if (!t.is_player || t.slot < 0 || std::size_t(t.slot) >= use_pressed.size()) continue;
            if (!use_pressed[std::size_t(t.slot)]) continue;
            if (dist2(pp, t.pos) < radius * radius) return true;
        }
        return false;
    };
    update_keypads(weapon_events, dt_frames);
    // ---- doors (`Door_Update`) ----
    for (DoorObject& d : doors_) {
        const auto center = placement_pos(d.placement);
        // Proximity scan (`Door_Update` sphere test): anyone within ~3 m of the panel.
        bool near = false;
        for (const Toucher& t : touchers) {
            // Match the guard standing behind this floor's panels, at z=-0.9.
            if (d.drone_only && (t.is_player || t.pos[2] < center[2] - .9f ||
                                 std::abs(t.pos[1] - center[1] - 1.15f) > 1.5f)) continue;
            if (dist2(center, t.pos) < (3.0f + t.radius) * (3.0f + t.radius)) {
                near = true;
                break;
            }
        }
        if (d.signal_driven) {
            if (!d.opening && d.laser_lock) {
                bool heated = false;
                for (const ImpactEvent& impact : weapon_events.impacts) {
                    if (impact.on_body || (impact.weapon != 0x4e && impact.weapon != 0x4f)) continue;
                    if (impact.placement != d.placement) {
                        // At the seam the frame or door can win the ray by a few centimeters.
                        // Only accept a contact immediately beside this hinge's authored bounds.
                        const auto bounds = bounds_.find(d.placement);
                        if (bounds == bounds_.end()) continue;
                        const auto& [lo, hi] = bounds->second;
                        Vec3 nearest;
                        for (std::size_t axis = 0; axis < 3; ++axis)
                            nearest[axis] = std::clamp(impact.point[axis], lo[axis], hi[axis]);
                        if (dist2(impact.point, nearest) > .07f * .07f) continue;
                    }
                    d.lock_heat += (impact.weapon == 0x4e ? 3.0f : 10.0f) * dt_frames;
                    d.cooling_delay = 2;
                    heated = true;
                }
                if (!heated && d.cooling_delay <= 0) d.lock_heat = std::max(0.0f, d.lock_heat - dt_frames);
                if (!heated) d.cooling_delay -= dt_frames;
                if (d.lock_heat >= 252) {
                    d.opening = true;
                    if (d.cut_signal != 0) channels_.set(d.cut_signal, true);
                    sounds_.push_back({0x249, center, true});
                }
            }
            if (!d.opening && d.open_signal != 0 && channels_.on(d.open_signal)) {
                d.opening = true;
                if (d.open_sound != 0 && d.open_sound != 0xffff) sounds_.push_back({d.open_sound, center, true});
            }
            if (d.opening) {
                d.progress = std::min(1.0f, d.progress + d.rate * dt_frames);
                d.lock_heat = std::max(0.0f, d.lock_heat - 2.0f * dt_frames);
            }
        } else if (d.rate > 0) {
            d.rattle_cooldown = std::max(0.0f, d.rattle_cooldown - dt_frames);
            if (d.swings_both_ways && d.has_local && !door_locked(d)) {
                const auto& closed = d.path[1];
                const auto& q = closed.quat;
                const Mat4 m = quat_trans_to_mat({q[0], q[1], q[2], q[3]}, closed.pos);
                const Vec3 side{m[0], m[1], m[2]}, norm{m[8], m[9], m[10]};
                for (const Toucher& actor : touchers) {
                    if (!actor.move_target || std::abs(actor.pos[1] - center[1]) > 1.65f) continue;
                    const Vec3 from = actor.pos - closed.pos;
                    const Vec3 segment = *actor.move_target - actor.pos;
                    const float depth = dot(from, norm), step = dot(segment, norm);
                    if (std::abs(step) < 1e-5f) continue;
                    const float t = -depth / step;
                    if (t < 0 || t > 1 || std::hypot(segment[0] * t, segment[2] * t) > 2.0f) continue;
                    const float crossing = dot(from + segment * t, side);
                    if (crossing < d.local_mn[0] - actor.radius || crossing > d.local_mx[0] + actor.radius) continue;
                    set_door_target(d, true, actor.pos);
                    break;
                }
            }
            if (level_id_ == kCountdownBase && d.lock_channel == kControlCenterReleased &&
                (channels_.on(kControlCenterEntered) || channels_.on(kControlCenterSealed))) {
                // Kiko seals both leaves. The last generator failure opens the
                // exit automatically, even if Bond is still across the room.
                d.opening = !door_locked(d);
                if (d.opening) d.idle_frames = 0;
            } else if (d.lock_channel != 0) {
                const bool locked = door_locked(d);
                if (locked) d.opening = false;
                else {
                    d.locked_shown = false;
                    if (d.lock_known && d.was_locked) {
                        // Door_Update: the unlock edge announces itself and opens the door towards Bond.
                        // The original skips the text on these two maps.
                        if (level_id_ != kCountdownBase && level_id_ != 0x0700004a)
                            texts_.push_back({0x02000003, 180, 1});  // "Door Unlocked"
                        Vec3 from = center;
                        for (const Toucher& t : touchers)
                            if (t.is_player) from = t.pos;
                        if (!d.drone_only) set_door_target(d, true, from);
                    }
                    // Both secure-room leaves are linked to the card reader and
                    // share a channel even though their authored origins are zero.
                    const bool control_exit = level_id_ == kOmegaSector && d.lock_channel == kOmegaControlConsole;
                    if (d.auto_door && (near || control_exit || (!d.drone_only && d.group == 1))) d.opening = true;
                }
                d.was_locked = locked;
                d.lock_known = true;
                if (use_near(d.placement, 2.5f)) use_door(d, center);
            } else if (d.locked_shown) {  // frozen by the denied path; the unlock channel releases it
                if (d.unlock_channel != 0 && channels_.on(int(d.unlock_channel))) {
                    d.locked_shown = false;
                    d.opening = true;
                }
            } else {
                if (d.unlock_channel != 0 && channels_.on(int(d.unlock_channel))) {
                    d.locked_shown = false;
                    d.opening = true;
                } else if (d.unlock_channel != 0 && d.progress >= 1.0f && !near) {
                    // A script may clear an already-open door's channel to close it once clear.
                    d.opening = false;
                } else if (d.auto_door && near) {
                    d.locked_shown = false;
                    d.opening = true;
                }
                if (use_near(d.placement, 2.5f)) use_door(d, center);
            }
            const bool was_open = d.progress > 0.02f;
            d.progress = std::clamp(d.progress + (d.opening ? d.rate * dt_frames : -d.rate * dt_frames), 0.0f, 1.0f);
            const bool is_open = d.progress > 0.02f;
            if (is_open && !was_open && d.open_sound != 0) sounds_.push_back({d.open_sound, center, true});
            if (!is_open && was_open && d.close_sound != 0) sounds_.push_back({d.close_sound, center, true});
            if (is_open && !near) {
                d.idle_frames += dt_frames;
                // Door_Update checks the six-second timer even for a manual hinge.
                if ((d.auto_door || d.swings_both_ways) && !d.hold_open &&
                    d.idle_frames > 6 * FrameTiming::kReferenceHz) d.opening = false;
            } else {
                d.idle_frames = 0;
            }
            // `Door_SetState` reports a change. Reasserting on every tick masks scripted clears.
            if (d.unlock_channel != 0 && was_open != is_open)
                channels_.set(d.unlock_channel, is_open);
        }
        // Publish the solid: the model-space box posed by the live matrix (correct for both
        // sliders and swung panels); falls back to the shifted closed box without local bounds.
        std::array<float, 16> pose{};
        door_pose(d, pose);
        Mat4 pm;
        for (int k = 0; k < 16; ++k) pm[std::size_t(k)] = pose[std::size_t(k)];
        Mover m;
        if (d.has_local) {
            bool init = false;
            for (int cx = 0; cx < 8; ++cx) {
                const Vec3 corner{(cx & 1) != 0 ? d.local_mx[0] : d.local_mn[0],
                                  (cx & 2) != 0 ? d.local_mx[1] : d.local_mn[1],
                                  (cx & 4) != 0 ? d.local_mx[2] : d.local_mn[2]};
                const Vec3 w = transform_point(pm, corner);
                if (!init) {
                    m.min = w;
                    m.max = w;
                    init = true;
                } else {
                    for (int k = 0; k < 3; ++k) {
                        m.min[std::size_t(k)] = std::min(m.min[std::size_t(k)], w[std::size_t(k)]);
                        m.max[std::size_t(k)] = std::max(m.max[std::size_t(k)], w[std::size_t(k)]);
                    }
                }
            }
        } else {
            std::array<float, 3> mn{}, mx{};
            object_bounds(d.placement, mn, mx);
            m.min = mn;
            m.max = mx;
        }
        m.id = std::uint32_t(d.placement);
        if (d.has_last) m.displacement = {m.max[0] - d.last_max[0], m.max[1] - d.last_max[1], m.max[2] - d.last_max[2]};
        d.last_max = m.max;
        d.has_last = true;
        movers_.push_back(m);
        DrawOverride dr;
        dr.placement = d.placement;
        dr.transform = pose;
        const float heat = d.lock_heat / 255.0f;
        dr.tint = {1.0f + heat, 1.0f - heat, 1.0f - heat};
        draws_.push_back(dr);
        hides_.push_back(d.placement);
    }
    // Clear before sampling so paired volumes on the same channel OR together.
    // Returning through them after the sabotage produces a fresh edge.
    for (const auto& trigger : triggers_)
        if (trigger.momentary) channels_.set(int(trigger.out_channel), false);
    // ---- touch triggers ----
    for (TriggerObject& t : triggers_) {
        if (t.gate_channel != 0 && !channels_.on(int(t.gate_channel))) continue;
        if (channels_.on(t.disable_channel)) continue;
        const bool mesh_trigger = (t.type == 1 || t.type == 2) && trigger_meshes_[t.placement];
        const auto inside_volume = [&](const Toucher& actor) {
            const auto& [lo, hi] = bounds_.at(t.placement);
            const auto& p = actor.pos;
            return p[0] >= lo[0] && p[0] <= hi[0] && p[1] >= lo[1] && p[1] <= hi[1] &&
                   p[2] >= lo[2] && p[2] <= hi[2];
        };
        bool player_touch = (t.touch_mask & 8) != 0 &&
            (mesh_trigger && has_capsule ? touched_meshes[t.placement] : touching(t.placement, true));
        if (!player_touch && (t.touch_mask & 8) != 0 &&
            (t.type == 2 || level_id_ == 0x0700004a || level_id_ == kCountdownBase ||
             level_id_ == kDeltaSector || level_id_ == kOmegaSector) && mesh_trigger) {
            // A capsule wholly inside a touch volume may miss every boundary triangle.
            player_touch = std::any_of(touchers.begin(), touchers.end(), [&](const Toucher& actor) {
                return actor.is_player && inside_volume(actor);
            });
        }
        const auto drone_at_trigger = [&](const Toucher& actor) {
            if (actor.is_player || !touch_test(t.placement, actor)) return false;
            if (!mesh_trigger || !actor.capsule) return true;
            auto capsule = *actor.capsule;
            capsule.hit = hitflag::kNoPushOut;
            const auto hits = trigger_volumes_.cylinder(capsule).hits;
            if (std::any_of(hits.begin(), hits.end(),
                    [&](const CollisionHit& hit) { return hit.placement == t.placement; })) return true;
            return t.type == 2 && inside_volume(actor);
        };
        const bool drone_touch = (t.touch_mask & 0x10) != 0 &&
            std::any_of(touchers.begin(), touchers.end(), drone_at_trigger);
        bool touch = player_touch || drone_touch;
        // Trigger_Hit uses the extra actor list for combined touch masks. Each listed
        // requirement must be present in the same volume (Bond, any drone, or a skin ID).
        if ((t.touch_mask & 0x18) == 0x18) {
            for (const std::uint16_t actor : t.inputs) {
                if (!touch || actor == 0) break;
                if (actor == 0x0e) touch = player_touch;
                else if (actor == 0x0b) touch = drone_touch;
                else touch = std::any_of(touchers.begin(), touchers.end(), [&](const Toucher& candidate) {
                    return candidate.skin_hash != 0 && std::uint16_t(candidate.skin_hash) == actor &&
                           drone_at_trigger(candidate);
                });
            }
        }
        if (std::exchange(t.activated, false) && t.momentary) touch = true;
        const bool was = t.touched;
        t.touched = touch;
        switch (t.type) {
        case 1:  // TouchOnce: latch once on the rising edge
            if (touch && !t.once_fired) {
                t.once_fired = true;
                if (t.out_channel != 0) channels_.set(int(t.out_channel), true);
            }
            break;
        case 2: {  // Touch / SS: latch while touched (SS also ORs its value channel)
            const bool ss = t.value != 0 || t.rate != 0;
            bool out = touch;
            if (ss && t.value != 0 && channels_.on(int(t.value))) out = true;
            if (out && t.out_channel != 0) channels_.set(int(t.out_channel), true);
            if (ss && out && !was && t.rate != 0) {
                const auto pp = placement_pos(t.placement);
                sounds_.push_back({std::uint32_t(t.rate), pp, true});
            }
            break;
        }
        case 10: {  // LoadLevel (`Trigger_Activate`): A = p1 required, B = p2 picks D = p4 else C = p3
            if (t.cooldown > 0) {
                t.cooldown--;
                break;
            }
            // Trigger_Update also activates the exit when its p2 channel goes high.
            // This is the only activation path for load points without a touch volume.
            const std::uint16_t cond = t.inputs[0];
            const bool signalled = channels_.on(cond);
            if (!signalled && (!touch || (cond != 0 && !trigger_meshes_[t.placement]))) break;
            if (!activate_load_level(t, signalled)) t.cooldown = 90;
            break;
        }
        case 13:  // MoviePlayer: touch or gate edge plays the script
            if ((touch && !was) || rising(int(t.gate_channel))) {
                if (t.script_hash != 0) movie_ = t.script_hash;
            }
            break;
        default:
            break;
        }
    }
    for (const LaserTrip& beam : laser_trips_) {
        if (!channels_.on(beam.disable) && touched_meshes[beam.placement])
            channels_.set(beam.output, true);
    }
    // ---- multiplex logic (no volumes) ----
    for (TriggerObject& m : multiplex_) {
        switch (m.type) {
        case 3: {  // AND
            bool any = false, all = true;
            for (std::uint16_t ch : m.inputs) {
                if (ch == 0) continue;
                any = true;
                if (!channels_.on(int(ch))) all = false;
            }
            if (any && m.out_channel != 0) channels_.set(int(m.out_channel), all);
            break;
        }
        case 12: {  // OR
            bool any = false;
            for (std::uint16_t ch : m.inputs) {
                if (ch != 0 && channels_.on(int(ch))) any = true;
            }
            if (m.out_channel != 0) channels_.set(int(m.out_channel), any);
            break;
        }
        case 5:  // fan-out: inputs follow the output
            for (std::uint16_t ch : m.inputs) {
                if (ch == 0) continue;
                channels_.set(int(ch), m.out_channel != 0 && channels_.on(int(m.out_channel)));
            }
            break;
        case 4: {  // Trigger_MultiplexSIn: all on, each input may precede its predecessor by at most four ticks.
            if (level_id_ == kCountdownBase && (m.out_channel == kRookScene || m.out_channel == kRookApproach) &&
                channels_.on(int(m.out_channel))) break;  // one-shot encounter stages, including hatch Action
            bool ordered = m.inputs[0] != 0;
            std::uint64_t previous = 0;
            for (const std::uint16_t ch : m.inputs) {
                if (!ordered || ch == 0) break;
                if (!channels_.on(ch)) {
                    ordered = false;
                    break;
                }
                const auto activated = rising(ch) ? tick_ : channel_activated_[ch];
                ordered = activated + 4 >= previous;
                previous = activated;
            }
            channels_.set(int(m.out_channel), ordered);
            break;
        }
        default:
            break;
        }
    }
    for (const auto& [gate, out] : channel_clears_)
        if (channels_.on(gate)) channels_.set(out, false);
    // Tower C's Trigger_Calc starts the roof scene once the two files
    // objectives are complete and Bond uses the west stairwell door.
    if (level_id_ == 0x0700000b && channels_.on(52)) channels_.set(45, true);
    tick_switches(touchers, use_pressed);
    for (MusicTrigger& trigger : music_triggers_) {
        if (trigger.retired) continue;
        if (channels_.on(trigger.stop_channel)) trigger.retired = true;
        if (channels_.on(trigger.channel)) trigger.remaining = 30.0f;
        if (trigger.remaining <= 0.0f) continue;
        trigger.remaining -= dt_frames;
        music_.push_back(trigger.event);
        if (trigger.once) trigger.retired = true;
    }
    for (auto& blocker : dynamic_blockers_) {
        if (!blocker.removed && (blocker.show_channel == 0 || channels_.on(blocker.show_channel))) {
            const bool hide = channels_.on(blocker.hide_channel);
            blocker.removed = hide && !blocker.reversible;
            blocker.visible = !hide;
        }
        if (!blocker.visible || blocker.pose) hides_.push_back(blocker.placement);
        if (blocker.visible && blocker.pose) draws_.push_back({blocker.placement, *blocker.pose});
    }
    tick_damage(touchers, weapon_events, dt_frames, weapons, hurt, world, moving);
}
namespace {

// Height of a model's origin above the plane its box rests on, for the rotation in `m`.
float support_height(const Mat4& m, const Vec3& min, const Vec3& max) {
    float lowest = 0.0f;
    for (int corner = 0; corner < 8; ++corner) {
        const float x = corner & 1 ? max[0] : min[0], y = corner & 2 ? max[1] : min[1], z = corner & 4 ? max[2] : min[2];
        lowest = std::min(lowest, m[1] * x + m[5] * y + m[9] * z);
    }
    return -lowest;
}

// Turns the rotation part of `m` by `angle` about the unit world axis `axis`, keeping the translation.
void rotate_about(Mat4& m, const Vec3& axis, float angle) {
    const float c = std::cos(angle), s = std::sin(angle);
    for (int column = 0; column < 3; ++column) {
        const Vec3 v{m[column * 4], m[column * 4 + 1], m[column * 4 + 2]};
        const Vec3 turned = v * c + cross(axis, v) * s + axis * (dot(axis, v) * (1.0f - c));
        std::copy(turned.begin(), turned.end(), m.begin() + column * 4);
    }
}

}  // namespace

void SpObjects::add_weapon_drop(const Placement& model, int weapon, int rounds) {
    if (rounds <= 0) return;
    const auto& chunk = level_.chunks()[model.chunk].chunk;
    const auto& mesh = chunk.models[model.model];
    const Vec3 center = transform_point(model.transform, {mesh.params[0], mesh.params[1], mesh.params[2]});
    WeaponDrop drop{model, center, mesh.params[3] + 1.1f, weapon, rounds, 120.0f * FrameTiming::kReferenceHz};
    const ModelBox box = model_box(chunk, model.model);
    drop.min = box.min;
    drop.max = box.max;
    for (int axis = 0; axis < 3; ++axis)
        if (box.max[axis] - box.min[axis] < box.max[drop.flat_axis] - box.min[drop.flat_axis]) drop.flat_axis = axis;
    weapon_drops_.push_back(drop);
}

void SpObjects::fall_weapon_drop(WeaponDrop& drop, float dt, const CollisionWorld& world,
                                 const CollisionWorld* moving) const {
    constexpr unsigned floor_mask = 0x50d;  // Pickup_Update state 0
    constexpr float gravity = 9.8f;         // WldGravity
    constexpr float turn_rate = 7.0f;       // rad/s
    Mat4& m = drop.model.transform;
    Vec3 pos{m[12], m[13], m[14]};
    const auto floor_under = [&](const Vec3& from, const Vec3& to) {
        auto hit = world.ray(from, to, floor_mask);
        if (moving) {
            const auto other = moving->ray(from, to, floor_mask);
            if (other && (!hit || other->dist < hit->dist)) hit = other;
        }
        return hit;
    };

    // The original keeps the hand's orientation. Tipping the thinnest side down while it falls leaves
    // the gun lying flat instead of balanced on its muzzle or grip.
    Vec3 up{0, 1, 0};
    bool turning = false;
    {
        const int a = drop.flat_axis * 4;
        Vec3 axis{m[a], m[a + 1], m[a + 2]};
        const float scale = length(axis);
        if (scale > 1e-5f) {
            axis = axis * (1.0f / scale);
            if (axis[1] < 0.0f) up = {0, -1, 0};
            const Vec3 hinge = cross(axis, up);
            const float sine = length(hinge);
            const float angle = std::atan2(sine, dot(axis, up));
            if (sine > 1e-4f && angle > 1e-3f) {
                rotate_about(m, hinge * (1.0f / sine), std::min(angle, turn_rate * dt));
                turning = angle > turn_rate * dt;
            }
        }
    }
    const float rest = support_height(m, drop.min, drop.max);

    if (!drop.grounded) {
        drop.velocity = drop.velocity + Vec3{0, -gravity * dt, 0};
        const Vec3 next = pos + drop.velocity * dt;
        // Start a little above the origin so a drop that begins touching the floor still finds it.
        if (const auto hit = floor_under(pos + Vec3{0, 0.05f, 0}, next - Vec3{0, rest, 0})) {
            pos = {next[0], hit->point[1] + rest, next[2]};
            drop.velocity = {};
            drop.grounded = true;
        } else {
            pos = next;
        }
    } else if (const auto hit = floor_under(pos + Vec3{0, 0.05f, 0}, pos - Vec3{0, rest + 0.5f, 0})) {
        pos[1] = hit->point[1] + rest;   // the resting height changes while the gun tips over
    }
    std::copy(pos.begin(), pos.end(), m.begin() + 12);
    const auto& mesh = level_.chunks()[drop.model.chunk].chunk.models[drop.model.model];
    drop.center = transform_point(m, {mesh.params[0], mesh.params[1], mesh.params[2]});
    drop.settled = drop.grounded && !turning;
}

void SpObjects::update_weapon_drops(const std::vector<Toucher>& touchers, float dt_frames, WeaponSystem& weapons,
                                    const CollisionWorld& world, const CollisionWorld* moving) {
    constexpr unsigned pickup_los_mask = 0x721;  // Pickup_Update
    std::erase_if(weapon_drops_, [&](WeaponDrop& drop) {
        drop.remaining -= dt_frames;
        if (drop.remaining <= 0.0f) return true;
        if (!drop.settled) fall_weapon_drop(drop, dt_frames / FrameTiming::kReferenceHz, world, moving);
        for (const Toucher& t : touchers) {
            if (!t.is_player || t.slot < 0 || dist2(drop.center, t.pos) > drop.reach * drop.reach) continue;
            if (!world.line_of_sight(t.pos, drop.center, pickup_los_mask) ||
                (moving && !moving->line_of_sight(t.pos, drop.center, pickup_los_mask))) continue;
            if (collect_arms_pickup(weapons, t.slot, false, drop.weapon, drop.rounds)) {
                sounds_.push_back({245, drop.center, false});
                return true;
            }
            break;
        }
        return false;
    });
}

std::vector<SpObjects::PickupInfo> SpObjects::pickup_info() const {
    std::vector<PickupInfo> out;
    for (const PickupObj& p : pickups_) {
        const auto pos = placement_pos(p.placement);
        out.push_back({{pos[0], pos[1], pos[2]}, p.kind, p.arg0, p.arg1, p.taken, false});
    }
    for (const WeaponDrop& d : weapon_drops_)
        out.push_back({d.center, 0, std::uint32_t(d.weapon), std::uint32_t(d.rounds), false, true});
    return out;
}

void SpObjects::append_weapon_drops(std::vector<Placement>& models) const {
    for (const WeaponDrop& drop : weapon_drops_) models.push_back(drop.model);
}

bool SpObjects::collect_arms_pickup(WeaponSystem& weapons, int slot, bool ammo_only, int id, int rounds) {
    const WeaponTable& table = weapons.table();
    if (!ammo_only) id = table.upgrade(id);
    if (id <= 0 || id >= WeaponTable::kWeaponCount) return false;
    const WeaponDef& def = table.weapon(id);
    if (!ammo_only && !weapons.owns(slot, id)) {
        if (!weapons.give_weapon(slot, id, rounds)) return false;
        if (def.name_label != 0 && def.name_label != 0xFFFFFFFF)
            texts_.push_back({0x0200000d, 180, kPickupTextType, def.name_label});
        return true;
    }

    const int before = weapons.ammo_pool(slot, def.ammo_type) + weapons.clip(slot, id);
    if (!weapons.give_ammo(slot, id, rounds)) return false;
    const int count = weapons.ammo_pool(slot, def.ammo_type) + weapons.clip(slot, id) - before;
    if (count > 0) texts_.push_back({0x0200000e, 180, kPickupTextType, table.ammo(def.ammo_type).name_label, count});
    return true;
}

void SpObjects::tick_switches(const std::vector<Toucher>& touchers, const std::vector<bool>& use_pressed) {
    auto use_near = [&](std::size_t placement, float radius) {
        const auto pp = placement_pos(placement);
        for (const Toucher& t : touchers) {
            if (!t.is_player || t.slot < 0 || std::size_t(t.slot) >= use_pressed.size()) continue;
            if (!use_pressed[std::size_t(t.slot)]) continue;
            if (dist2(pp, t.pos) < radius * radius) return true;
        }
        return false;
    };
    for (Switch& sw : switches_) {
        const StaticInstance* s = statics(sw.placement);
        const std::uint32_t cls = s ? s->object_class() : 0;
        if (cls == 41) {  // Switch_Activate: use toggles the channel (gated)
            if (sw.generic) update_switch(sw);
            if (!use_near(sw.placement, 2.0f)) continue;
            use_switch(sw);
            continue;
        }
        if (cls == 46 || cls == 48 || cls == 49) {  // Lock/Monitor/FuseBox: use sets out
            if (!use_near(sw.placement, 2.0f)) continue;
            use_switch(sw);
            continue;
        }
        if (cls == 51) {  // Hint: a player touching the volume sees the text once
            if (channels_.on(sw.disable)) sw.fired = true;
            if (!sw.fired && (sw.gate == 0 || channels_.on(sw.gate)) &&
                std::any_of(touchers.begin(), touchers.end(), [&](const Toucher& t) {
                    return t.is_player && touch_test(sw.placement, t);
                })) {
                sw.fired = true;
                texts_.push_back({sw.label, 180, 1});
                if (sw.sound != 0 && sw.sound != 0xFFFF) {
                    const auto pp = placement_pos(sw.placement);
                    sounds_.push_back({sw.sound, pp, false});
                }
            }
            continue;
        }
        if (cls == 249) {  // SoundTrigger: rising edge on either channel plays once
            const bool a = sw.channel != 0 && channels_.on(int(sw.channel)) && !prev_[sw.channel];
            const bool b = sw.gate != 0 && channels_.on(int(sw.gate)) && !prev_[sw.gate];
            if ((a || b) && !sw.fired && sw.sound != 0 && sw.sound != 0xFFFF) {
                sw.fired = true;
                const auto pp = placement_pos(sw.placement);
                sounds_.push_back({sw.sound, pp, uparam(*s, 3) == 0});
            }
            if (!channels_.on(int(sw.channel)) && !channels_.on(int(sw.gate))) sw.fired = false;
            continue;
        }
    }
}

std::optional<Vec3> SpObjects::update_searchlights(const std::vector<Toucher>& touchers,
                                                  const CollisionWorld& world, float frames,
                                                  const CollisionWorld* moving) {
    std::optional<Vec3> detected;
    const auto orient = [](const Vec3& forward, const Vec3& up, const Vec3& pos, float reach = 1.0f) {
        Vec3 lateral = cross(up, forward);
        if (length(lateral) < 0.001f) lateral = cross(Vec3{0, 0, 1}, forward);
        const Vec3 right = normalised(lateral);
        const Vec3 vertical = cross(forward, right);
        const Vec3 span = forward * reach;
        return Mat4{right[0], right[1], right[2], 0, vertical[0], vertical[1], vertical[2], 0,
                    span[0], span[1], span[2], 0, pos[0], pos[1], pos[2], 1};
    };
    const auto viewer = std::find_if(touchers.begin(), touchers.end(), [](const Toucher& p) { return p.is_player; });
    for (Searchlight& light : searchlights_) {
        if (light.beam != SIZE_MAX) hides_.push_back(light.beam);
        if (light.pool != SIZE_MAX) hides_.push_back(light.pool);
        if ((light.on != 0 && !channels_.on(light.on)) || (light.off != 0 && channels_.on(light.off))) continue;
        const Vec3 origin = placement_pos(light.head);
        if (light.hold <= 0) {
            const float phase = light.phase * 0.013089971f;
            light.yaw = light.base_yaw + std::cos(phase) * light.amp;
            light.pitch = light.base_pitch - std::sin(phase) * light.amp;
            light.phase = std::fmod(light.phase + frames, 480.0f);
        }
        const Vec3 dir{std::sin(light.yaw) * std::cos(light.pitch), std::sin(light.pitch),
                       std::cos(light.yaw) * std::cos(light.pitch)};
        const Vec3 beam_start = origin + dir * 0.15f, beam_end = origin + dir * 100.0f;
        auto impact = world.ray(beam_start, beam_end, pick::kIgnoreGhost);
        if (moving) {
            const auto hit = moving->ray(beam_start, beam_end, pick::kIgnoreGhost);
            if (hit && (!impact || hit->dist < impact->dist)) impact = hit;
        }
        bool was_lit = false;
        if (impact) {
            for (const Toucher& p : touchers) {
                if (!p.is_player || length(p.pos - impact->point) > 2.0f) continue;
                if (!world.line_of_sight(beam_start, p.pos, pick::kIgnoreGhost) ||
                    (moving && !moving->line_of_sight(beam_start, p.pos, pick::kIgnoreGhost))) continue;
                detected = p.pos;
                was_lit = true;
                const Vec3 to = p.pos - Vec3{0, 1, 0} - origin;
                const float target_yaw = light.base_yaw + std::clamp(std::remainder(
                    std::atan2(to[0], to[2]) - light.base_yaw, 6.2831853f), -light.amp, light.amp);
                const float target_pitch = std::clamp(std::atan2(to[1], std::hypot(to[0], to[2])),
                                                      light.base_pitch - light.amp, light.base_pitch + light.amp);
                light.yaw += (target_yaw - light.yaw) * 0.15f * frames;
                light.pitch += (target_pitch - light.pitch) * 0.15f * frames;
                break;
            }
        }
        light.hold = was_lit ? 900.0f : std::max(0.0f, light.hold - frames);
        if (light.hold > 0 && light.alarm != 0) channels_.set(light.alarm, true);
        if (light.beam != SIZE_MAX) {
            const auto& p = level_.placements()[light.beam];
            const auto& mesh = level_.mesh(p.chunk, p.model);
            const Vec3 end = impact ? impact->point : origin + dir * 100.0f;
            const float beam_length = std::max(1.0f, mesh.bbox_max[2] - mesh.bbox_min[2]);
            const Vec3 up = viewer == touchers.end() ? Vec3{0, 1, 0} : viewer->pos - origin;
            draws_.push_back({light.beam, orient(dir, up, origin, length(end - origin) / beam_length)});
        }
        if (light.pool != SIZE_MAX && impact) {
            const Vec3 normal = impact->normal;
            const Vec3 axis = std::fabs(normal[2]) > 0.9f ? Vec3{1, 0, 0} : Vec3{0, 0, 1};
            const Vec3 tangent = normalised(axis - normal * dot(axis, normal));
            draws_.push_back({light.pool, orient(tangent, normal, impact->point + normal * 0.015f)});
        }
    }
    return detected;
}

void SpObjects::tick_damage(const std::vector<Toucher>& touchers, const WeaponEvents& weapon_events,
                            float dt_frames, WeaponSystem* weapons, const HurtSink& hurt,
                            const CollisionWorld* world, const CollisionWorld* moving) {
    for (FuseBox& fuse : fuse_boxes_) {
        if (fuse.green_cut && (fuse.alarm_cut || !fuse.wired)) continue;
        const Mat4& pose = level_.placements()[fuse.placement].transform;
        const Vec3 origin{pose[12], pose[13], pose[14]};
        const Vec3 right{pose[0], pose[1], pose[2]};
        const Vec3 up{pose[4], pose[5], pose[6]};
        const Vec3 normal{pose[8], pose[9], pose[10]};
        for (const auto& impact : weapon_events.impacts) {
            if (impact.shooter != 0 || impact.on_body || impact.placement != fuse.placement ||
                (impact.weapon != 0x4e && impact.weapon != 0x4f)) continue;
            bool green = true;
            if (fuse.wired) {
                const Vec3 local = impact.point - origin;
                const float x = dot(local, right);
                const float y = dot(local, up);
                const float z = dot(local, normal);
                if (y < 1.46f || y > 1.76f || z < -.025f || z > .17f || x < -.19f || x > .18f) continue;
                green = x < -.04f;
            }
            bool& cut = green ? fuse.green_cut : fuse.alarm_cut;
            if (cut) continue;
            cut = true;
            for (const auto channel : {green ? fuse.green : fuse.alarm, green ? fuse.green_done : fuse.alarm_done})
                if (channel != 0) channels_.set(channel, true);
            if (!fuse.wired) sounds_.push_back({0x249, {origin[0], origin[1], origin[2]}, true});
        }
    }
    // Breakables from bullets and blasts (`Break_Kill` / `Destroy_Smash` essence).
    for (Breakable& b : breakables_) {
        if (b.broken) {
            if (b.signal_frames > 0) {
                b.signal_frames -= dt_frames;
                if (b.signal_frames <= 0) channels_.set(b.out_channel, true);
            }
            continue;
        }
        if (b.gate != 0) {  // Destroy: smash when the gate channel is set
            if (channels_.on(int(b.gate))) {
                smash(b, weapons);
            } else if (b.mounted_laser_gate && weapons) {
                constexpr int laser = 103;
                b.laser_scorch = std::max(0.0f, b.laser_scorch - dt_frames / 127.0f);
                for (const auto& hit : weapon_events.impacts) {
                    if (hit.on_body || hit.weapon != laser || hit.placement != b.placement) continue;
                    b.hp -= weapons->table().weapon(laser).damage;
                    // The retail collision handler subtracts a laser hit's damage
                    // from the green and blue channels and restores them on intervening ticks.
                    b.laser_scorch = std::min(1.0f, b.laser_scorch + weapons->table().weapon(laser).damage / 127.0f);
                    if (b.hp >= 0) continue;
                    smash(b);
                    auto blast = weapons->table().weapon(laser);
                    blast.blast_radius = b.radius * 3.0f;
                    blast.damage = 10.0f;
                    weapons->explode_at(b.center, blast, hit.shooter);
                    break;
                }
            }
            continue;
        }
        for (const ImpactEvent& im : weapon_events.impacts) {
            if (im.on_body || im.weapon == 0x4e || im.weapon == 0x4f) continue;
            const bool hit = b.precise_hits
                ? im.placement == b.placement
                : dist2(im.point, b.center) < (b.radius + .5f) * (b.radius + .5f);
            if (!hit) continue;
            float damage = 25.0f;
            if (b.is_break && weapons && im.weapon > 0 && im.weapon < WeaponTable::kWeaponCount)
                damage = weapons->table().weapon(im.weapon).damage;
            b.hp -= damage;
        }
        for (const ExplosionEvent& ex : weapon_events.explosions) {
            if (dist2(ex.position, b.center) < (b.radius + ex.radius) * (b.radius + ex.radius)) b.hp -= 100.0f;
        }
        if (b.is_break ? b.hp < 0 : b.hp <= 0) smash(b);
    }
    for (const Breakable& b : breakables_) {
        if (b.damaged_placement != SIZE_MAX) hides_.push_back(b.damaged_placement);
        if (!b.broken) {
            if (b.laser_scorch > 0) {
                hides_.push_back(b.placement);
                const float tint = 1.0f - b.laser_scorch;
                draws_.push_back({.placement = b.placement, .transform = level_.placements()[b.placement].transform,
                                  .tint = {1.0f + b.laser_scorch, tint, tint}});
            }
            continue;
        }
        hides_.push_back(b.placement);
        if (b.damaged_model != SIZE_MAX)
            draws_.push_back({b.placement, level_.placements()[b.placement].transform, false, b.damaged_model});
    }
    // Fixed sensors: cone trip raises the alarm channel.
    for (Sensor& se : sensors_) {
        if (!sensor_enabled(se)) {
            if (se.tripped && se.alarm_channel != 0) channels_.set(int(se.alarm_channel), false);
            se.tripped = false;
            continue;
        }
        const Vec3 origin = placement_pos(se.placement);
        bool trip = false;
        for (const Toucher& t : touchers) {
            if (!t.is_player) continue;
            const Vec3 target = t.pos + Vec3{0, .5f, 0};
            const Vec3 to = target - origin;
            const float dist = length(to);
            if (dist > se.range || dist < 1e-6f) continue;
            const float angle_cos = dot(to, se.forward) / dist;
            if (angle_cos < std::sqrt(std::max(0.0f, 1.0f - se.half_sin * se.half_sin))) continue;
            if (level_id_ == 0x07000014 &&
                ((world && !world->line_of_sight(se.eye, target, pick::kIgnoreGhost)) ||
                 (moving && !moving->line_of_sight(se.eye, target, pick::kIgnoreGhost)))) continue;
            trip = true;
            break;
        }
        if (trip && !se.tripped) sounds_.push_back({1194, origin, true});  // trip beep
        if (!trip && se.tripped) sounds_.push_back({1245, origin, true});  // clear
        se.tripped = trip;
        if (se.alarm_channel != 0) channels_.set(int(se.alarm_channel), trip);
    }
    if (viewed_sensor_ && !sensor_enabled(sensors_[*viewed_sensor_])) close_security_feed();
    // Scripted shooters: range check, then hurt the player on a timer (no LOS yet [INFERENCE]).
    for (Turret& t : turrets_) {
        t.timer -= 1.0f;
        if (t.timer > 0) continue;
        const auto pp = placement_pos(t.placement);
        const Toucher* best = nullptr;
        float best_d = t.range * t.range;
        for (const Toucher& c : touchers) {
            if (!c.is_player || c.slot < 0) continue;
            const float dd = dist2(pp, c.pos);
            if (dd < best_d) {
                best_d = dd;
                best = &c;
            }
        }
        if (best && hurt) {
            hurt(best->slot, t.damage, DamageType::Bullet, pp);
            t.timer = t.period;
        } else {
            t.timer = 15.0f;  // re-scan soon when nobody is near
        }
    }
    // Hurt volumes and mines.
    for (Volume& v : volumes_) {
        if (v.kind == 254 && v.spent) {
            hides_.push_back(v.placement);
            continue;
        }
        if (v.gate_channel != 0 && !channels_.on(int(v.gate_channel))) continue;
        const auto pp = placement_pos(v.placement);
        const auto detonate = [&](int attacker) {
            v.spent = true;
            hides_.push_back(v.placement);
            if (mine_targets_) mine_targets_->set_model_enabled(v.placement, false);
            if (weapons) {
                // Use the shared blast visual, sound and chain reaction.
                WeaponDef def = weapons->table().weapon(55);
                def.blast_radius = v.radius;
                def.damage = v.damage;
                weapons->explode_at(pp, def, attacker, 1.0f, v.script);
            }
        };
        if (v.kind == 254 && v.uses_trigger_mesh && weapons) {
            const auto shot = std::ranges::find_if(weapon_events.impacts, [&](const ImpactEvent& hit) {
                return hit.placement == v.placement && !hit.on_body &&
                    hit.weapon > 0 && hit.weapon < WeaponTable::kWeaponCount &&
                    weapons->table().weapon(hit.weapon).damage > 0.0f;
            });
            if (shot != weapon_events.impacts.end()) {
                detonate(shot->shooter);
                continue;
            }
            if (std::ranges::any_of(weapon_events.explosions, [&](const ExplosionEvent& e) {
                    return dist2(e.position, pp) < e.radius * e.radius;
                })) {
                detonate(-1);
                continue;
            }
        }
        for (const Toucher& t : touchers) {
            if (!t.is_player || t.slot < 0) continue;
            if (v.uses_trigger_mesh) {
                if (t.capsule && trigger_meshes_[v.placement]) {
                    auto capsule = *t.capsule;
                    capsule.hit = hitflag::kNoPushOut;
                    const auto hits = trigger_volumes_.cylinder(capsule).hits;
                    if (std::ranges::none_of(hits, [&](const auto& hit) { return hit.placement == v.placement; }))
                        continue;
                } else if (!touch_test(v.placement, t)) {
                    continue;
                }
            } else if (dist2(pp, t.pos) > v.radius * v.radius) {
                continue;
            }
            if (v.kind == 254) {  // mine: one blast through the shared path, then gone
                detonate(-1);
                if (!weapons && hurt) hurt(t.slot, v.damage, DamageType::Bullet, pp);
                break;  // one blast per mine (`Mine_Update` dies with obj+254 |= 1)
            } else {  // hurt volume: damage per tick while inside
                if (!hurt) continue;
                hurt(t.slot, v.damage * 0.5f * dt_frames, DamageType::HurtVolume, pp);
            }
        }
    }
    // Pickups: walk-over grants with respawn.
    for (PickupObj& pk : pickups_) {
        if (pk.kind == 4 && pk.channel != 0 && channels_.on(pk.channel)) pk.taken = true;
        if (pk.taken) {
            if (pk.respawn_units != 0) {
                pk.respawn_in -= dt_frames;
                if (pk.respawn_in <= 0) pk.taken = false;
                else hides_.push_back(pk.placement);
            } else {
                hides_.push_back(pk.placement);
            }
            continue;
        }
        if (!weapons) continue;
        const auto pp = placement_pos(pk.placement);
        bool granted = false;
        for (const Toucher& t : touchers) {
            if (!t.is_player || t.slot < 0) continue;
            if (dist2(pp, t.pos) > 1.5f * 1.5f) continue;
            const int id = int(pk.arg0), rounds = int(pk.arg1);
            if (pk.kind <= 1) granted = collect_arms_pickup(*weapons, t.slot, pk.kind == 1, id, rounds);
            else if (pk.kind == 3) granted = weapons->give_armour(t.slot, 50.0f);
            else if (pk.kind == 4) granted = true;
            else if (pk.kind == 6) {
                granted = true;
                ++bond_pickups_;
                texts_.push_back({0x0200004a, 180, 1});
            }
            else granted = weapons->give_weapon(t.slot, id, rounds) || weapons->give_ammo(t.slot, id, rounds);
            if (granted) {
                if (pk.channel != 0) channels_.set(int(pk.channel), true);
                const auto sound = pk.kind == 6 ? 0x14cu : pk.sound;
                if (sound != 0 && sound != 0xFFFF) sounds_.push_back({sound, pp, false});
                pk.taken = pk.respawn_units != 0xFFFF;
                pk.respawn_in = float(pk.respawn_units) * 10.0f * FrameTiming::kReferenceHz;
            }
            break;
        }
        if (pk.kind == 6) {
            hides_.push_back(pk.placement);
            if (!pk.taken) {
                const float angle = float(tick_ % 180) * 0.03490659f;
                const float c = std::cos(angle), s = std::sin(angle);
                const Mat4 spin{c, 0, -s, 0, 0, 1, 0, 0, s, 0, c, 0, 0, 0, 0, 1};
                draws_.push_back({pk.placement, mul(level_.placements()[pk.placement].transform, spin)});
            }
        } else if (pk.taken) {
            hides_.push_back(pk.placement);
        }
    }
    // Rotors spin for the renderer.
    for (Rotor& r : rotors_) {
        r.angle += 0.1f * dt_frames;
        const Placement& p = level_.placements()[r.placement];
        const float c = std::cos(r.angle), s = std::sin(r.angle);
        Mat4 rot = identity();
        rot[0] = c;
        rot[2] = -s;
        rot[8] = s;
        rot[10] = c;
        DrawOverride dr;
        dr.placement = r.placement;
        dr.transform = mul(p.transform, rot);
        draws_.push_back(dr);
        hides_.push_back(r.placement);
    }
    // Snapshot channels for next tick's rising edges.
    for (std::size_t i = 0; i < prev_.size(); ++i) {
        const bool on = channels_.on(int(i));
        if (on && !prev_[i]) channel_activated_[i] = tick_;
        prev_[i] = on;
    }
}

}  // namespace nf

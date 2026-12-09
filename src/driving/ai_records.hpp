#pragma once

#include <string>
#include <vector>

#include "assets/anim.hpp"
#include "assets/carp_file.hpp"

namespace nf::driving {

// The AI records of a driving track (`AIEl`, `AICo`, `AISp`), decoded once so a mission host can act on the
// script's EActivateAIElement / EAICommand events without tables of its own. Layouts and the functions that
// read them are in docs/driving-vehicle-ai.md and docs/driving-riders.md. Indices are record numbers, the same
// numbers ScriptArg::index carries.

// One crew member of a vehicle element (32 bytes from AIEl +0x80).
struct AiCrew {
    int seat = 0;             // 3 window gunner, 4 sunroof, 14 single-seat sled rider, 15 rear gunner, 16 driver
    int model = 0, weapon = 0;   // character table index; weapon 1 = machine gun, 2 = bazooka
    int damage_modifier = 0;  // percent, signed (+0x0C)
    int accuracy = 0;         // percent (+0x10)
    float health = 0;         // +0x14
    int range_class = 0;      // +0x1C: 2 or 4 doubles the range, 3 or 5 triples it
};

struct AiElement {
    Vec3 position{}, forward{0, 0, 1};
    unsigned flags = 0;          // +0x40: 0x02 starts deactivated, 0x04 never sleeps, 0x08 an enemy (lock-on target)
    int difficulty_filter = 0;   // +0x42
    int kind = 0;                // +0x44: 0 soldier on foot, 1 vehicle
    float health = 0;            // +0x4C
    std::string model;           // vehicles: the model's name (+0x54)
    bool helicopter = false;     // +0x77
    std::vector<AiCrew> crew;    // vehicles
    int default_command = -1;    // +0xF8, an AICo index
    // A soldier on foot keeps other words where a vehicle keeps its name and crew (+0x58..+0x74).
    int soldier_kind = 0, character = 0, weapon = 0, damage_modifier = 0, accuracy = 0, entry = 0, range_class = 0;
};

struct AiCommand {
    Vec3 forward{0, 0, 1};   // the matrix's forward row, used when teleporting
    Vec3 target{};           // +0x40: where to go, or with attack 9 / 10 on a helicopter what to shoot at
    float min_distance = 0;  // +0x4C
    float height = 0;        // +0x58, helicopters
    float speed_scaler = 1, speed_limit = 0;   // +0x5C, +0x60
    float rate_of_fire = -1; // +0x64: seconds between shots, below zero = no shooting
    float count = 0;         // +0x68: ram frequency for cars; for a helicopter the number of rockets (0 = no limit)
    float lead_scaler = 0, start_speed = 0, start_spin = 0;   // +0x6C, +0x70, +0x74
    int target_mode = 0;     // +0x78: 0 the player's vehicle, 1 the position
    int navigate = 0;        // +0x79: 0 leave as is, 4 road route, 5 spline, 1 / 2 go to the position
    int attack = 0;          // +0x7A: 0 leave as is
    bool teleport = false, no_avoidance = false, glue = false;   // +0x7B, +0x7C, +0x7D
    int junction_exit = -1;  // +0x7E
    int route = 0;           // +0x7F: tagged route id
    int spline = -1;         // +0x80: an AISp index, for navigate 5
    bool guns = false, rockets = false, missiles = false;   // +0x87 or +0x92, +0x90, +0x91
    int accuracy = 0, damage = 0;   // +0x93, +0x94 (percent, signed)
};

struct AiRecords {
    std::vector<AiElement> elements;
    std::vector<AiCommand> commands;
    std::vector<std::string> splines;   // names, e.g. "path_HeliPath"

    static AiRecords load(const CarpFile& track);
    const AiElement* element(int index) const {
        return index >= 0 && std::size_t(index) < elements.size() ? &elements[std::size_t(index)] : nullptr;
    }
    const AiCommand* command(int index) const {
        return index >= 0 && std::size_t(index) < commands.size() ? &commands[std::size_t(index)] : nullptr;
    }
    int spline_index(std::string_view name) const;
};

}  // namespace nf::driving

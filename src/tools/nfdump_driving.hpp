#pragma once

#include <cstddef>
#include <filesystem>
#include <string>

namespace nf {

// Reads every member of every DRIVING/*.VIV mission archive (BIGF + RefPack), loads each `.crp` (CARP
// directory + embedded ELF object), builds the world mesh and collision of every track, decodes the vehicle
// models and parses the camera/attribute text files. Prints a per-archive summary and returns the number of
// failures (0 = everything decoded). Skipped with a note when the gamedir has no DRIVING directory.
std::size_t validate_driving(const std::filesystem::path& gamedir);

// Prints a driving mission's script as stored in its track file: every trigger, rule and event list, with
// event ids resolved to class names (driving/event_names.hpp) and `sr` references resolved to their names.
// `level` is a command-line level name (alps, paris, ...). Returns 0 on success.
int dump_driving_script(const std::filesystem::path& gamedir, const std::string& level);

// Runs a mission's script with no game attached: starts the mission, fires trigger `trigger`, then ticks
// the runtime at 60 Hz for `seconds`, printing every event handed to the host with the time and stage. AI
// elements are reported alive and no other trigger fires, so only the timer-driven part of the script plays.
int run_driving_script(const std::filesystem::path& gamedir, const std::string& level, int trigger, float seconds);

// Prints a vehicle model's parts with their bounds, the bound body's bounds, the bind table and the seat
// markers of its attribute file. `car` is the model's file stem (supersnow, small_snowmobile, ...).
int dump_driving_vehicle(const std::filesystem::path& gamedir, const std::string& level, const std::string& car);

// Prints a driving track's AI records as decoded by driving/ai_records: splines, elements and commands.
int dump_driving_ai(const std::filesystem::path& gamedir, const std::string& level);

}  // namespace nf

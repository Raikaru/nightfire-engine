#pragma once

#include <string_view>
#include <span>

namespace nf::driving {

enum class DrivingCheckpoint {
    Garage, Forest, Gate, Bridge, Chalet, Pursuit, LowerForest,
    VanquishStart, Village, Market, BridgeJump, IceLake, Airstrip,
    ParisHelicopter, ParisChase, ParisRoadblock, ParisQuays, ParisFinalPursuit,
    DescentMineExit, DescentChase, DescentDocks,
};

struct DrivingCheckpointOption {
    DrivingCheckpoint checkpoint;
    std::string_view key;
    std::string_view label;
};

inline constexpr DrivingCheckpointOption kAlpineCheckpoints[] = {
    {DrivingCheckpoint::Garage, "garage", "Garage"},
    {DrivingCheckpoint::Forest, "forest", "Forest chase"},
    {DrivingCheckpoint::Gate, "gate", "Castle gate"},
    {DrivingCheckpoint::Bridge, "bridge", "Bridge approach"},
    {DrivingCheckpoint::Chalet, "chalet", "Chalet approach"},
    {DrivingCheckpoint::Pursuit, "pursuit", "Chase after the chalet"},
    {DrivingCheckpoint::LowerForest, "lower-forest", "Lower forest bend"},
};

inline constexpr DrivingCheckpointOption kVanquishCheckpoints[] = {
    {DrivingCheckpoint::VanquishStart, "start", "Mountain pass"},
    {DrivingCheckpoint::Village, "village", "Village approach"},
    {DrivingCheckpoint::Market, "market", "Market approach"},
    {DrivingCheckpoint::BridgeJump, "bridge-jump", "Bridge jump"},
    {DrivingCheckpoint::IceLake, "ice-lake", "Frozen lake"},
    {DrivingCheckpoint::Airstrip, "airstrip", "Airstrip approach"},
};

inline constexpr DrivingCheckpointOption kParisCheckpoints[] = {
    {DrivingCheckpoint::ParisHelicopter, "helicopter", "Helicopter tutorial"},
    {DrivingCheckpoint::ParisChase, "chase", "Aston Martin chase"},
    {DrivingCheckpoint::ParisRoadblock, "roadblock", "Bridge roadblock"},
    {DrivingCheckpoint::ParisQuays, "quays", "Seine quays"},
    {DrivingCheckpoint::ParisFinalPursuit, "final-pursuit", "Final pursuit"},
};

inline std::span<const DrivingCheckpointOption> driving_checkpoints(std::string_view level) {
    if (level == "paris") return kParisCheckpoints;
    if (level == "alps") return kAlpineCheckpoints;
    if (level == "alps2") return kVanquishCheckpoints;
    if (level == "underwater") {
        static constexpr DrivingCheckpointOption descent[] = {
            {DrivingCheckpoint::DescentMineExit, "mine-exit", "Mine tunnel exit"},
            {DrivingCheckpoint::DescentChase, "sub-chase", "Submarine chase"},
            {DrivingCheckpoint::DescentDocks, "docks", "Submarine docks"},
        };
        return descent;
    }
    return {};
}

}  // namespace nf::driving

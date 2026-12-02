#pragma once

#include <string_view>
#include <vector>

#include "assets/anim.hpp"
#include "assets/carp_file.hpp"

namespace nf::driving {

// An authored CARP scene track, sampled in the timing units of its event.
struct ScenePath {
    struct PositionKey { float frame; Vec3 value; };
    struct RotationKey { float frame; Quat value; };
    std::vector<PositionKey> positions;
    std::vector<RotationKey> rotations;

    static ScenePath load(const CarpFile& carp, std::string_view name);
    Mat4 pose(float frame) const;
    Mat4 relative_pose(float frame) const;
    float end_frame() const { return positions.back().frame; }
};

}  // namespace nf::driving

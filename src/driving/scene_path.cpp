#include "driving/scene_path.hpp"

#include <algorithm>
#include <cmath>
#include <string>

namespace nf::driving {
namespace {

// Preserve the independent position and rotation channels, which have different key spacing.
template<class Key, class Blend>
auto sample_keys(const std::vector<Key>& keys, float frame, Blend blend) {
    const auto next = std::ranges::upper_bound(keys, frame, {}, &Key::frame);
    if (next == keys.begin()) return next->value;
    const auto& previous = *(next - 1);
    if (next == keys.end()) return previous.value;
    return blend(previous.value, next->value, (frame - previous.frame) / (next->frame - previous.frame));
}

}  // namespace

ScenePath ScenePath::load(const CarpFile& carp, std::string_view name) {
    for (const CarpEntry* entry : carp.find("pt")) {
        const Bytes bytes = carp.payload(*entry);
        if (bytes.size() < 0x70 || load_cstr(bytes, 0x18) != name) continue;
        ScenePath path;
        auto read = [&](auto& keys, std::size_t time_field, std::size_t value_field, auto decode) {
            const auto time = nf::load<std::uint32_t>(bytes, time_field);
            const auto value = nf::load<std::uint32_t>(bytes, value_field);
            const auto count = nf::load<std::uint32_t>(bytes, value_field + 4);
            if (!count || time > bytes.size() || value > bytes.size() ||
                count > (bytes.size() - time) / 4 || count > (bytes.size() - value) / 16) return false;
            keys.reserve(count);
            for (std::uint32_t i = 0; i < count; ++i)
                keys.push_back({nf::load<float>(bytes, time + 4 * i), decode(value + 16 * i)});
            return std::ranges::all_of(keys, [](const auto& key) { return std::isfinite(key.frame); }) &&
                   std::ranges::is_sorted(keys, {}, [](const auto& key) { return key.frame; });
        };
        const bool positions = read(path.positions, 0x58, 0x5c, [&](std::size_t i) {
            return Vec3{nf::load<float>(bytes, i), nf::load<float>(bytes, i + 4), nf::load<float>(bytes, i + 8)};
        });
        const bool rotations = read(path.rotations, 0x44, 0x48, [&](std::size_t i) {
            return nf::Quat{nf::load<float>(bytes, i), nf::load<float>(bytes, i + 4),
                        nf::load<float>(bytes, i + 8), nf::load<float>(bytes, i + 12)};
        });
        if (positions && rotations) return path;
        break;
    }
    throw FormatError("Driving scene path is missing or invalid: " + std::string(name));
}

Mat4 ScenePath::pose(float frame) const {
    const Vec3 position = sample_keys(positions, frame, [](Vec3 a, Vec3 b, float t) { return a + (b - a) * t; });
    return quat_trans_to_mat(sample_keys(rotations, frame, slerp), position);
}

Mat4 ScenePath::relative_pose(float frame) const {
    const Mat4 bind = pose(positions.front().frame);
    Mat4 inverse = identity();
    for (int column = 0; column < 3; ++column) {
        for (int row = 0; row < 3; ++row)
            inverse[4 * column + row] = bind[4 * row + column];
        inverse[12 + column] = -(bind[4 * column] * bind[12] + bind[4 * column + 1] * bind[13] +
                                  bind[4 * column + 2] * bind[14]);
    }
    return mul(pose(frame), inverse);
}

}  // namespace nf::driving

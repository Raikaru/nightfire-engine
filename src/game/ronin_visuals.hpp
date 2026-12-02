#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

#include "assets/level.hpp"
#include "core/math.hpp"

namespace nf {

class CharacterBank;
struct CutsceneBin;

// The two authored Ronin scripts animate the case and the linked gun assembly.
class RoninVisuals {
public:
    RoninVisuals(const Level& level, const CharacterBank& bank);

    bool ready() const { return pickup_.has_value() && muzzle_track_.has_value() && tracks_.size() == kTrackCount; }
    // Openness runs from the folded pickup at zero to the deployed midpoint at one.
    // Positive yaw turns toward local +X and positive pitch raises the muzzle.
    void append(std::vector<Placement>& out, const Mat4& base, float openness, float yaw, float pitch,
                bool muzzle_flash = false, bool closing = false) const;
    Vec3 muzzle(const Mat4& base, float yaw, float pitch) const;

private:
    static constexpr std::size_t kTrackCount = 6;

    struct Key {
        Vec3 position;
        std::array<float, 4> rotation;
        float time;
    };

    struct Track {
        Placement placement;
        std::vector<Key> keys;
        int parent = -1;
        std::uint32_t model_hash = 0;

        Mat4 sample(float time) const;
    };

    bool add_tracks(const Level& level, const CharacterBank& bank, const CutsceneBin& bin);

    std::vector<Track> tracks_;
    std::optional<Placement> pickup_;
    std::optional<std::size_t> muzzle_track_;
};

}  // namespace nf

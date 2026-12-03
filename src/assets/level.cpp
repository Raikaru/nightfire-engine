#include "assets/level.hpp"

namespace nf {

std::vector<std::uint8_t> read_level_bin(GameFiles& files, std::string& name) {
    for (const auto& f : files.files()) {
        if (!f.name.ends_with(".bin") || (!name.empty() && f.name != name)) continue;
        auto bin = files.read(f);
        if (parse_bin_archive(Bytes(bin)).empty()) continue;
        name = f.name;
        return bin;
    }
    return {};
}

std::array<float, 16> instance_transform(const StaticInstance& s) {
    if (s.flags == kClassWire) {
        // Wire_Create negates roll and passes a null quaternion. Rebuild the
        // control matrix with View_RotTransMatrix so its X axis follows the wire.
        const float cx = std::cos(s.euler[0]), sx = std::sin(s.euler[0]);
        const float cy = std::cos(s.euler[1]), sy = std::sin(s.euler[1]);
        const float cz = std::cos(-s.euler[2]), sz = std::sin(-s.euler[2]);
        return {cy * cz, sz, -sy * cz, 0,
                sx * sy - cx * cy * sz, cx * cz, sx * cy + cx * sy * sz, 0,
                cx * sy + sx * cy * sz, -sx * cz, cx * cy - sx * sy * sz, 0,
                s.position[0], s.position[1], s.position[2], 1};
    }
    auto [x, y, z, w] = s.quat;
    // Rotation from unit quaternion, then scale columns, then translate.
    std::array<float, 9> r = {
        1 - 2 * (y * y + z * z), 2 * (x * y + z * w),     2 * (x * z - y * w),
        2 * (x * y - z * w),     1 - 2 * (x * x + z * z), 2 * (y * z + x * w),
        2 * (x * z + y * w),     2 * (y * z - x * w),     1 - 2 * (x * x + y * y),
    };
    std::array<float, 16> m{};
    for (int c = 0; c < 3; ++c)
        for (int row = 0; row < 3; ++row) m[c * 4 + row] = r[c * 3 + row] * s.scale[c];
    m[12] = s.position[0];
    m[13] = s.position[1];
    m[14] = s.position[2];
    m[15] = 1;
    return m;
}

Level::Level(std::vector<std::uint8_t> bin) : bin_(std::move(bin)) {
    std::unordered_map<std::int32_t, std::pair<std::size_t, std::size_t>> by_hash;
    for (auto& entry : parse_bin_archive(Bytes(bin_))) {
        if (entry.type == EntryType::Script) scripts_.try_emplace(entry.hash, entry.data);
        if (!is_map_chunk_file(entry.type)) continue;
        std::size_t index = chunks_.size();
        if (entry.type == EntryType::Map) {
            if (map_ != SIZE_MAX) throw FormatError("level .bin has more than one Map entry");
            map_ = index;
        }
        chunks_.push_back({entry, parse_map_chunk(entry.data)});
        const auto& models = chunks_.back().chunk.models;
        for (std::size_t m = 0; m < models.size(); ++m)
            if (models[m].hash != -1) by_hash.emplace(models[m].hash, std::pair{index, m});
    }
    if (map_ == SIZE_MAX) return;

    const auto& statics = chunks_[map_].chunk.statics;
    for (std::size_t instance = 0; instance < statics.size(); ++instance) {
        const StaticInstance& s = statics[instance];
        std::pair<std::size_t, std::size_t> target;
        if (s.hash == -1) {
            if (s.model_index >= chunks_[map_].chunk.models.size()) {
                ++unresolved_;
                continue;
            }
            target = {map_, s.model_index};
        } else if (auto it = by_hash.find(s.hash); it != by_hash.end()) {
            target = it->second;
        } else {
            ++unresolved_;
            continue;
        }
        const auto& chunk = chunks_[target.first];
        const auto& model = chunk.chunk.models[target.second];
        if (chunk.entry.hash == 0x0100016f && s.flags == 0x8019 && model.name.starts_with("Gantry_")) {
            // Omega's gantry cels store the inverse of the editor rotation.
            // Use the same corrected pose for the deck mesh and its collision.
            auto gantry = s;
            for (std::size_t axis = 0; axis < 3; ++axis) gantry.quat[axis] = -gantry.quat[axis];
            placements_.push_back({target.first, target.second, instance, instance_transform(gantry)});
        } else {
            placements_.push_back({target.first, target.second, instance, instance_transform(s)});
        }
    }
}

Bytes Level::script(std::uint32_t hash) const {
    const auto found = scripts_.find(hash);
    return found == scripts_.end() ? Bytes{} : found->second;
}

const GfxMesh& Level::mesh(std::size_t chunk, std::size_t model) {
    auto key = (std::uint64_t(chunk) << 32) | model;
    auto& slot = meshes_[key];
    if (!slot) slot = std::make_unique<GfxMesh>(decode_ps2_gfx(chunks_.at(chunk).chunk.models.at(model).gfx));
    return *slot;
}

}  // namespace nf

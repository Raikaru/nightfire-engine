#pragma once

#include <array>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "assets/big_archive.hpp"
#include "assets/carp_file.hpp"
#include "assets/ssh_texture.hpp"
#include "driving/attributes.hpp"
#include "driving/track_model.hpp"

namespace nf::driving {

// The driving missions on the disc: one BIGF archive each (`DRIVING/<viv>.VIV`) holding the track
// `.crp`/`.ssh`, the vehicles used by the mission and the tuning text files.
struct LevelDesc {
    std::string_view name;    // command-line name
    std::string_view viv;     // archive name without extension
    std::string_view track;   // `data\track\<track>.crp`
    std::string_view player_car;  // default Bond vehicle (car, sub or ultralight; see DriveSession::kind)
};
const std::vector<LevelDesc>& driving_levels();
const LevelDesc* find_level(std::string_view name);   // by name or archive name, case-insensitive

struct WaterLighting {
    // U/V frequency in cycles per metre, followed by U/V scroll per second.
    std::array<std::array<float, 4>, 2> layers{};
    float sun_yaw = 0;
};

struct DescentSensorGrid {
    std::size_t lasers, power_box; // Map instance indices
    int crossing, power_hit;     // Linked mission event indices
};
inline constexpr std::array<DescentSensorGrid, 2> kDescentSensorGrids{{
    {1934, 1883, 54, 65},
    {1857, 1884, 144, 203},
}};
struct DescentGate {
    std::array<std::size_t, 2> leaves;
    std::array<std::string_view, 2> paths;
    int trigger;
    int exit_trigger = -1;
};
inline constexpr std::array<DescentGate, 6> kDescentGates{{
    {{1922, 1927}, {"path_(uw_metal_doorLeft)04", "path_(uw_metal_doorRight)04"}, 35},
    {{1923, 1928}, {"path_(uw_metal_doorLeft)", "path_(uw_metal_doorRight)"}, 200},
    {{1924, 1929}, {"path_(uw_metal_doorLeft)01", "path_(uw_metal_doorRight)01"}, 158, 160},
    {{1925, 1930}, {"path_(uw_metal_doorLeft)02", "path_(uw_metal_doorRight)02"}, 159, 162},
    {{1926, 1931}, {"path_(uw_metal_doorLeft)03", "path_(uw_metal_doorRight)03"}, 163, 164},
    {{1932, 1933}, {"path_(uw_metaldoor2_Left)", "path_(uw_metaldoor2_Right)"}, 202, 45},
}};
struct DescentWreckPart {
    std::size_t instance;
    std::string_view path;
};
inline constexpr std::array<DescentWreckPart, 3> kDescentWreckParts{{
    {1919, "path_(sb_innerengine)"},
    {1920, "path_(sb_outerengine)"},
    {1921, "path_(sb_wing)"},
}};
inline constexpr std::size_t kDescentSiloChargeCount = 6;
inline constexpr std::array<std::size_t, 9> kDescentCharges{430, 429, 428, 433, 432, 431, 425, 426, 427};
inline constexpr std::array<std::size_t, 5> kIslandGates{701, 702, 704, 703, 705};
inline constexpr std::size_t kIslandCompoundGate = kIslandGates.front();
inline constexpr std::array<std::size_t, 4> kIslandCanyonMeshes{698, 699, 700, 611};
inline constexpr std::array<std::size_t, 10> kIslandFlightProps{1055, 1058, 1052, 1057, 1088, 1053, 1089, 1090, 1056, 1054};
inline constexpr std::array<std::size_t, 3> kIslandHarborProps{28, 254, 58};


class DrivingLevel {
public:
    // `gamedir` is the extraction directory holding DRIVING/*.VIV.
    DrivingLevel(const std::filesystem::path& gamedir, const LevelDesc& desc, std::span<DetachedTrackMesh> detached = {});

    const LevelDesc& desc() const { return desc_; }
    bool snow_track() const { return desc_.viv == "MIS3" || desc_.viv == "MIS4"; }
    std::span<const std::size_t> inactive_track_instances() const;
    std::span<const std::size_t> inactive_collision_instances() const;
    const CarpFile& carp() const { return *carp_; }
    const ElfImage& elf() const { return elf_; }
    const SceneMesh& track() const { return track_; }
    const TrackRenderExtras& render_extras() const { return render_extras_; }
    const SceneMesh& island_compound_gate() const { return island_meshes_.front().mesh; }
    const SceneMesh& island_gate(std::size_t i) const { return island_meshes_[i].mesh; }
    const SceneMesh& island_sentinel(std::size_t tower = 0) const { return island_meshes_[kIslandGates.size() + tower].mesh; }
    const SceneMesh& island_canyon_mesh(std::size_t piece) const {
        return island_meshes_[kIslandGates.size() + kIslandSentinelCount + piece].mesh;
    }
    std::span<const DetachedTrackMesh> descent_grid_meshes() const {
        return std::span(descent_meshes_).first(2 * kDescentSensorGrids.size());
    }
    std::span<const DetachedTrackMesh> descent_gate_meshes() const {
        return std::span(descent_meshes_).subspan(descent_grid_meshes().size(), 2 * kDescentGates.size());
    }
    std::span<const DetachedTrackMesh> descent_charge_meshes() const {
        return std::span(descent_meshes_).last(kDescentCharges.size());
    }
    std::span<const DetachedTrackMesh> descent_wreck_meshes() const {
        return std::span(descent_meshes_).subspan(2 * (kDescentSensorGrids.size() + kDescentGates.size()),
                                                  kDescentWreckParts.size());
    }
    std::span<const DetachedTrackMesh> island_finale_meshes() const { return island_finale_meshes_; }
    // `.ssh` files of the track, in `sn` slot order, then the shared render libraries.
    const std::vector<SshFile>& shapes() const { return shapes_; }
    // Render tuning (`data\tuning\Render\Fog/<track>.tun`, `Lighting/<track>.tun`):
    // linear-fog colour (0..1 RGB) and range in metres, plus the sky ambient light
    // (AmbientSky{World}, 0..1 RGB) used as the global diffuse tint. Missing files keep
    // the historical defaults (grey 400..1500 m, unscaled light).
    const Vec3& fog_colour() const { return fog_colour_; }
    float fog_start() const { return fog_start_; }
    float fog_end() const { return fog_end_; }
    const Vec3& ambient() const { return ambient_; }
    const Vec3& key_light_direction() const { return key_light_direction_; }
    const Vec3& key_light_colour() const { return key_light_colour_; }
    const std::optional<WaterLighting>& water_lighting() const { return water_lighting_; }
    const Vec3& character_ambient() const { return character_ambient_; }
    const Vec3& character_ground() const { return character_ground_; }
    const std::array<Vec3, 2>& character_light_directions() const { return character_light_directions_; }
    const std::array<Vec3, 2>& character_light_colours() const { return character_light_colours_; }

    BigArchive& archive() { return archive_; }
    bool has_file(std::string_view path) const { return archive_.find(path) != nullptr; }
    // Text or binary member of the archive (RefPack decompressed). Throws FormatError if absent.
    std::vector<std::uint8_t> read_file(std::string_view path);
    std::string read_text(std::string_view path);
    // Effective attributes of a vehicle: `default.atr` overlaid with `<car>.atr`.
    Attributes vehicle_attributes(std::string_view car);
    // The three physics tuning files merged (`Rigid`, `Physical`, `Friction` `default.tun`).
    Attributes physics_tuning();

private:
    LevelDesc desc_;
    BigArchive archive_;
    std::vector<std::uint8_t> crp_;
    std::unique_ptr<CarpFile> carp_;
    std::vector<DetachedTrackMesh> island_finale_meshes_;
    ElfImage elf_;
    SceneMesh track_;
    std::array<DetachedTrackMesh, kIslandGates.size() + kIslandSentinelCount + kIslandCanyonMeshes.size()> island_meshes_{};
    TrackRenderExtras render_extras_;
    std::array<DetachedTrackMesh, 2 * (kDescentSensorGrids.size() + kDescentGates.size()) +
                                     kDescentWreckParts.size() + kDescentCharges.size()>
        descent_meshes_{};
    std::vector<SshFile> shapes_;
    Vec3 fog_colour_{0.6f, 0.65f, 0.7f};
    float fog_start_ = 400.0f, fog_end_ = 1500.0f;
    Vec3 ambient_{1.0f, 1.0f, 1.0f};
    Vec3 key_light_direction_{0, 1, 0};
    Vec3 key_light_colour_{};
    std::optional<WaterLighting> water_lighting_;
    Vec3 character_ambient_{1.0f, 1.0f, 1.0f};
    Vec3 character_ground_{1.0f, 1.0f, 1.0f};
    std::array<Vec3, 2> character_light_directions_{};
    std::array<Vec3, 2> character_light_colours_{};
};

}  // namespace nf::driving

#include "driving/driving_level.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <numbers>

namespace nf::driving {
namespace {

SceneMesh paris_skydome() {
    constexpr int rings = 12, sectors = 48;
    constexpr float pi = std::numbers::pi_v<float>;
    SceneMesh mesh;
    auto& batch = mesh.batches.emplace_back();
    batch.shape = "sky1";
    batch.fogged = false;
    for (int r = 0; r <= rings; ++r) {
        const float elevation = -0.13f + (0.5f * pi + 0.13f) * float(r) / rings;
        const float radius = std::cos(elevation);
        for (int s = 0; s <= sectors; ++s) {
            const float angle = 2.0f * pi * float(s) / sectors;
            const float x = radius * std::cos(angle), z = radius * std::sin(angle);
            batch.vertices.push_back({{1800.0f * x, 780.0f * std::sin(elevation), 1800.0f * z},
                                      {0.5f + 0.49f * x, 0.5f + 0.49f * z}, 0xFF7C6E80});
        }
    }
    for (unsigned r = 0; r < rings; ++r)
        for (unsigned s = 0; s < sectors; ++s) {
            const unsigned a = r * (sectors + 1) + s, b = a + sectors + 1;
            batch.indices.insert(batch.indices.end(), {a, a + 1, b, b, a + 1, b + 1});
        }
    return mesh;
}

} // namespace

const std::vector<LevelDesc>& driving_levels() {
    // Mission archives; names follow the track data (Paris prelude, Alps chase, ...).
    // Default cars are the Bond-driven vehicles (MSet name + AIC_BOND_POS/IS_* markers;
    // underwater/flying missions need their sub/flight dynamics, see DriveSession::kind).
    static const std::vector<LevelDesc> levels = {
        {"paris", "MIS01", "paris_mis01", "vanquish"},
        {"alps", "MIS3", "snow1a_mis3", "supersnow"},
        {"alps2", "MIS4", "snow2a_mis4", "vanquishalps"},
        {"underwater", "MIS11", "uw_mis11", "vanquishsub"},
        {"jungle1", "MIS13A", "junglea_mis13a", "jungle_truck"},
        {"jungle2", "MIS13B", "jungleb_mis13b", "ultralight"},
        {"jungle3", "MIS13C", "junglec_mis13c", "fodbase"},
        {"race", "RACE", "snow2a_race", "cobra_player"},
    };
    return levels;
}

const LevelDesc* find_level(std::string_view name) {
    auto lower = [](std::string_view s) {
        std::string r(s);
        for (char& c : r) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return r;
    };
    const std::string key = lower(name);
    for (const LevelDesc& d : driving_levels())
        if (lower(d.name) == key || lower(d.viv) == key || lower(d.track) == key) return &d;
    return nullptr;
}

std::span<const std::size_t> DrivingLevel::inactive_track_instances() const {
    // These avalanche set pieces are activated by the original mission script.
    // At the opening checkpoint, they would otherwise block the road.
    static constexpr std::size_t vanquished_avalanche[] = {861, 862, 863};
    if (desc_.viv == "MIS4") return vanquished_avalanche;
    return {};
}

std::span<const std::size_t> DrivingLevel::inactive_collision_instances() const {
    // The laser planes use mission triggers for hull contact; torpedoes
    // traverse the opening and the hull can pass once the grid is disabled.
    static constexpr std::size_t underwater_laser_planes[] = {
        kDescentSensorGrids[0].lasers, kDescentSensorGrids[1].lasers,
    };
    if (desc_.viv == "MIS11") return underwater_laser_planes;
    return inactive_track_instances();
}

DrivingLevel::DrivingLevel(const std::filesystem::path& gamedir, const LevelDesc& desc, std::span<DetachedTrackMesh> detached)
    : desc_(desc), archive_(gamedir / "DRIVING" / (std::string(desc.viv) + ".VIV")) {
    const std::string crp_path = "data\\track\\" + std::string(desc.track) + ".crp";
    crp_ = read_file(crp_path);
    carp_ = std::make_unique<CarpFile>(crp_);
    elf_ = carp_->load_elf();
    const bool paris = desc.viv == "MIS01";
    const bool underwater = desc.viv == "MIS11";
    const bool island_truck = desc.viv == "MIS13A";
    const bool island_flight = desc.viv == "MIS13B";
    const bool island_harbor = desc.viv == "MIS13C";
    const bool island = island_truck || island_flight || island_harbor;
    if (underwater) {
        for (std::size_t i = 0; i < kDescentSensorGrids.size(); ++i) {
            descent_meshes_[i * 2].instance = kDescentSensorGrids[i].lasers;
            descent_meshes_[i * 2 + 1].instance = kDescentSensorGrids[i].power_box;
        }
        for (std::size_t i = 0; i < kDescentGates.size(); ++i)
            for (std::size_t leaf = 0; leaf < 2; ++leaf)
                descent_meshes_[2 * (kDescentSensorGrids.size() + i) + leaf].instance = kDescentGates[i].leaves[leaf];
        for (std::size_t i = 0; i < kDescentWreckParts.size(); ++i)
            descent_meshes_[2 * (kDescentSensorGrids.size() + kDescentGates.size()) + i].instance =
                kDescentWreckParts[i].instance;
        for (std::size_t i = 0; i < kDescentCharges.size(); ++i)
            descent_meshes_[descent_meshes_.size() - kDescentCharges.size() + i].instance = kDescentCharges[i];
        detached = descent_meshes_;
    } else if (island_truck) {
        for (std::size_t i = 0; i < kIslandGates.size(); ++i)
            island_meshes_[i].instance = kIslandGates[i];
        for (std::size_t i = 0; i < kIslandSentinelCount; ++i)
            island_meshes_[kIslandGates.size() + i].instance = kIslandFirstSentinel + i;
        for (std::size_t i = 0; i < kIslandCanyonMeshes.size(); ++i)
            island_meshes_[kIslandGates.size() + kIslandSentinelCount + i].instance = kIslandCanyonMeshes[i];
        detached = island_meshes_;
    } else if (island_flight || island_harbor) {
        const std::span<const std::size_t> instances = island_flight
            ? std::span<const std::size_t>(kIslandFlightProps) : std::span<const std::size_t>(kIslandHarborProps);
        for (const auto instance : instances) island_finale_meshes_.push_back({instance, {}});
        detached = island_finale_meshes_;
    }
    const auto draw_lists = underwater || island ? TrackDrawLists::HybridDescriptors
        : desc.viv == "MIS4" || paris ? TrackDrawLists::LinkedDescriptors : TrackDrawLists::PrimitiveNames;
    track_ = build_track_scene(*carp_, elf_, detached, snow_track() || paris || underwater || island ? &render_extras_ : nullptr,
                               draw_lists, inactive_track_instances());
    // The Paris sky placements point at the original sky effects. Fall back to
    // a camera-centered dome sampling the disc's circular sky texture.
    if (paris && render_extras_.sky.batches.empty()) render_extras_.sky = paris_skydome();

    // `sn` records name the shape libraries of the object (sub_1A9600), slot order = TEX<slot>.
    std::vector<std::pair<int, std::string>> sn;
    for (const CarpEntry& e : carp_->entries())
        if (e.tag == "sn" && !e.is_head) sn.emplace_back(e.index, std::string(load_cstr(carp_->payload(e, e.size ? e.size : 0x10), 0)));
    auto add = [&](const std::string& path) {
        if (has_file(path)) shapes_.push_back(parse_ssh(read_file(path)));
    };
    std::sort(sn.begin(), sn.end());
    for (const auto& [slot, name] : sn) add("data\\track\\" + name);
    add("data\\render\\common.ssh");
    add("data\\render\\ext.ssh");

    // Render tuning (see docs/driving.md "Fog and lighting"): linear fog
    // (`data\tuning\Render\Fog\<track>.tun`: fogSTART/fogEND in metres,
    // FogColour as four values A,R,G,B; the snow tracks pack R with A into
    // channel 1 (e.g. -13488856 = 0xFF322D28, with red in the low byte)
    // and the sky ambient light
    // (`Lighting\<track>.tun`: AmbientSky{World} 0..1 RGB).
    const std::string fog_path = "data\\tuning\\Render\\Fog\\" + std::string(desc.track) + ".tun";
    if (has_file(fog_path)) {
        const Attributes fog = Attributes::parse_flat(read_text(fog_path));
        fog_start_ = fog.get_float("fogstart", fog_start_);
        fog_end_ = fog.get_float("fogend", fog_end_);
        const std::string colour = fog.get_string("fogcolour", "");
        if (!colour.empty()) {
            long channel[4] = {255, 255, 255, 255};
            const char* p = colour.c_str();
            for (int i = 0; i < 4 && *p; ++i) {
                char* end = nullptr;
                channel[i] = std::strtol(p, &end, 10);
                p = *end == ',' ? end + 1 : end;
            }
            // In the packed snow-track form, the next two text channels agree
            // with the green and blue bytes of the RGBA word.
            if (channel[1] < 0 || channel[1] > 255) {
                const unsigned long packed = static_cast<unsigned long>(channel[1]) & 0xFFFFFFFFul;
                fog_colour_ = {float(packed & 0xFF) * (1.0f / 255.0f),
                               float((packed >> 8) & 0xFF) * (1.0f / 255.0f),
                               float((packed >> 16) & 0xFF) * (1.0f / 255.0f)};
            } else {
                for (int i = 0; i < 3; ++i)
                    fog_colour_[i] = float(channel[i + 1] & 0xFF) * (1.0f / 255.0f);
            }
        }
    }
    const std::string light_path = "data\\tuning\\Render\\Lighting\\" + std::string(desc.track) + ".tun";
    if (has_file(light_path)) {
        const Attributes light = Attributes::parse_flat(read_text(light_path));
        const std::array<float, 4> sky = light.get_vec4("ambientsky{world}", {1, 1, 1, 0});
        ambient_ = {sky[0], sky[1], sky[2]};
        const auto colour = [&](const std::string& key, const std::array<float, 4>& fallback = {}) {
            const auto value = light.get_vec4(key, fallback);
            return Vec3{value[0], value[1], value[2]};
        };
        const auto direction = [&](const std::string& key, const std::string& group) {
            constexpr float to_rad = std::numbers::pi_v<float> / 180.0f;
            const float yaw = light.get_float(key + "angley" + group, 0) * to_rad;
            const float pitch = light.get_float(key + "anglex" + group, -90) * to_rad;
            return Vec3{-std::sin(yaw) * std::cos(pitch), -std::sin(pitch), -std::cos(yaw) * std::cos(pitch)};
        };
        if (snow_track() || paris || underwater || island_truck) {
            key_light_direction_ = direction("light1", "{world}");
            key_light_colour_ = colour("light1{world}") *
                (underwater || island_truck ? 1.0f : paris ? 0.12f : 0.25f);
        }
        if (paris) {
            character_ambient_ = colour("ambientsky{character}", {0.20f, 0.22f, 0.18f, 0});
            character_ground_ = colour("ambientground{character}", {0.30f, 0.36f, 0.42f, 0});
            for (std::size_t i = 0; i < character_light_colours_.size(); ++i) {
                const std::string key = "light" + std::to_string(i + 1);
                character_light_directions_[i] = direction(key, "{character}");
                character_light_colours_[i] = colour(key + "{character}");
            }
        }
    }
    const std::string fx_path = "data\\tuning\\Render\\FX\\" + std::string(desc.track) + ".tun";
    if (underwater && has_file(fx_path)) {
        const Attributes fx = Attributes::parse_flat(read_text(fx_path));
        auto& water = water_lighting_.emplace();
        for (std::size_t i = 0; i < water.layers.size(); ++i) {
            const std::string layer = "{" + std::to_string(i * 2) + "}";
            water.layers[i] = {fx.get_float("waterscalex" + layer, 0.02f),
                               fx.get_float("waterscaley" + layer, 0.02f),
                               fx.get_float("waterscrollu" + layer, 0) * 30.0f,
                               fx.get_float("waterscrollv" + layer, 0) * 30.0f};
        }
        water.sun_yaw = fx.get_float("watersundir", 0) * (std::numbers::pi_v<float> / 180.0f);
    }
    constexpr std::string_view glare_path = "data\\tuning\\Render\\Glare\\default.tun";
    if ((paris || island_truck) && has_file(glare_path)) {
        const Attributes glare = Attributes::parse_flat(read_text(glare_path));
        const auto glare_colour = [&](const std::string& key, const Vec3& fallback) {
            const auto c = glare.get_vec4(key, {255, fallback[0] * 255.0f, fallback[1] * 255.0f, fallback[2] * 255.0f});
            return Vec3{c[1], c[2], c[3]} * (c[0] / (255.0f * 255.0f));
        };
        for (TrackLamp& lamp : render_extras_.street_lamps) {
            const std::string suffix = "{" + std::to_string(lamp.glare) + "}";
            lamp.halo_colour = glare_colour("halocol" + suffix, lamp.halo_colour);
            lamp.spike_colour = glare_colour("spikecol" + suffix, lamp.spike_colour);
            lamp.halo_size = std::clamp(glare.get_float("halosize" + suffix, lamp.halo_size), 0.0f, 3.0f);
            lamp.spike_size = std::clamp(glare.get_float("spikesize" + suffix, lamp.spike_size), 0.0f, 3.0f);
        }
    }
}
std::vector<std::uint8_t> DrivingLevel::read_file(std::string_view path) {
    const BigEntry* e = archive_.find(path);
    if (!e) throw FormatError("archive " + std::string(desc_.viv) + " has no " + std::string(path));
    return archive_.read(*e);
}

std::string DrivingLevel::read_text(std::string_view path) {
    const auto d = read_file(path);
    return std::string(d.begin(), d.end());
}

Attributes DrivingLevel::vehicle_attributes(std::string_view car) {
    Attributes a = Attributes::parse_flat(read_text("data\\sim\\attrib\\pvehicle\\default.atr"));
    a.overlay(Attributes::parse_flat(read_text("data\\sim\\attrib\\pvehicle\\" + std::string(car) + ".atr")));
    return a;
}

Attributes DrivingLevel::physics_tuning() {
    Attributes a;
    for (const char* f : {"rigid", "physical", "friction"})
        a.overlay(Attributes::parse_flat(read_text(std::string("data\\tuning\\physics\\") + f + "\\default.tun")));
    return a;
}

}  // namespace nf::driving

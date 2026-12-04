#pragma once

#include <array>
#include <cstdint>
#include <map>
#include <span>
#include <string>
#include <vector>

#include "assets/anim.hpp"
#include "assets/carp_file.hpp"
#include "core/math.hpp"

namespace nf::driving {

class TrackCollision;
struct MeshVertex {
    float pos[3];
    float uv[2];
    std::uint32_t rgba;  // vertex colour, 0xFF = 1.0 per channel
    float sun = 1.0f;    // 0..1 share of surface sunlight reaching it (underwater caustics); 1 = open water
    float normal[3] = {0, 0, 0};  // smooth shading normal for reflective finishes; zero = use the face normal
};

enum class VehicleFinish { Matte, Paint, Glass };

// One draw batch: triangles sharing a texture shape and render state.
struct MeshBatch {
    std::string shape;       // 4-character `.ssh` shape name of the bound TAR texture; empty = untextured
    bool alpha_test = false; // GeoPrimState alphatest=on or texalpha=1bitA
    bool translucent = false;// GeoPrimState texalpha=deepA
    bool fogged = true;      // false for sky dome/celestial shapes (drawn unfogged)
    std::vector<MeshVertex> vertices;
    std::vector<std::uint32_t> indices;  // triangle list
    VehicleFinish finish = VehicleFinish::Matte;
    Vec3 reflection_normal{};
};

// A decoded world (or vehicle) mesh set.
struct SceneMesh {
    std::vector<MeshBatch> batches;
    Vec3 min{0, 0, 0}, max{0, 0, 0};
    std::size_t instances = 0;      // placed instances
    std::size_t unresolved = 0;     // instances whose geometry could not be found
};

// Bakes every instance of a track .crp (CARP file + its embedded ELF object) into world space.
//
// Layout (DRIVING.ELF sub_22FAF8 world setup, sub_1C7658/sub_1C7D78 scene objects; docs/driving.md):
//   * the world group's `in` #0 record array holds one 0x40-byte row-major matrix per instance
//     (rows = X/Y/Z axes, row 3 = translation); word +0x1C of each is a `{u16 idx, "sr"}` reference to a
//     `CARP::<article>::{as  NNNN}` string of the same group, naming article + part;
//   * article groups ("Arti" heads) carry Name / Base (bounding box) / as / sr members; an `as` member
//     identifies its `EAGL::<article>::{as  0000}::Model[0].NN` render model. Resolve its
//     DMA draw list from the model descriptor, or from GeoPrim names on older tracks;
//   * a chain is VIF data: header quad (vertex count), three quads of cumulative strip ends (byte / 3),
//     biased 8.8 V3-16 positions in metres, V2-16 texture coordinates, optional
//     V3-8 vertex colours.
// A placed mesh that mission code can transform separately from the baked track.
struct DetachedTrackMesh {
    std::size_t instance;
    SceneMesh mesh;
    SceneMesh inactive{};
    std::vector<Vec3> light_sockets{};
};
struct PlacedTrackMesh {
    Vec3 position;
    SceneMesh mesh;
};
struct TrackAnimatedPiece {
    struct Frame { nf::Quat rotation; Vec3 position; };
    SceneMesh mesh;
    Mat4 placement;
    std::vector<Frame> frames;
    int model_part = -1;
    // Scripted props swap pieces when their animation plays: the intact body goes and the debris appears.
    bool shown_before = true, shown_after = true;
};
struct TrackSmackable {
    struct Piece {
        Mat4 pose;
        SceneMesh mesh;
    };
    Mat4 placement;
    Vec3 bounds_min, bounds_max;
    bool glass;
    Piece intact;
    std::vector<Piece> debris;
};
struct TrackPropImpact {
    float age = -1;  // unhit, or elapsed seconds since contact
    Vec3 direction{};
    float speed = 0;
};
struct TrackLamp {
    Vec3 position{};
    float radius = 0;
    Vec3 colour{};
    unsigned glare = 0;
    float halo_size = 1, spike_size = 1;
    Vec3 halo_colour{0.6f, 0.45f, 0.25f};
    Vec3 spike_colour{0.65f, 0.52f, 0.35f};
};
struct UnderwaterSearchlight {
    Vec3 origin{}, direction{};
    float reach = 0, radius = 0;
};
inline constexpr std::size_t kIslandFirstSentinel = 608;
inline constexpr std::size_t kIslandSentinelCount = 3;

struct TrackRenderExtras {
    std::array<std::vector<TrackAnimatedPiece>, kIslandSentinelCount> island_sentinels;
    SceneMesh bridge_ends;
    std::vector<TrackAnimatedPiece> bridge_debris;
    std::array<std::vector<TrackAnimatedPiece>, 2> chalet_rails;
    std::vector<TrackAnimatedPiece> paris_crane_ramp;
    std::vector<PlacedTrackMesh> barrels;
    // NOBG_Garage_Explode: the garage's 32 pieces on their authored key tracks (51 frames at 15 per second).
    // Frame 0 is the standing building and the last frame the settled wreck.
    std::vector<TrackAnimatedPiece> garage_debris;
    // NOBG_garage_rollup01: each placed shutter's slats on their authored roll-up tracks, by instance.
    std::map<std::size_t, std::vector<TrackAnimatedPiece>> shutters;
    // Props the mission script animates with EPlaySystemAnim (the lookout tower, ammo shack, propane tank,
    // gondola, gate control and castle shed), by instance: every piece of the placed variant.
    std::map<std::size_t, std::vector<TrackAnimatedPiece>> scripted_props;
    std::array<SceneMesh, 4> bomb_digits;
    SceneMesh sky;
    std::vector<Vec3> lamps;
    std::vector<TrackLamp> street_lamps;
    std::vector<TrackSmackable> smackables;
    std::map<std::string_view, SceneMesh> pickup_meshes;
};
enum class TrackDrawLists { PrimitiveNames, LinkedDescriptors, HybridDescriptors };
SceneMesh build_track_scene(const CarpFile& carp, const ElfImage& elf, std::span<DetachedTrackMesh> detached = {},
                            TrackRenderExtras* extras = nullptr, TrackDrawLists lists = TrackDrawLists::PrimitiveNames,
                            std::span<const std::size_t> inactive_instances = {});

// Supplemental render surface for snow sections whose authored graphics leave gaps.
// Kept beneath the driveable surface so the original terrain and decals draw over it.
SceneMesh build_snow_underlay(const TrackCollision& collision, const SceneMesh& authored);

// One `{as  NNNN}` part of a vehicle model: geometry in car space (metres, +Z rear, -Z front).
struct VehiclePart {
    int id = 0;
    SceneMesh mesh;
};

// Vehicle .crp: chains carry float V3-32 positions and are grouped by the asset id in their GeoPrim name.
std::vector<VehiclePart> build_vehicle_parts(const CarpFile& carp, const ElfImage& elf, bool primary_lod_only = false,
                                             bool linked_geometry = false);
// Place the intact render parts of a vehicle using the model's in #0 bind table.
SceneMesh build_bound_vehicle_body(const CarpFile& carp, std::span<const VehiclePart> parts, int last_part,
                                   std::span<const int> omit = {});

}  // namespace nf::driving

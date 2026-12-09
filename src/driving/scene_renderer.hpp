#pragma once

#include <filesystem>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "assets/ssh_texture.hpp"
#include "core/math.hpp"
#include "driving/track_model.hpp"
#include "render/gl.hpp"

namespace nf::driving {

struct WaterLighting;
struct Projectile;
// Driving world coordinates are +X right, +Y up, +Z forward. Keep that screen
// orientation while projecting points in front of the camera to negative view Z.
Mat4 drive_view_matrix(const Vec3& eye, const Vec3& target, const Vec3& up);
// Shapes that are a level water surface. Waterfalls (wtr1, wtr2, wfsp, ...), spray and glass are not: they stay
// the authored translucent sheets.
bool is_water_surface(std::string_view shape);
// Fills MeshVertex::normal for the mesh's Paint / Glass batches (see the definition).
void smooth_vehicle_normals(SceneMesh& mesh);

// Draws SceneMesh batches with textures taken from a shape pool (`.ssh` files). Meshes are uploaded once;
// each draw call supplies its own model-view-projection matrix.
class SceneRenderer {
public:
    SceneRenderer(const std::vector<SshFile>& shapes, std::string_view track, const std::filesystem::path& game_dir);
    ~SceneRenderer();
    SceneRenderer(const SceneRenderer&) = delete;
    SceneRenderer& operator=(const SceneRenderer&) = delete;

    struct Handle { std::size_t id; };
    // Additional shape files (e.g. a vehicle's own `.ssh`) searched before the level's.
    Handle upload(const SceneMesh& mesh, const std::vector<const SshFile*>& extra_shapes = {});
    void draw(Handle h, const Mat4& view_projection, const Mat4& model = identity(), bool world_lighting = true,
              float min_view_depth = 0.0f, float underlay_near = 0.0f) const;
    void draw_sky(Handle h, const Mat4& view_projection, const Vec3& eye, float elapsed = 0.0f) const;
    void upload_track_props(std::span<const TrackSmackable> props);
    void draw_track_props(const Mat4& view_projection, std::span<const TrackPropImpact> impacts) const;
    void upload_pickups(const std::map<std::string_view, SceneMesh>& meshes);
    bool draw_pickup(std::string_view kind, const Mat4& view_projection, const Vec3& position, float time) const;
    bool draw_projectile(const Projectile& projectile, const Mat4& view_projection) const;
    void draw_lamp_glows(const Mat4& view_projection, const Vec3& eye, const Vec3& target,
                         const Vec3& up, std::span<const Vec3> water_lamps = {}) const;
    void set_fog(const Vec3& color, float start, float end);
    void set_guided_camera(bool enabled) const;
    // Animation clock for surface water (rivers, pools, the sea plane).
    void set_time(float seconds) const;
    // Enhanced lighting on: surface water gets its animated, mostly opaque shading (off = the authored sheets).
    void set_enhanced(bool on);
    // Underwater sunlight for caustics: `world` carries its share per vertex (MeshVertex::sun); everything
    // else drawn (the sub, gates, wrecks, mines) uses `object_share`, sampled where the player is.
    void set_sun_exposure(Handle world, float object_share) { sun_world_ = world, object_sun_ = object_share; }
    // Global diffuse tint (AmbientSky{World} of the level's Lighting tuning).
    void set_ambient(const Vec3& color);
    void set_key_light(const Vec3& direction, const Vec3& colour);
    void set_vehicle_sun(const Vec3& direction, const Vec3& colour);
    void update_vehicle_reflections(Handle track, std::optional<Handle> sky, const Vec3& position, const Vec3& eye,
                                    float damage);
    void set_water_lighting(const WaterLighting& settings);
    void set_water_view(const Vec3& eye, float elapsed, std::span<const UnderwaterSearchlight> lights = {});
    void draw_underwater_searchlights(std::span<const UnderwaterSearchlight> lights, const Mat4& view_projection,
                                     const Vec3& eye) const;
    void set_view_lights(const Vec3& eye, std::span<const Vec3> lamps, const Vec3& sled,
                         const Vec3& sled_forward);
    void set_street_lights(const Vec3& eye, const Vec3& target, std::span<const TrackLamp> lamps,
                           bool daylight = false);

private:
    struct GpuBatch {
        GLuint vao, vbo, ebo; GLsizei count; GLuint texture;
        bool alpha_test, translucent, fogged, sand, sensor_laser;
        bool water_surface = false;   // river / pool / sea: drawn with the animated surface-water shading
        int sky_motion = 0;
        VehicleFinish finish = VehicleFinish::Matte;
        Vec3 reflection_normal{};
    };
    struct GpuMesh { std::vector<GpuBatch> batches; };
    struct PropPiece { Handle mesh; Mat4 pose; };
    struct Prop { PropPiece intact; std::vector<PropPiece> debris; bool glass; };

    GLuint texture_for(const std::string& shape, const std::vector<const SshFile*>& pools);

    const std::vector<SshFile>& level_shapes_;
    std::filesystem::path texture_override_dir_;
    std::string track_;
    std::vector<GpuMesh> meshes_;
    std::vector<Prop> track_props_;
    std::map<std::string_view, Handle> pickup_meshes_;
    std::array<Handle, 2> projectile_meshes_{};
    std::map<std::pair<const SshFile*, std::size_t>, GLuint> textures_;
    GLuint program_ = 0, white_ = 0;
    bool lighting_ = false, enhanced_ = false;
    std::optional<Handle> sun_world_;
    float object_sun_ = 1.0f;
    GLint u_sun_ = -1, u_gloss_ = -1;
    Handle lamp_glow_{};
    GLint u_mvp_ = -1, u_fog_color_ = -1, u_fog_range_ = -1, u_ambient_ = -1, u_fogged_ = -1;
    GLint u_sky_pass_ = -1, u_sky_time_ = -1, u_sky_motion_ = -1, u_island_daylight_ = -1;
    GLint u_min_view_depth_ = -1, u_underlay_near_ = -1;
    GLint u_model_ = -1, u_light_enabled_ = -1, u_eye_ = -1, u_key_dir_ = -1, u_key_colour_ = -1;
    GLint u_lamp_count_ = -1, u_sled_ = -1, u_sled_dir_ = -1;
    GLint u_lamp_glow_ = -1;
    std::array<GLint, 12> u_lamps_{};
    std::array<Vec3, 12> closest_lamps_{};
    std::size_t lamp_count_ = 0;
    static constexpr std::size_t kStreetLampLimit = 24;
    GLint u_night_ = -1, u_street_lamp_count_ = -1, u_street_lamps_ = -1, u_street_colours_ = -1;
    GLint u_glare_halo_ = -1, u_glare_spike_ = -1;
    GLint u_water_ = -1, u_water_surface_ = -1, u_water_layers_ = -1, u_water_axis_ = -1, u_water_time_ = -1;
    std::array<GLuint, 2> water_textures_{};
    static constexpr std::size_t kSearchlightLimit = 3;
    GLint u_searchlight_count_ = -1, u_searchlight_origins_ = -1, u_searchlight_axes_ = -1, u_searchlight_beam_ = -1;
    GLint u_sensor_laser_ = -1;
    GLint u_vehicle_finish_ = -1, u_reflection_ready_ = -1, u_vehicle_damage_ = -1;
    GLint u_glass_normal_ = -1;
    GLuint reflection_fbo_ = 0, reflection_cube_ = 0, reflection_depth_ = 0, reflection_fallback_ = 0;
    int reflection_face_ = 6;
    bool reflection_ready_ = false;
    Vec3 reflection_origin_{};
    GLint u_guided_camera_ = -1, u_cutout_ = -1, u_surface_water_ = -1, u_time_ = -1;
    Handle underwater_beam_{};
    std::array<TrackLamp, kStreetLampLimit> street_lamps_{};
    std::size_t street_lamp_count_ = 0;
};

}  // namespace nf::driving

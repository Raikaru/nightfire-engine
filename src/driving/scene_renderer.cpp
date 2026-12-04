#include "driving/scene_renderer.hpp"

#include <SDL3/SDL.h>

#include <algorithm>
#include <vector>
#include <map>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <memory>

#include "driving/driving_level.hpp"
#include "driving/car_weapons.hpp"

namespace nf::driving {

Mat4 drive_view_matrix(const Vec3& eye, const Vec3& target, const Vec3& up) {
    const Vec3 delta = target - eye;
    const float distance = length(delta);
    const Vec3 f = distance > 1e-6f ? delta * (1.0f / distance) : Vec3{0, 0, 1};
    const Vec3 lateral = cross(up, f);
    const float lateral_length = length(lateral);
    const Vec3 r = lateral_length > 1e-6f ? lateral * (1.0f / lateral_length) : Vec3{1, 0, 0};
    const Vec3 u = cross(f, r);
    return {r[0], u[0], -f[0], 0, r[1], u[1], -f[1], 0, r[2], u[2], -f[2], 0,
            -dot(r, eye), -dot(u, eye), dot(f, eye), 1};
}

using namespace nf::gl;

namespace {

// The driving executable draws flight streaks and does not expose a
// standalone flight body in the archives. These small silhouettes mark its
// simulated point while the existing particle path draws the stock-style trails.
SceneMesh projectile_body(bool torpedo) {
    constexpr int sides = 10;
    constexpr float tau = 6.2831853f;
    const float radius = torpedo ? 0.14f : 0.105f;
    const float half_length = torpedo ? 0.83f : 0.77f;
    SceneMesh mesh;
    auto& body = mesh.batches.emplace_back();
    constexpr float profile[][2] = {{-1.0f, 0.0f}, {-1.0f, 0.57f}, {-0.86f, 0.89f}, {0.50f, 1.0f},
                                    {0.83f, 0.79f}, {1.0f, 0.17f}, {1.01f, 0.0f}};
    for (const auto& ring : profile)
        for (int i = 0; i < sides; ++i) {
            const float angle = tau * float(i) / sides;
            const float x = std::cos(angle), y = std::sin(angle);
            const auto grey = static_cast<std::uint32_t>(157.0f + 27.0f * y - 15.0f * x);
            const std::uint32_t color = 0xff000000u | grey | (grey + 10) << 8 | (grey + 9) << 16;
            body.vertices.push_back({{x * radius * ring[1], y * radius * ring[1], half_length * ring[0]},
                                     {0, 0}, color});
        }
    for (std::uint32_t j = 0; j + 1 < std::size(profile); ++j)
        for (std::uint32_t i = 0; i < sides; ++i) {
            const auto a = j * sides + i, b = j * sides + (i + 1) % sides;
            body.indices.insert(body.indices.end(), {a, b, a + sides, b, b + sides, a + sides});
        }
    // Small tail vanes improve the silhouette at an oblique angle.
    for (std::uint32_t i = 0; i < 4; ++i) {
        const float angle = tau * float(i) / 4.0f;
        const float x = std::cos(angle) * radius, y = std::sin(angle) * radius;
        const auto index = static_cast<std::uint32_t>(body.vertices.size());
        body.vertices.push_back({{x, y, -half_length * 0.30f}, {0, 0}, 0xff8d9694u});
        body.vertices.push_back({{x, y, -half_length * 0.93f}, {0, 0}, 0xffa1a8a4u});
        body.vertices.push_back({{x * 1.8f, y * 1.8f, -half_length * 0.85f}, {0, 0}, 0xffa1a8a4u});
        body.indices.insert(body.indices.end(), {index, index + 1, index + 2});
    }
    return mesh;
}

std::vector<std::uint32_t> load_track_texture_override(const std::filesystem::path& path, const SshImage& stock,
                                                       unsigned& scale) {
    std::error_code error;
    if (!std::filesystem::exists(path, error)) {
        if (error) SDL_Log("Driving texture override %s: %s", path.string().c_str(), error.message().c_str());
        return {};
    }
    using Surface = std::unique_ptr<SDL_Surface, decltype(&SDL_DestroySurface)>;
    Surface png(SDL_LoadPNG(path.string().c_str()), SDL_DestroySurface);
    if (!png) {
        SDL_Log("Driving texture override %s: %s", path.string().c_str(), SDL_GetError());
        return {};
    }
    const unsigned factor = unsigned(png->w) == stock.width * 4 ? 4 : 2;
    if (unsigned(png->w) != stock.width * factor || unsigned(png->h) != stock.height * factor) {
        SDL_Log("Driving texture override %s: expected a 2x or 4x replacement for %ux%u",
                path.string().c_str(), stock.width, stock.height);
        return {};
    }
    Surface rgba(SDL_ConvertSurface(png.get(), SDL_PIXELFORMAT_RGBA32), SDL_DestroySurface);
    if (!rgba) {
        SDL_Log("Driving texture override %s: %s", path.string().c_str(), SDL_GetError());
        return {};
    }
    // Driving SSH pixels and the PNG decoder both use a top-row-first layout.
    const std::size_t width = rgba->w, height = rgba->h;
    std::vector<std::uint32_t> pixels(width * height);
    for (std::size_t row = 0; row < height; ++row)
        std::memcpy(pixels.data() + row * width, static_cast<const std::uint8_t*>(rgba->pixels) + row * rgba->pitch,
                    width * sizeof(std::uint32_t));
    scale = factor;
    SDL_Log("Driving texture override loaded: %s (%dx%d)", path.string().c_str(), rgba->w, rgba->h);
    return pixels;
}

const char* kVertexShader = R"(#version 330 core
layout(location = 0) in vec3 a_pos;
layout(location = 1) in vec2 a_uv;
layout(location = 2) in vec4 a_rgba;
layout(location = 3) in float a_sun;
layout(location = 4) in vec3 a_normal;
uniform mat4 u_mvp;
uniform mat4 u_model;
uniform float u_underlay_near;
out vec2 v_uv;
out float v_sun;
out vec3 v_normal;
out vec4 v_color;
out float v_depth;
out vec3 v_world;
void main() {
    v_uv = a_uv;
    v_color = a_rgba;
    v_sun = a_sun;
    v_normal = mat3(u_model) * a_normal;
    v_world = (u_model * vec4(a_pos, 1.0)).xyz;
    gl_Position = u_mvp * vec4(a_pos, 1.0);
    v_depth = gl_Position.w;
    // Collision fill should sit behind the authored surface even where the
    // collision plane pokes through a cliff. Shift depth by about half a
    // metre along the view ray without moving the silhouette.
    if (u_underlay_near > 0.0 && v_depth > 0.0)
        gl_Position.z += u_underlay_near * smoothstep(1.0, 8.0, v_depth) / (v_depth + 0.5);
}
)";

const char* kFragmentShader = R"(#version 330 core
in vec2 v_uv;
in vec4 v_color;
in float v_depth;
in vec3 v_world;
in float v_sun;
in vec3 v_normal;
uniform float u_sun;          // sunlight share for moving objects (the world carries it per vertex)
uniform float u_gloss;        // vehicle reflection strength: 1 = the island truck's original finish
uniform sampler2D u_tex;
uniform vec3 u_fog_color;
uniform vec4 u_fog_range;
uniform vec3 u_ambient;
uniform float u_alpha_ref;
uniform float u_fogged;
uniform float u_min_view_depth;
uniform float u_underlay_near;
uniform bool u_light_enabled;
uniform bool u_sky_pass, u_island_daylight;
uniform float u_sky_time;
uniform int u_sky_motion;
uniform mat4 u_model;
uniform vec3 u_eye, u_key_dir, u_key_colour;
uniform int u_lamp_count;
uniform vec3 u_lamps[12];
uniform vec3 u_sled, u_sled_dir;
uniform bool u_lamp_glow;
uniform bool u_night;
uniform int u_street_lamp_count;
uniform vec4 u_street_lamps[24];   // xyz: source, w: radius squared
uniform vec3 u_street_colours[24];
uniform vec4 u_glare_halo, u_glare_spike; // rgb: additive tint, w: size within the billboard
uniform bool u_water;
uniform int u_water_surface; // 0: no caustics, 1: solid surface, 2: sand
uniform vec4 u_water_layers[2];
uniform vec3 u_water_axis;
uniform float u_water_time;
uniform sampler2D u_water_texture0, u_water_texture1;
uniform bool u_searchlight_beam;
uniform bool u_sensor_laser;
uniform bool u_guided_camera;
uniform int u_vehicle_finish;
uniform bool u_reflection_ready;
uniform samplerCube u_reflection_cube;
uniform float u_vehicle_damage;
uniform vec3 u_glass_normal;
uniform bool u_cutout;        // alpha-to-coverage batch: o_color.a is the edge coverage
uniform bool u_surface_water; // river, pool or sea surface batch (see is_water_surface)
uniform float u_time;         // seconds, for surface water
uniform int u_searchlight_count;
uniform vec4 u_searchlight_origins[3]; // xyz origin, w reach
uniform vec4 u_searchlight_axes[3];    // xyz direction, w far-end radius
out vec4 o_color;
vec3 camera_colour(vec3 rgb) {
    if (!u_guided_camera) return rgb;
    return vec3(rgb.r * 1.08 + 0.027, rgb.g * 0.10, rgb.b * 0.14);
}
// Underwater caustics. The surface is a sum of travelling sine waves h(p, t); light refracted through it
// lands at p + D * grad(h), so brightness is 1 / |det(I + D * Hessian(h))|: bright filaments where the
// mapping folds. Analytic, so it needs no texture and never repeats visibly.
float caustics(vec2 p, float t) {
    const int kWaves = 7;
    const vec3 waves[kWaves] = vec3[kWaves](   // xy: wave vector (rad / m), z: angular speed
        vec3(0.31, 0.11, 0.9), vec3(-0.17, 0.29, 1.1), vec3(0.09, -0.36, 0.8), vec3(-0.41, -0.23, 1.3),
        vec3(0.52, 0.47, 1.7), vec3(-0.63, 0.38, 1.9), vec3(0.22, -0.71, 2.2));
    float hxx = 0.0, hyy = 0.0, hxy = 0.0;
    for (int i = 0; i < kWaves; ++i) {
        vec2 k = waves[i].xy;
        float s = sin(dot(k, p) + waves[i].z * t + float(i) * 1.7) / (0.35 + dot(k, k));   // amplitude ~ 1 / k^2
        hxx -= k.x * k.x * s;
        hyy -= k.y * k.y * s;
        hxy -= k.x * k.y * s;
    }
    const float kFocus = 1.9;
    float det = (1.0 + kFocus * hxx) * (1.0 + kFocus * hyy) - kFocus * kFocus * hxy * hxy;
    return min(1.0 / (abs(det) + 0.22), 3.5);
}
void main() {
    if (u_lamp_glow) {
        vec2 p = v_uv * 2.0 - 1.0;
        if (u_night || u_water || u_island_daylight) {
            vec2 hp = p / max(u_glare_halo.w, 0.01);
            vec2 sp = p / max(u_glare_spike.w, 0.01);
            float halo = exp(-4.7 * dot(hp, hp)) * (1.0 - smoothstep(0.66, 1.0, dot(hp, hp)));
            // Compact PS2-style star streaks at the socket, behind nearby geometry.
            vec2 diagonals = vec2(sp.x + sp.y, sp.x - sp.y) * 0.707107;
            float spike = exp(-60.0 * min(abs(diagonals.x), abs(diagonals.y))) * exp(-4.4 * dot(sp, sp));
            float core = exp(-240.0 * dot(p, p));
            float visibility = 1.0 - smoothstep(68.0, 205.0, v_depth);
            o_color = vec4(camera_colour(u_glare_halo.rgb * halo + u_glare_spike.rgb * (1.7 * spike) +
                                         vec3(1.0, 0.92, 0.69) * core), visibility);
            return;
        }
        float r2 = dot(p, p);
        float halo = exp(-4.8 * r2) * (1.0 - smoothstep(0.6, 1.0, r2));
        float core = exp(-75.0 * r2);
        float visibility = 1.0 - smoothstep(45.0, 125.0, v_depth);
        o_color = vec4(mix(vec3(1.0, 0.70, 0.34), vec3(1.0, 0.94, 0.78), core),
                       max(core, 0.28 * halo) * visibility);
        return;
    }
    if (v_depth < u_min_view_depth) discard;
    if (u_underlay_near > 0.0) {
        // The snow underlay is ground made from collision triangles, meant to be seen from above. Inside
        // a tunnel the hill's collision surface sits below the drawn arch, so its underside cut across the
        // roof. Drop any fragment whose upward-facing side is turned away from the eye.
        vec3 n = cross(dFdx(v_world), dFdy(v_world));
        if (n.y < 0.0) n = -n;
        if (dot(n, u_eye - v_world) < 0.0) discard;
    }
    vec2 sample_uv = v_uv;
    if (u_sky_pass && u_sky_motion == 1) sample_uv += u_sky_time * vec2(0.006, -0.002);
    // The Alpine cloud layer scrolls 0.00007 of the texture per 60 Hz tick (MatBondScrollTexturePacked0).
    if (u_sky_motion == 3) sample_uv += fract(u_sky_time * 60.0 * 0.00007) * vec2(1.0, -1.0);
    if (u_sky_pass && u_sky_motion == 2) {
        vec2 swell_uv = v_uv + u_sky_time * vec2(-0.011, 0.016);
        vec2 ripple_uv = v_uv * 1.7 + u_sky_time * vec2(0.008, -0.009);
        vec4 crest = texture(u_tex, swell_uv, -1.4);
        vec4 ripple = texture(u_tex, ripple_uv, -1.1);
        vec3 surface = crest.rgb * 0.70 + ripple.rgb * 0.30;
        vec3 water = mix(vec3(0.16, 0.20, 0.28), surface, 0.48 + 0.52 * crest.a);

        // Use the stock wave texture's crest mask on two crossing layers.
        // The rising edges catch the light while the troughs keep their blue.
        float edge = crest.a - texture(u_tex, swell_uv + vec2(0.004, 0.008), -1.4).a;
        float peak = 0.72 * crest.a + 0.28 * ripple.a + 0.35 * max(edge, 0.0);
        float sheen = smoothstep(0.24, 0.46, peak);
        float glint = smoothstep(0.34, 0.56, peak);
        vec3 ray = normalize(v_world - u_model[3].xyz);
        float grazing = 1.0 - smoothstep(0.02, 0.38, abs(ray.y));
        float sunward = max(0.0, dot(ray.xz, u_key_dir.xz));
        float reflected = sheen * (0.20 + 0.18 * grazing + 0.12 * sunward) + glint * 0.50;
        water += vec3(0.75, 0.87, 1.0) * reflected;
        o_color = vec4(camera_colour(water), 1.0);
        return;
    }
    vec4 t = texture(u_tex, sample_uv) * v_color;
    if (u_sensor_laser) {
        float visibility = 1.0 - smoothstep(23.0, 170.0, length(v_world - u_eye));
        o_color = vec4(camera_colour(vec3(1.0, 0.065, 0.04)), clamp(3.5 * t.a * t.r, 0.0, 0.85) * visibility);
        return;
    }
    float coverage = t.a;
    if (u_cutout) {
        coverage = clamp((t.a - u_alpha_ref) / max(fwidth(t.a), 0.0001) + 0.5, 0.0, 1.0);
        if (coverage <= 0.0) discard;
    } else if (t.a < u_alpha_ref) discard;
    if (u_searchlight_beam) {
        float across = abs(2.0 * v_uv.x - 1.0);
        float edge = 1.0 - smoothstep(0.10, 0.99, across);
        float fade = smoothstep(0.0, 0.12, v_uv.y) * (1.0 - smoothstep(0.66, 1.0, v_uv.y));
        float distance_to_viewer = length(v_world - u_eye);
        float visibility = 1.0 - smoothstep(30.0, u_fog_range.y, distance_to_viewer);
        // The stock beam uses the jbsn strip. Its brightness varies along
        // the sheet, which we retain while letting the water tint the light.
        float ripple = 0.75 + 0.25 * t.r;
        o_color = vec4(vec3(0.69, 0.85, 0.83), 0.38 * edge * fade * visibility * ripple);
        return;
    }
    vec3 lighting = u_sky_pass ? vec3(1.0) : u_ambient;
    if (u_light_enabled && u_water) {
        bool sand = u_water_surface == 2;
        float sunlight = sand ? 1.14 : 0.19;
        lighting = u_ambient * (sand ? 1.08 : 0.86) + u_key_colour * u_key_dir.y * sunlight;
        if (sand) lighting *= vec3(1.06, 0.96, 1.00);
        if (u_water_surface != 0) {
            vec2 surface = v_world.xz - v_world.y * u_key_dir.xz / max(u_key_dir.y, 0.2);
            vec2 projected = vec2(dot(surface, u_water_axis.xy),
                                  dot(surface, vec2(-u_water_axis.y, u_water_axis.x)));
            // The stock scrolling water textures only jitter the pattern a little so nearby rock and sand
            // do not shimmer in lockstep.
            vec2 uv0 = projected * u_water_layers[0].xy + u_water_time * u_water_layers[0].zw;
            vec2 uv1 = -projected.yx * u_water_layers[1].xy + u_water_time * u_water_layers[1].zw;
            vec2 jitter = vec2(texture(u_water_texture0, uv0).g, texture(u_water_texture1, uv1).g) - 0.5;
            float focus = caustics(projected * 0.55 + jitter * 0.9, u_water_time);
            // Preserve baked surface colours. Only the animated term depends
            // on orientation, with some scattered light left on steep faces.
            vec3 normal = cross(dFdx(v_world), dFdy(v_world));
            float facing = abs(dot(normal, u_key_dir)) * inversesqrt(max(dot(normal, normal), 1e-20));
            float response = sand ? mix(0.55, 1.0, facing) : mix(0.18, 0.75, facing);
            // Sunlight thins out with depth, and the pattern is lost in the murk at a distance.
            float scatter = mix(0.30, 1.0, smoothstep(-185.0, -18.0, v_world.y));
            float clarity = 1.0 - smoothstep(0.45 * u_fog_range.y, 0.95 * u_fog_range.y, length(v_world - u_eye));
            // Caves and overhangs: no surface light reaches them (baked per vertex, see bake_sun_exposure).
            lighting += vec3(0.42, 0.56, 0.50) * (focus - 0.85) * (0.42 * response * scatter * clarity * v_sun * u_sun);
        }
        for (int i = 0; i < u_searchlight_count; ++i) {
            vec3 displacement = v_world - u_searchlight_origins[i].xyz;
            vec3 axis = u_searchlight_axes[i].xyz;
            float axial = dot(displacement, axis);
            float reach = u_searchlight_origins[i].w;
            float fraction = axial / reach;
            float radius = mix(0.16, 1.0, clamp(fraction, 0.0, 1.0)) * u_searchlight_axes[i].w;
            float radial = length(displacement - axial * axis) / radius;
            float soft_cone = 1.0 - smoothstep(0.35, 1.0, radial);
            float range = smoothstep(0.0, 0.16, fraction) * (1.0 - smoothstep(1.0, 1.08, fraction));
            lighting += vec3(0.28, 0.34, 0.31) * range * soft_cone;
        }
    } else if (u_light_enabled) {
        vec3 normal = normalize(cross(dFdx(v_world), dFdy(v_world)));
        if (dot(normal, u_eye - v_world) < 0.0) normal = -normal;
        if (u_island_daylight) {
            // Retain the authored vertex bake under the outdoor light. The
            // directional term also lights vehicle panels and animated props.
            lighting += u_key_colour * (0.16 + 0.23 * max(dot(normal, u_key_dir), 0.0));
        } else {
            lighting = lighting * (u_night ? vec3(0.60, 0.64, 0.73) : vec3(0.87)) +
                       u_key_colour * max(dot(normal, u_key_dir), 0.0);
        }
        if (u_night || u_island_daylight) {
            vec3 spill = vec3(0.0);
            for (int i = 0; i < u_street_lamp_count; ++i) {
                vec3 offset = u_street_lamps[i].xyz - v_world;
                float d2 = dot(offset, offset);
                if (d2 >= u_street_lamps[i].w) continue;
                float t = d2 / u_street_lamps[i].w;
                float falloff = (1.0 - t) * (1.0 - t);
                float facing = max(dot(normal, offset * inversesqrt(max(d2, 0.001))), 0.0);
                spill += u_street_colours[i] * falloff * (0.08 + 0.92 * facing);
            }
            // Multi-arm bridge fixtures overlap. Compress their combined exposure,
            // preserving the warm texture of the deck and masonry beneath them.
            lighting += spill / (1.0 + 0.28 * spill);
        } else {
            for (int i = 0; i < u_lamp_count; ++i) {
                vec3 offset = u_lamps[i] - v_world;
                float d = length(offset);
                float falloff = 1.0 - smoothstep(2.0, 17.0, d);
                lighting += vec3(0.70, 0.49, 0.25) * falloff *
                            (0.18 + 0.82 * max(dot(normal, offset / max(d, 0.01)), 0.0));
            }
            vec3 headlamp = u_sled + 1.45 * u_sled_dir + vec3(0.0, 0.8, 0.0);
            vec3 beam = v_world - headlamp;
            float distance_to_sled = length(beam);
            vec3 to_surface = beam / max(distance_to_sled, 0.01);
            vec3 lamp_dir = normalize(u_sled_dir - vec3(0.0, 0.20, 0.0));
            float cone = smoothstep(0.89, 0.98, dot(to_surface, lamp_dir));
            float throw_light = max(1.0 - distance_to_sled / 32.0, 0.0);
            lighting += vec3(0.40, 0.49, 0.66) * cone * throw_light *
                        (0.46 + 0.54 * max(dot(normal, -to_surface), 0.0));
            vec3 offset = v_world - u_sled;
            vec3 sled_right = cross(vec3(0.0, 1.0, 0.0), u_sled_dir);
            vec2 footprint = vec2(dot(offset, sled_right) / 1.4, dot(offset, u_sled_dir) / 2.5);
            float shadow = (1.0 - smoothstep(0.20, 1.0, dot(footprint, footprint))) *
                           (1.0 - smoothstep(0.18, 0.85, abs(offset.y + 0.35)));
            lighting *= 1.0 - 0.40 * shadow * max(normal.y, 0.0);
        }
    }
    vec3 lit = t.rgb * lighting;
    float alpha = u_cutout ? coverage : t.a;
    if (u_surface_water) {
        // Two crossing, drifting layers of the surface's own texture stand in for waves; the authored
        // alpha would leave the bed (or the terrain under the sea) showing through almost untouched.
        vec4 swell = texture(u_tex, v_uv + u_time * vec2(-0.011, 0.016));
        vec4 ripple = texture(u_tex, v_uv * 1.7 + u_time * vec2(0.008, -0.009));
        vec3 body = (swell.rgb * 0.62 + ripple.rgb * 0.38) * v_color.rgb * lighting;
        vec3 eye = normalize(u_eye - v_world);
        vec3 n = normalize(vec3((swell.g - ripple.g) * 0.55, 1.0, (swell.r - ripple.b) * 0.55));
        float fresnel = pow(1.0 - clamp(dot(eye, n), 0.0, 1.0), 3.0);
        lit = mix(body * vec3(0.78, 0.90, 0.96), u_fog_color, 0.10 + 0.45 * fresnel);
        if (dot(u_key_colour, u_key_colour) > 0.0)
            lit += u_key_colour * (0.55 * pow(max(dot(reflect(-eye, n), normalize(u_key_dir)), 0.0), 90.0));
        alpha = max(t.a, mix(0.80, 0.97, fresnel));
    }
    if (u_vehicle_finish != 0) {
        vec3 eye = normalize(u_eye - v_world);
        bool glass = u_vehicle_finish == 2;
        // Under water the surroundings are a bright, even blue: full-strength reflections wash the hull out.
        float gloss = u_water ? 0.7 * u_gloss : u_gloss;
        // Island truck panes carry one authored normal each; other cars' glass uses the surface itself.
        bool pane = glass && dot(u_glass_normal, u_glass_normal) > 0.0;
        // Smooth normals (smooth_vehicle_normals) make a reflection flow across a panel; the face normal
        // would give every triangle its own flat patch of sky.
        bool smooth_normal = dot(v_normal, v_normal) > 0.25;
        vec3 n = normalize(pane ? u_glass_normal : smooth_normal ? v_normal : cross(dFdx(v_world), dFdy(v_world)));
        n = faceforward(n, -eye, n);
        vec3 mirror = reflect(-eye, n);
        float fresnel = pow(1.0 - clamp(dot(eye, n), 0.0, 1.0), 4.0);
        vec3 reflected = u_reflection_ready
            ? textureLod(u_reflection_cube, mirror, max((glass ? 1.2 : 2.7) - 1.5 * (u_gloss - 1.0), 0.0)).rgb   // glossier = sharper
            : vec3(0.15, 0.19, 0.21);
        float sun = dot(u_key_colour, u_key_colour) > 0.0
            ? pow(max(dot(mirror, normalize(u_key_dir)), 0.0), glass ? 42.0 : 22.0) : 0.0;
        if (glass && !pane) {
            lit = mix(lit, reflected * vec3(0.82, 0.92, 0.98), min((0.22 + 0.45 * fresnel) * gloss, 0.92));
            alpha = max(alpha, 0.35 + 0.5 * fresnel);
        } else if (glass) {
            alpha = 1.0;
            float cracks = smoothstep(0.53, 0.68, u_vehicle_damage);
            vec3 tint = mix(vec3(0.106, 0.13, 0.106) * lighting, lit, cracks);
            lit = mix(tint, reflected * vec3(0.82, 0.92, 0.98), min((0.30 + 0.35 * fresnel) * gloss, 0.92) * (1.0 - 0.55 * cracks));
        } else {
            lit += reflected * ((0.14 + 0.23 * fresnel) * gloss);
        }
        lit += u_key_colour * sun * ((glass ? 0.12 : 0.28) * gloss);
    }
    if (u_light_enabled) lit /= 1.0 + max(lit - 0.82, 0.0) * 0.8;
    float distance = u_water ? length(v_world - u_eye) : v_depth;
    float f = clamp((u_fog_range.y - distance) / (u_fog_range.y - u_fog_range.x), 0.0, 1.0);
    if (u_water) f = (exp(1.65 * f) - 1.0) / (exp(1.65) - 1.0);
    if (u_island_daylight && u_fogged > 0.5 && distance > u_fog_range.y * 0.83) {
        // Fade distant silhouettes into the sky instead of leaving solid
        // fog-coloured polygons past the coastal draw distance.
        float coverage = 1.0 - smoothstep(0.83 * u_fog_range.y, u_fog_range.y, distance);
        float threshold = fract(52.9829189 * fract(dot(floor(gl_FragCoord.xy), vec2(0.06711056, 0.00583715))));
        if (coverage <= threshold) discard;
    }
    f = mix(1.0, f, u_fogged);
    o_color = vec4(camera_colour(mix(u_fog_color, lit, f)), alpha);
}
)";

}  // namespace

SceneRenderer::SceneRenderer(const std::vector<SshFile>& shapes, std::string_view track,
                             const std::filesystem::path& game_dir)
    : level_shapes_(shapes), track_(track) {
    if (!gl::texture_mod_dir().empty())
        texture_override_dir_ = gl::texture_mod_dir();
    else if (track == "uw_mis11" && !game_dir.empty())   // tools that never set a mod folder (nfdrive)
        texture_override_dir_ = game_dir / "texture-overrides";
    program_ = compile_program(kVertexShader, kFragmentShader);
    u_mvp_ = glGetUniformLocation(program_, "u_mvp");
    u_fog_color_ = glGetUniformLocation(program_, "u_fog_color");
    u_fog_range_ = glGetUniformLocation(program_, "u_fog_range");
    u_ambient_ = glGetUniformLocation(program_, "u_ambient");
    u_sky_pass_ = glGetUniformLocation(program_, "u_sky_pass");
    u_sky_time_ = glGetUniformLocation(program_, "u_sky_time");
    u_sky_motion_ = glGetUniformLocation(program_, "u_sky_motion");
    u_island_daylight_ = glGetUniformLocation(program_, "u_island_daylight");
    u_fogged_ = glGetUniformLocation(program_, "u_fogged");
    u_min_view_depth_ = glGetUniformLocation(program_, "u_min_view_depth");
    u_underlay_near_ = glGetUniformLocation(program_, "u_underlay_near");
    u_model_ = glGetUniformLocation(program_, "u_model");
    u_light_enabled_ = glGetUniformLocation(program_, "u_light_enabled");
    u_eye_ = glGetUniformLocation(program_, "u_eye");
    u_key_dir_ = glGetUniformLocation(program_, "u_key_dir");
    u_key_colour_ = glGetUniformLocation(program_, "u_key_colour");
    u_lamp_count_ = glGetUniformLocation(program_, "u_lamp_count");
    u_lamp_glow_ = glGetUniformLocation(program_, "u_lamp_glow");
    u_sled_ = glGetUniformLocation(program_, "u_sled");
    u_sled_dir_ = glGetUniformLocation(program_, "u_sled_dir");
    u_night_ = glGetUniformLocation(program_, "u_night");
    u_street_lamp_count_ = glGetUniformLocation(program_, "u_street_lamp_count");
    u_street_lamps_ = glGetUniformLocation(program_, "u_street_lamps[0]");
    u_street_colours_ = glGetUniformLocation(program_, "u_street_colours[0]");
    u_glare_halo_ = glGetUniformLocation(program_, "u_glare_halo");
    u_glare_spike_ = glGetUniformLocation(program_, "u_glare_spike");
    u_water_ = glGetUniformLocation(program_, "u_water");
    u_water_surface_ = glGetUniformLocation(program_, "u_water_surface");
    u_water_layers_ = glGetUniformLocation(program_, "u_water_layers[0]");
    u_water_axis_ = glGetUniformLocation(program_, "u_water_axis");
    u_water_time_ = glGetUniformLocation(program_, "u_water_time");
    u_searchlight_count_ = glGetUniformLocation(program_, "u_searchlight_count");
    u_searchlight_origins_ = glGetUniformLocation(program_, "u_searchlight_origins[0]");
    u_searchlight_axes_ = glGetUniformLocation(program_, "u_searchlight_axes[0]");
    u_searchlight_beam_ = glGetUniformLocation(program_, "u_searchlight_beam");
    u_sensor_laser_ = glGetUniformLocation(program_, "u_sensor_laser");
    u_vehicle_finish_ = glGetUniformLocation(program_, "u_vehicle_finish");
    u_reflection_ready_ = glGetUniformLocation(program_, "u_reflection_ready");
    u_vehicle_damage_ = glGetUniformLocation(program_, "u_vehicle_damage");
    u_glass_normal_ = glGetUniformLocation(program_, "u_glass_normal");
    u_guided_camera_ = glGetUniformLocation(program_, "u_guided_camera");
    u_cutout_ = glGetUniformLocation(program_, "u_cutout");
    u_surface_water_ = glGetUniformLocation(program_, "u_surface_water");
    u_time_ = glGetUniformLocation(program_, "u_time");
    u_sun_ = glGetUniformLocation(program_, "u_sun");
    u_gloss_ = glGetUniformLocation(program_, "u_gloss");
    for (std::size_t i = 0; i < u_lamps_.size(); ++i)
        u_lamps_[i] = glGetUniformLocation(program_, ("u_lamps[" + std::to_string(i) + "]").c_str());
    glUseProgram(program_);
    glUniform1i(glGetUniformLocation(program_, "u_tex"), 0);
    glUniform3f(u_fog_color_, 0.6f, 0.65f, 0.7f);
    glUniform4f(u_fog_range_, 400.0f, 1500.0f, 0, 0);
    glUniform1i(glGetUniformLocation(program_, "u_reflection_cube"), 3);
    glActiveTexture(GL_TEXTURE3);
    glGenTextures(1, &reflection_fallback_);
    glBindTexture(GL_TEXTURE_CUBE_MAP, reflection_fallback_);
    constexpr std::uint32_t neutral_sky = 0xff363026u;
    for (int face = 0; face < 6; ++face)
        glTexImage2D(GL_TEXTURE_CUBE_MAP_POSITIVE_X + GLenum(face), 0, GL_RGBA8, 1, 1,
                     0, GL_RGBA, GL_UNSIGNED_BYTE, &neutral_sky);
    glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glActiveTexture(GL_TEXTURE0);
    glUniform3f(u_ambient_, 1.0f, 1.0f, 1.0f);
    glUniform1f(u_sun_, 1.0f);
    glUniform1f(u_gloss_, 1.0f);
    const std::uint32_t white = 0xFFFFFFFF;
    glGenTextures(1, &white_);
    glBindTexture(GL_TEXTURE_2D, white_);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, &white);
    projectile_meshes_[0] = upload(projectile_body(false));
    projectile_meshes_[1] = upload(projectile_body(true));
}

SceneRenderer::~SceneRenderer() {
    for (const GpuMesh& m : meshes_)
        for (const GpuBatch& b : m.batches) {
            glDeleteVertexArrays(1, &b.vao);
            GLuint bufs[2] = {b.vbo, b.ebo};
            glDeleteBuffers(2, bufs);
        }
    for (const auto& [_, texture] : textures_) glDeleteTextures(1, &texture);
    if (reflection_fbo_) glDeleteFramebuffers(1, &reflection_fbo_);
    glDeleteTextures(1, &reflection_cube_);
    glDeleteTextures(1, &reflection_depth_);
    glDeleteTextures(1, &reflection_fallback_);
    glDeleteTextures(1, &white_);
    glDeleteProgram(program_);
}

void SceneRenderer::set_guided_camera(bool enabled) const {
    glUseProgram(program_);
    glUniform1i(u_guided_camera_, enabled);
}

void SceneRenderer::set_fog(const Vec3& color, float start, float end) {
    glUseProgram(program_);
    glUniform3f(u_fog_color_, color[0], color[1], color[2]);
    glUniform4f(u_fog_range_, start, end, 0, 0);
}

void SceneRenderer::set_ambient(const Vec3& color) {
    glUseProgram(program_);
    glUniform3f(u_ambient_, color[0], color[1], color[2]);
}

void SceneRenderer::set_key_light(const Vec3& direction, const Vec3& colour) {
    if (!lighting_) {
        SceneMesh mesh;
        auto& quad = mesh.batches.emplace_back();
        quad.vertices = {{{-1, -1, 0}, {0, 0}, 0xFFFFFFFF}, {{1, -1, 0}, {1, 0}, 0xFFFFFFFF},
                         {{-1, 1, 0}, {0, 1}, 0xFFFFFFFF}, {{1, 1, 0}, {1, 1}, 0xFFFFFFFF}};
        quad.indices = {0, 1, 2, 2, 1, 3};
        lamp_glow_ = upload(mesh);
    }
    lighting_ = true;
    set_vehicle_sun(direction, colour);
}

void SceneRenderer::set_vehicle_sun(const Vec3& direction, const Vec3& colour) {
    glUseProgram(program_);
    glUniform3f(u_key_dir_, direction[0], direction[1], direction[2]);
    glUniform3f(u_key_colour_, colour[0], colour[1], colour[2]);
}

void SceneRenderer::update_vehicle_reflections(Handle track, std::optional<Handle> sky,
                                               const Vec3& position, const Vec3& eye, float damage) {
    constexpr int resolution = 64;
    glUseProgram(program_);
    glUniform3f(u_eye_, eye[0], eye[1], eye[2]);
    glUniform1f(u_vehicle_damage_, damage);
    if (reflection_ready_ && reflection_face_ == 6 && length(position - reflection_origin_) < 5.0f) return;
    if (reflection_face_ == 6) {
        reflection_face_ = 0;
        reflection_origin_ = position;
    }
    GLint framebuffer = 0;
    GLint viewport[4]{};
    GLfloat clear[4]{};
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &framebuffer);
    glGetIntegerv(GL_VIEWPORT, viewport);
    glGetFloatv(GL_COLOR_CLEAR_VALUE, clear);
    const bool scissor = glIsEnabled(GL_SCISSOR_TEST);
    glDisable(GL_SCISSOR_TEST);
    if (!reflection_fbo_) {
        glGenFramebuffers(1, &reflection_fbo_);
        glActiveTexture(GL_TEXTURE3);
        glGenTextures(1, &reflection_cube_);
        glBindTexture(GL_TEXTURE_CUBE_MAP, reflection_cube_);
        for (int face = 0; face < 6; ++face)
            glTexImage2D(GL_TEXTURE_CUBE_MAP_POSITIVE_X + GLenum(face), 0, GL_RGB8, resolution, resolution,
                         0, GL_RGB, GL_UNSIGNED_BYTE, nullptr);
        glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
        glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        for (GLenum axis : {GL_TEXTURE_WRAP_S, GL_TEXTURE_WRAP_T, GL_TEXTURE_WRAP_R})
            glTexParameteri(GL_TEXTURE_CUBE_MAP, axis, GL_CLAMP_TO_EDGE);
        glEnable(GL_TEXTURE_CUBE_MAP_SEAMLESS);
        glGenTextures(1, &reflection_depth_);
        glBindTexture(GL_TEXTURE_2D, reflection_depth_);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT24, resolution, resolution,
                     0, GL_DEPTH_COMPONENT, GL_UNSIGNED_INT, nullptr);
        glBindTexture(GL_TEXTURE_2D, 0);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, reflection_fbo_);
        glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, reflection_depth_, 0);
    } else {
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, reflection_fbo_);
    }
    constexpr Vec3 forward[] = {{1,0,0}, {-1,0,0}, {0,1,0}, {0,-1,0}, {0,0,1}, {0,0,-1}};
    constexpr Vec3 up[] = {{0,-1,0}, {0,-1,0}, {0,0,1}, {0,0,-1}, {0,-1,0}, {0,-1,0}};
    const Vec3 origin = reflection_origin_ + Vec3{0.0f, 0.9f, 0.0f};
    Mat4 projection = perspective(1.5707963f, 1.0f, 0.65f, 90.0f);
    // The driving camera has mirrored screen handedness relative to cube-map faces.
    projection[0] *= -1.0f;
    glActiveTexture(GL_TEXTURE3);
    glBindTexture(GL_TEXTURE_CUBE_MAP, reflection_fallback_);
    glUniform1i(u_reflection_ready_, 0);
    glViewport(0, 0, resolution, resolution);
    const int end = reflection_ready_ ? reflection_face_ + 1 : 6;
    for (; reflection_face_ < end; ++reflection_face_) {
        glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                               GL_TEXTURE_CUBE_MAP_POSITIVE_X + GLenum(reflection_face_), reflection_cube_, 0);
        if (glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) break;
        glClearColor(0.49f, 0.60f, 0.67f, 1.0f);
        glDepthMask(GL_TRUE);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        const Mat4 vp = mul(projection, drive_view_matrix(origin, origin + forward[reflection_face_], up[reflection_face_]));
        if (sky) draw_sky(*sky, vp, origin);
        draw(track, vp);
    }
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, GLuint(framebuffer));
    glViewport(viewport[0], viewport[1], viewport[2], viewport[3]);
    glClearColor(clear[0], clear[1], clear[2], clear[3]);
    if (scissor) glEnable(GL_SCISSOR_TEST);
    glActiveTexture(GL_TEXTURE3);
    if (reflection_face_ == 6) {
        glBindTexture(GL_TEXTURE_CUBE_MAP, reflection_cube_);
        glGenerateMipmap(GL_TEXTURE_CUBE_MAP);
        reflection_ready_ = true;
    }
    glBindTexture(GL_TEXTURE_CUBE_MAP, reflection_ready_ ? reflection_cube_ : reflection_fallback_);
    glUniform1i(u_reflection_ready_, reflection_ready_);
    glActiveTexture(GL_TEXTURE0);
}

void SceneRenderer::set_water_lighting(const WaterLighting& settings) {
    water_textures_[0] = texture_for("wat1", {});
    water_textures_[1] = texture_for("wat3", {});
    glUseProgram(program_);
    glUniform1i(glGetUniformLocation(program_, "u_water_texture0"), 1);
    glUniform1i(glGetUniformLocation(program_, "u_water_texture1"), 2);
    glUniform1i(u_water_, 1);
    glUniform4fv(u_water_layers_, GLsizei(settings.layers.size()), settings.layers[0].data());
    glUniform3f(u_water_axis_, std::cos(settings.sun_yaw), std::sin(settings.sun_yaw), 0.0f);
    SceneMesh beam;
    auto& strip = beam.batches.emplace_back();
    strip.shape = "jbsn";
    strip.translucent = true;
    strip.vertices = {{{-0.16f, 0, 0}, {0, 0}, 0xffffffffu},
                      {{ 0.16f, 0, 0}, {1, 0}, 0xffffffffu},
                      {{-1.0f, 0, 1}, {0, 1}, 0xffffffffu},
                      {{ 1.0f, 0, 1}, {1, 1}, 0xffffffffu}};
    strip.indices = {0, 1, 2, 2, 1, 3};
    underwater_beam_ = upload(beam);
}

void SceneRenderer::set_water_view(const Vec3& eye, float elapsed, std::span<const UnderwaterSearchlight> lights) {
    glUseProgram(program_);
    glUniform3f(u_eye_, eye[0], eye[1], eye[2]);
    glUniform1f(u_water_time_, elapsed);
    std::array<std::array<float, 4>, kSearchlightLimit> origins{}, axes{};
    std::size_t count = 0;
    for (const auto& light : lights) {
        if (light.reach <= 0.0f || light.radius <= 0.0f) continue;
        origins[count] = {light.origin[0], light.origin[1], light.origin[2], light.reach};
        axes[count] = {light.direction[0], light.direction[1], light.direction[2], light.radius};
        if (++count == kSearchlightLimit) break;
    }
    glUniform1i(u_searchlight_count_, GLsizei(count));
    if (count != 0) {
        glUniform4fv(u_searchlight_origins_, GLsizei(count), origins[0].data());
        glUniform4fv(u_searchlight_axes_, GLsizei(count), axes[0].data());
    }
    for (std::size_t i = 0; i < water_textures_.size(); ++i) {
        glActiveTexture(GL_TEXTURE1 + GLenum(i));
        glBindTexture(GL_TEXTURE_2D, water_textures_[i]);
    }
    glActiveTexture(GL_TEXTURE0);
}

void SceneRenderer::draw_underwater_searchlights(std::span<const UnderwaterSearchlight> lights,
                                                const Mat4& view_projection, const Vec3& eye) const {
    if (!water_textures_[0] || lights.empty()) return;
    glUseProgram(program_);
    glUniform1i(u_searchlight_beam_, 1);
    for (const auto& light : lights) {
        if (light.reach <= 0.0f || light.radius <= 0.0f) continue;
        const Vec3 ahead = light.direction * light.reach;
        Vec3 lateral = cross(light.direction, eye - (light.origin + ahead * 0.5f));
        if (length(lateral) < 1e-4f) lateral = cross(light.direction, Vec3{0, 1, 0});
        if (length(lateral) < 1e-4f) lateral = cross(light.direction, Vec3{1, 0, 0});
        if (length(lateral) < 1e-4f) continue;
        lateral = lateral * (light.radius / length(lateral));
        const Vec3 normal = cross(light.direction, lateral);
        const Mat4 beam{lateral[0], lateral[1], lateral[2], 0, normal[0], normal[1], normal[2], 0,
                        ahead[0], ahead[1], ahead[2], 0, light.origin[0], light.origin[1], light.origin[2], 1};
        draw(underwater_beam_, view_projection, beam, false);
    }
    glUniform1i(u_searchlight_beam_, 0);
}

void SceneRenderer::set_view_lights(const Vec3& eye, std::span<const Vec3> lamps, const Vec3& sled,
                                    const Vec3& sled_forward) {
    const auto selected = std::partial_sort_copy(lamps.begin(), lamps.end(), closest_lamps_.begin(), closest_lamps_.end(),
        [&](const Vec3& a, const Vec3& b) { return dot(a - eye, a - eye) < dot(b - eye, b - eye); });
    lamp_count_ = std::size_t(selected - closest_lamps_.begin());
    glUseProgram(program_);
    glUniform3f(u_eye_, eye[0], eye[1], eye[2]);
    glUniform3f(u_sled_, sled[0], sled[1], sled[2]);
    glUniform3f(u_sled_dir_, sled_forward[0], sled_forward[1], sled_forward[2]);
    glUniform1i(u_lamp_count_, int(lamp_count_));
    for (std::size_t i = 0; i < lamp_count_; ++i) {
        const auto& lamp = closest_lamps_[i];
        glUniform3f(u_lamps_[i], lamp[0], lamp[1], lamp[2]);
    }
}

void SceneRenderer::set_street_lights(const Vec3& eye, const Vec3& target, std::span<const TrackLamp> lamps,
                                      bool daylight) {
    const Vec3 aim = target - eye;
    const Vec3 forward = aim * (1.0f / std::max(length(aim), 0.001f));
    const auto priority = [&](const TrackLamp& lamp) {
        const Vec3 offset = lamp.position - eye;
        const float d = length(offset);
        const float view = dot(offset, forward) / std::max(d, 0.001f);
        // Keep lights near the scoped surface as well as lights immediately by the camera.
        return std::max(d - lamp.radius, 0.0f) * (view >= 0.0f ? 1.4f - 0.68f * view : 2.0f);
    };
    const auto end = std::partial_sort_copy(lamps.begin(), lamps.end(), street_lamps_.begin(), street_lamps_.end(),
                                           [&](const TrackLamp& a, const TrackLamp& b) { return priority(a) < priority(b); });
    street_lamp_count_ = std::size_t(end - street_lamps_.begin());
    std::array<std::array<float, 4>, kStreetLampLimit> sources{};
    std::array<Vec3, kStreetLampLimit> colours{};
    for (std::size_t i = 0; i < street_lamp_count_; ++i) {
        const auto& lamp = street_lamps_[i];
        sources[i] = {lamp.position[0], lamp.position[1], lamp.position[2], lamp.radius * lamp.radius};
        colours[i] = lamp.colour;
    }
    glUseProgram(program_);
    glUniform1i(u_night_, !daylight);
    glUniform1i(u_island_daylight_, daylight);
    glUniform3f(u_eye_, eye[0], eye[1], eye[2]);
    glUniform1i(u_street_lamp_count_, int(street_lamp_count_));
    if (street_lamp_count_ != 0) {
        glUniform4fv(u_street_lamps_, GLsizei(street_lamp_count_), sources[0].data());
        glUniform3fv(u_street_colours_, GLsizei(street_lamp_count_), colours[0].data());
    }
}

GLuint SceneRenderer::texture_for(const std::string& shape, const std::vector<const SshFile*>& pools) {
    if (shape.empty()) return white_;
    std::vector<const SshFile*> all = pools;
    for (const SshFile& f : level_shapes_) all.push_back(&f);
    const auto ref = find_shape(all, shape);
    if (!ref) return white_;
    const SshFile* file = all[ref->file];
    const auto key = std::make_pair(file, ref->image);
    if (auto it = textures_.find(key); it != textures_.end()) return it->second;
    const SshImage& img = file->images[ref->image];
    unsigned scale = 1;
    std::vector<std::uint32_t> replacement;
    const bool file_shape = shape.size() == 4 && shape.find_first_not_of(
        "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_") == std::string::npos;
    if (!texture_override_dir_.empty() && ref->file >= pools.size() && file_shape)
        replacement = load_track_texture_override(texture_override_dir_ / (track_ + "-" + shape + ".png"), img, scale);
    GLuint id;
    glGenTextures(1, &id);
    glBindTexture(GL_TEXTURE_2D, id);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, GLsizei(img.width * scale), GLsizei(img.height * scale), 0, GL_RGBA,
                 GL_UNSIGNED_BYTE, replacement.empty() ? img.rgba.data() : replacement.data());
    filter_bound_texture(true);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
    // The painted horizon meets the lower edge of these sky textures.
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T,
                    shape == "jsky" || shape == "jsk1" ? GL_CLAMP_TO_EDGE : GL_REPEAT);
    textures_[key] = id;
    return id;
}

// Driving meshes have no normals. For every vertex of a Paint / Glass batch: the area-weighted normal of its
// own triangles, then averaged with the vertices sharing its position (across batches) whose normal lies within
// the crease angle, so curved panels shade smoothly while real edges (sills, spoilers, shut lines) stay hard.
// Triangle winding is not consistent in this data, so faces are first turned to point away from the mesh centre.
void smooth_vehicle_normals(SceneMesh& mesh) {
    Vec3 centre{};
    std::size_t count = 0;
    for (const auto& b : mesh.batches)
        for (const auto& v : b.vertices) centre += Vec3{v.pos[0], v.pos[1], v.pos[2]}, ++count;
    if (count == 0) return;
    centre = centre * (1.0f / float(count));
    struct Entry { MeshVertex* vertex; Vec3 own; };
    std::map<std::array<int, 3>, std::vector<Entry>> welded;
    for (auto& b : mesh.batches) {
        if (b.finish == VehicleFinish::Matte) continue;
        std::vector<Vec3> own(b.vertices.size());
        for (std::size_t i = 0; i + 2 < b.indices.size(); i += 3) {
            Vec3 p[3];
            for (int k = 0; k < 3; ++k) {
                const auto& v = b.vertices[b.indices[i + k]];
                p[k] = {v.pos[0], v.pos[1], v.pos[2]};
            }
            Vec3 face = cross(p[1] - p[0], p[2] - p[0]);   // length = twice the area: the weight
            if (dot(face, (p[0] + p[1] + p[2]) * (1.0f / 3.0f) - centre) < 0.0f) face = face * -1.0f;
            for (int k = 0; k < 3; ++k) own[b.indices[i + k]] += face;
        }
        for (std::size_t i = 0; i < b.vertices.size(); ++i) {
            const float len = length(own[i]);
            if (len < 1e-12f) continue;
            auto& v = b.vertices[i];
            const std::array<int, 3> key{int(std::lround(v.pos[0] * 500.0f)), int(std::lround(v.pos[1] * 500.0f)),
                                         int(std::lround(v.pos[2] * 500.0f))};
            welded[key].push_back({&v, own[i] * (1.0f / len)});
        }
    }
    constexpr float kCrease = 0.5f;   // cos 60 degrees
    for (auto& [_, group] : welded)
        for (const Entry& e : group) {
            Vec3 sum{};
            for (const Entry& other : group)
                if (dot(e.own, other.own) > kCrease) sum += other.own;
            const float len = length(sum);
            const Vec3 n = len > 1e-6f ? sum * (1.0f / len) : e.own;
            for (int k = 0; k < 3; ++k) e.vertex->normal[k] = n[k];
        }
}

bool is_water_surface(std::string_view shape) {
    for (std::string_view name : {"ocn1", "ocn2", "ocn3", "ocnt", "pwtr", "pwt2", "wat1"})
        if (shape == name) return true;
    return false;
}

void SceneRenderer::set_enhanced(bool on) {
    enhanced_ = on;
    glUseProgram(program_);
    glUniform1f(u_gloss_, on ? 1.7f : 1.0f);
}

void SceneRenderer::set_time(float seconds) const {
    glUseProgram(program_);
    glUniform1f(u_time_, seconds);
}

SceneRenderer::Handle SceneRenderer::upload(const SceneMesh& mesh, const std::vector<const SshFile*>& extra_shapes) {
    GpuMesh gm;
    for (const MeshBatch& b : mesh.batches) {
        if (b.indices.empty()) continue;
        GpuBatch g{};
        glGenVertexArrays(1, &g.vao);
        glBindVertexArray(g.vao);
        glGenBuffers(1, &g.vbo);
        glBindBuffer(GL_ARRAY_BUFFER, g.vbo);
        glBufferData(GL_ARRAY_BUFFER, GLsizeiptr(b.vertices.size() * sizeof(MeshVertex)), b.vertices.data(), GL_STATIC_DRAW);
        glGenBuffers(1, &g.ebo);
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, g.ebo);
        glBufferData(GL_ELEMENT_ARRAY_BUFFER, GLsizeiptr(b.indices.size() * 4), b.indices.data(), GL_STATIC_DRAW);
        glEnableVertexAttribArray(0);
        glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, sizeof(MeshVertex), reinterpret_cast<void*>(offsetof(MeshVertex, pos)));
        glEnableVertexAttribArray(1);
        glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, sizeof(MeshVertex), reinterpret_cast<void*>(offsetof(MeshVertex, uv)));
        glEnableVertexAttribArray(2);
        glVertexAttribPointer(2, 4, GL_UNSIGNED_BYTE, GL_TRUE, sizeof(MeshVertex), reinterpret_cast<void*>(offsetof(MeshVertex, rgba)));
        glEnableVertexAttribArray(4);
        glVertexAttribPointer(4, 3, GL_FLOAT, GL_FALSE, sizeof(MeshVertex), reinterpret_cast<void*>(offsetof(MeshVertex, normal)));
        glEnableVertexAttribArray(3);
        glVertexAttribPointer(3, 1, GL_FLOAT, GL_FALSE, sizeof(MeshVertex), reinterpret_cast<void*>(offsetof(MeshVertex, sun)));
        g.count = GLsizei(b.indices.size());
        g.texture = texture_for(b.shape, extra_shapes);
        g.alpha_test = b.alpha_test;
        g.translucent = b.translucent;
        g.fogged = b.fogged;
        g.sand = b.shape == "sand" || b.shape == "osnd";
        g.sensor_laser = b.shape == "las2" && track_ == "uw_mis11";
        g.finish = b.finish;
        g.sky_motion = b.shape == "jcld" ? 1 : b.shape == "ocn1" ? 2 : b.shape == "sky4" ? 3 : 0;
        g.reflection_normal = b.reflection_normal;
        g.water_surface = is_water_surface(b.shape) && g.sky_motion == 0;
        if (g.sensor_laser) g.translucent = true;
        gm.batches.push_back(g);
    }
    meshes_.push_back(std::move(gm));
    return {meshes_.size() - 1};
}
void SceneRenderer::draw_sky(Handle h, const Mat4& view_projection, const Vec3& eye, float elapsed) const {
    Mat4 model = identity();
    model[12] = eye[0];
    model[13] = eye[1];
    model[14] = eye[2];
    if (track_ == "junglea_mis13a") {
        glUseProgram(program_);
        glUniform1i(u_sky_pass_, 1);
        glUniform1f(u_sky_time_, elapsed);
        draw(h, view_projection, model, false);
        glUniform1i(u_sky_pass_, 0);
    } else {
        // The time only drives the scrolling cloud layer. The sky keeps the scene's ambient tint here;
        // whether the original tints it is not settled.
        glUseProgram(program_);
        glUniform1f(u_sky_time_, elapsed);
        draw(h, view_projection, model, false);
    }
    glClear(GL_DEPTH_BUFFER_BIT);
}

void SceneRenderer::upload_pickups(const std::map<std::string_view, SceneMesh>& meshes) {
    for (const auto& [kind, mesh] : meshes) pickup_meshes_.emplace(kind, upload(mesh));
}

bool SceneRenderer::draw_pickup(std::string_view kind, const Mat4& view_projection, const Vec3& position,
                                float time) const {
    if (kind == "torpedo" || kind == "remote_torpedo") kind = "missiles";
    const auto pickup = pickup_meshes_.find(kind);
    if (pickup == pickup_meshes_.end()) return false;
    const float phase = time * 1.35f;
    draw(pickup->second, view_projection, quat_trans_to_mat({0, std::sin(phase), 0, std::cos(phase)}, position));
    return true;
}

bool SceneRenderer::draw_projectile(const Projectile& projectile, const Mat4& view_projection) const {
    const bool torpedo = projectile.kind == SecondaryKind::Torpedoes ||
                         projectile.kind == SecondaryKind::RemoteTorpedoes;
    if (!torpedo && projectile.kind != SecondaryKind::Rockets && projectile.kind != SecondaryKind::Missiles)
        return false;
    const float speed = length(projectile.vel);
    if (speed < 1e-4f) return true;
    const Vec3 axis = projectile.vel * (1.0f / speed);
    Vec3 right = cross(Vec3{0, 1, 0}, axis);
    if (length(right) < 0.01f) right = cross(Vec3{0, 0, 1}, axis);
    right = right * (1.0f / length(right));
    const Vec3 up = cross(axis, right);
    const auto& p = projectile.pos;
    const Mat4 pose{right[0], right[1], right[2], 0, up[0], up[1], up[2], 0,
                    axis[0], axis[1], axis[2], 0, p[0], p[1], p[2], 1};
    draw(projectile_meshes_[torpedo ? 1 : 0], view_projection, pose);
    return true;
}

void SceneRenderer::upload_track_props(std::span<const TrackSmackable> props) {
    track_props_.reserve(props.size());
    for (const auto& source : props) {
        auto& prop = track_props_.emplace_back(Prop{{upload(source.intact.mesh), source.intact.pose}, {}, source.glass});
        for (const auto& piece : source.debris) prop.debris.push_back({upload(piece.mesh), piece.pose});
        if (prop.debris.empty() && !prop.glass) prop.debris.push_back(prop.intact);
    }
}

void SceneRenderer::draw_track_props(const Mat4& view_projection, std::span<const TrackPropImpact> impacts) const {
    for (std::size_t i = 0; i < track_props_.size(); ++i) {
        const auto& prop = track_props_[i];
        const auto& impact = impacts[i];
        if (impact.age < 0) {
            draw(prop.intact.mesh, view_projection, prop.intact.pose);
            continue;
        }
        if (impact.age >= 1.45f) continue;
        const float drift = (1.0f - std::exp(-2.7f * impact.age)) / 2.7f;
        const Vec3 lateral = cross(Vec3{0, 1, 0}, impact.direction);
        for (std::size_t j = 0; j < prop.debris.size(); ++j) {
            const auto& piece = prop.debris[j];
            const float spread = float((i * 3 + j * 13) % 11) / 5.0f - 1.0f;
            const float speed = std::clamp(impact.speed * 0.42f, 2.5f, 16.0f);
            const Vec3 slide = (impact.direction * speed + lateral * (spread * 6.0f)) * drift;
            const float lift = std::max(-0.35f, impact.age * (3.0f + spread) - 4.9f * impact.age * impact.age);
            const float angle = impact.age * (3.0f + spread * 2.3f);
            const float sn = std::sin(0.5f * angle);
            Mat4 pose = piece.pose;
            const Vec3 origin{pose[12], pose[13], pose[14]};
            pose[12] = pose[13] = pose[14] = 0;
            const Mat4 spin = quat_trans_to_mat({sn * lateral[0], 0, sn * lateral[2], std::cos(0.5f * angle)},
                                                origin + slide + Vec3{0, lift, 0});
            draw(piece.mesh, view_projection, mul(spin, pose));
        }
    }
}

void SceneRenderer::draw_lamp_glows(const Mat4& view_projection, const Vec3& eye, const Vec3& target,
                                    const Vec3& up, std::span<const Vec3> water_lamps) const {
    if (!lighting_ || (lamp_count_ == 0 && street_lamp_count_ == 0 && water_lamps.empty())) return;
    const Mat4 view = drive_view_matrix(eye, target, up);
    const Vec3 right{view[0], view[4], view[8]};
    const Vec3 vertical{view[1], view[5], view[9]};
    const auto& quad = meshes_[lamp_glow_.id].batches.front();
    glUseProgram(program_);
    glUniform1i(u_lamp_glow_, 1);
    glEnable(GL_DEPTH_TEST);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE);
    glDepthMask(GL_FALSE);
    glBindVertexArray(quad.vao);
    const auto draw_glow = [&](const Vec3& lamp, float radius, float cutoff) {
        const float distance = length(lamp - eye);
        if (distance >= cutoff || distance < 0.4f || radius <= 0.0f) return;
        const Vec3 center = lamp + (eye - lamp) * (0.13f / distance);
        const Vec3 x = right * radius, y = vertical * radius;
        const Mat4 panel{x[0], x[1], x[2], 0, y[0], y[1], y[2], 0, 0, 0, 1, 0,
                         center[0], center[1], center[2], 1};
        const Mat4 mvp = mul(view_projection, panel);
        glUniformMatrix4fv(u_mvp_, 1, GL_FALSE, mvp.data());
        glDrawElements(GL_TRIANGLES, quad.count, GL_UNSIGNED_INT, nullptr);
    };
    for (std::size_t i = 0; i < lamp_count_; ++i) draw_glow(closest_lamps_[i], 1.1f, 125.0f);
    for (std::size_t i = 0; i < street_lamp_count_; ++i) {
        const auto& lamp = street_lamps_[i];
        const float size = std::max(lamp.halo_size, lamp.spike_size);
        if (size <= 0.0f) continue;
        const auto& halo = lamp.halo_colour;
        const auto& spike = lamp.spike_colour;
        glUniform4f(u_glare_halo_, halo[0], halo[1], halo[2], lamp.halo_size / size);
        glUniform4f(u_glare_spike_, spike[0], spike[1], spike[2], lamp.spike_size / size);
        draw_glow(lamp.position, size * 0.88f, 205.0f);
    }
    if (!water_lamps.empty()) {
        glUniform4f(u_glare_halo_, 0.14f, 0.53f, 1.0f, 1.0f);
        glUniform4f(u_glare_spike_, 0.04f, 0.18f, 0.50f, 0.49f);
        for (const Vec3& lamp : water_lamps) draw_glow(lamp, 1.15f, 128.0f);
    }
    glUniform1i(u_lamp_glow_, 0);
    glDepthMask(GL_TRUE);
    glDisable(GL_BLEND);
}

void SceneRenderer::draw(Handle h, const Mat4& view_projection, const Mat4& model, bool world_lighting,
                         float min_view_depth, float underlay_near) const {
    const Mat4 mvp = mul(view_projection, model);
    glUseProgram(program_);
    glUniformMatrix4fv(u_mvp_, 1, GL_FALSE, mvp.data());
    glUniformMatrix4fv(u_model_, 1, GL_FALSE, model.data());
    glUniform1i(u_light_enabled_, world_lighting && lighting_);
    glUniform1f(u_min_view_depth_, min_view_depth);
    glUniform1f(u_underlay_near_, underlay_near);
    glUniform1f(u_sun_, sun_world_ && h.id == sun_world_->id ? 1.0f : object_sun_);
    const GLint alpha_ref = glGetUniformLocation(program_, "u_alpha_ref");
    glActiveTexture(GL_TEXTURE0);
    glEnable(GL_DEPTH_TEST);
    // Opaque (and alpha-tested cutout) first with depth writes on, then blended
    // translucent (water, glass, particle sheets) with depth writes off, preserving
    // upload order within each pass. Previously every batch drew opaque with a single
    // 0.4 cutout, so translucent water/glass occluded like rock and cutout foliage
    // either leaked or punched holes depending on its texel alpha.
    const GpuMesh& mesh = meshes_[h.id];
    for (int pass = 0; pass < 2; ++pass) {
        for (const GpuBatch& b : mesh.batches) {
            if ((b.translucent ? 1 : 0) != pass) continue;
            glBindTexture(GL_TEXTURE_2D, b.texture);
            glBindVertexArray(b.vao);
            glUniform1f(u_fogged_, b.fogged ? 1.0f : 0.0f);
            glUniform1i(u_sensor_laser_, b.sensor_laser);
            glUniform1i(u_sky_motion_, b.sky_motion);
            glUniform1i(u_vehicle_finish_, static_cast<int>(b.finish));
            glUniform1i(u_surface_water_, enhanced_ && b.water_surface && track_ != "uw_mis11");
            if (b.finish == VehicleFinish::Glass) {
                const Vec3 n = transform_point(model, b.reflection_normal) - Vec3{model[12], model[13], model[14]};
                glUniform3f(u_glass_normal_, n[0], n[1], n[2]);
            }
            if (water_textures_[0]) {
                const bool receives_caustics = b.fogged && !b.translucent;
                glUniform1i(u_water_surface_, b.sand ? 2 : int(receives_caustics));
            }
            if (b.translucent) {
                glEnable(GL_BLEND);
                glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
                glDepthMask(GL_FALSE);
                // Tinted glass/water blends whole; only opaque cutout foliage discards.
                glUniform1f(alpha_ref, 0.02f);
            } else {
                glDisable(GL_BLEND);
                glDepthMask(GL_TRUE);
                glUniform1f(alpha_ref, b.alpha_test ? 0.5f : 0.0f);
            }
            // Cut-out foliage and fences under MSAA: coverage smooths the 0.5 contour.
            const bool cutout = gl::alpha_to_coverage() && b.alpha_test && !b.translucent;
            glUniform1i(u_cutout_, cutout);
            if (cutout) glEnable(GL_SAMPLE_ALPHA_TO_COVERAGE);
            else glDisable(GL_SAMPLE_ALPHA_TO_COVERAGE);
            glDrawElements(GL_TRIANGLES, b.count, GL_UNSIGNED_INT, nullptr);
        }
    }
    glDisable(GL_SAMPLE_ALPHA_TO_COVERAGE);
    glUniform1i(u_cutout_, 0);
    glUniform1i(u_surface_water_, 0);
    glDisable(GL_BLEND);
    glDepthMask(GL_TRUE);
}

}  // namespace nf::driving

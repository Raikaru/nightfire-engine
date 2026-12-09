#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "core/math.hpp"
#include "render/gl.hpp"

namespace nf {
class MissionSystem;
class Player;
class StringTable;
namespace drone { class DroneSystem; }
namespace ui { class Renderer; class TextRenderer; }
}

namespace nf::app {

// One labelled point of the F9 world overlay (lights, start points, NPC and pickup placements).
struct DebugMarker {
    enum class Shape { Cross, Sphere, Post };
    Vec3 position{};
    float size = 0.25f;      // Cross: arm length. Sphere: radius. Post: height (drawn downwards from position).
    Vec3 color{1, 1, 1};
    Shape shape = Shape::Cross;
    float yaw = 0;           // Post: facing arrow
    std::string label;       // empty = no text
};

namespace marker {
inline constexpr Vec3 kMapLight{1.0f, 0.85f, 0.3f};   // tinted by the light's own colour where it has one
inline constexpr Vec3 kLiveLight{1.0f, 1.0f, 1.0f};
inline constexpr Vec3 kStart{0.4f, 1.0f, 0.45f};
inline constexpr Vec3 kNpc{1.0f, 0.5f, 0.3f};
inline constexpr Vec3 kSpawner{1.0f, 0.3f, 0.8f};
inline constexpr Vec3 kPickup{0.35f, 0.75f, 1.0f};
}  // namespace marker

// Read-only diagnostics for the on-foot campaign.
class SpDebugOverlay {
public:
    SpDebugOverlay() = default;
    ~SpDebugOverlay();
    SpDebugOverlay(const SpDebugOverlay&) = delete;
    SpDebugOverlay& operator=(const SpDebugOverlay&) = delete;

    void draw_collision(const drone::DroneSystem& drones, const Mat4& view_projection);
    // Wireframes for `markers`, drawn over the scene. Labels of the nearest ones are kept for draw_marker_labels.
    void draw_markers(std::span<const DebugMarker> markers, const Mat4& view_projection, const Vec3& eye);
    void draw_marker_labels(ui::Renderer& ui, ui::TextRenderer& text);
    static void draw_marker_legend(ui::Renderer& ui, ui::TextRenderer& text, bool below_collision_legend);
    static void draw_mission(ui::Renderer& ui, ui::TextRenderer& text, const StringTable& strings,
                             std::uint32_t level, const MissionSystem* mission, const Player* player = nullptr);
    static void draw_collision_legend(ui::Renderer& ui, ui::TextRenderer& text);

private:
    struct Vertex {
        Vec3 position;
        Vec3 color;
    };
    void capsule(const Vec3& a, const Vec3& b, float radius, const Vec3& color);
    void flush(const Mat4& view_projection);
    struct Label {
        float x, y, distance;   // normalised device x / y
        Vec3 color;
        std::string text;
    };
    std::vector<Label> labels_;

    std::vector<Vertex> lines_;
    GLuint program_ = 0, vao_ = 0, vbo_ = 0;
    GLint vp_ = -1;
};

}  // namespace nf::app

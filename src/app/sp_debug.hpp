#pragma once

#include <cstdint>
#include <vector>

#include "core/math.hpp"
#include "render/gl.hpp"

namespace nf {
class MissionSystem;
class StringTable;
namespace drone { class DroneSystem; }
namespace ui { class Renderer; class TextRenderer; }
}

namespace nf::app {

// Read-only diagnostics for the on-foot campaign.
class SpDebugOverlay {
public:
    SpDebugOverlay() = default;
    ~SpDebugOverlay();
    SpDebugOverlay(const SpDebugOverlay&) = delete;
    SpDebugOverlay& operator=(const SpDebugOverlay&) = delete;

    void draw_collision(const drone::DroneSystem& drones, const Mat4& view_projection);
    static void draw_mission(ui::Renderer& ui, ui::TextRenderer& text, const StringTable& strings,
                             std::uint32_t level, const MissionSystem* mission);
    static void draw_collision_legend(ui::Renderer& ui, ui::TextRenderer& text);

private:
    struct Vertex {
        Vec3 position;
        Vec3 color;
    };
    void capsule(const Vec3& a, const Vec3& b, float radius, const Vec3& color);

    std::vector<Vertex> lines_;
    GLuint program_ = 0, vao_ = 0, vbo_ = 0;
    GLint vp_ = -1;
};

}  // namespace nf::app

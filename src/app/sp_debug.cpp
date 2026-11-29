#include "app/sp_debug.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <numbers>
#include <string>
#include <utility>

#include "assets/strings.hpp"
#include "game/drone_move.hpp"
#include "game/drone_system.hpp"
#include "game/mission.hpp"
#include "ui/text.hpp"

namespace nf::app {
namespace {

constexpr Vec3 kEnemy{1.0f, 0.35f, 0.23f};
constexpr Vec3 kAlly{0.33f, 0.91f, 1.0f};
constexpr Vec3 kNeutral{1.0f, 0.86f, 0.4f};
constexpr ui::TextStyle kSmall{.font = 2, .drop_shadow = true, .scale_x = 0.82f, .scale_y = 0.82f};

const char* state_name(MissionSystem::State state) {
    using enum MissionSystem::State;
    switch (state) {
    case Playing: return "Playing";
    case Succeeded: return "Succeeded";
    case Failed: return "Failed";
    case Done: return "Done";
    }
    return "?";
}

const char* state_name(ObjectiveState state) {
    using enum ObjectiveState;
    switch (state) {
    case Announce: return "Pending";
    case WaitSecond: return "Waiting for switch";
    case Monitored: return "Monitored";
    case DoneShown: return "Announced";
    case Done: return "Complete";
    case Failed: return "Failed";
    }
    return "?";
}

}  // namespace

SpDebugOverlay::~SpDebugOverlay() {
    if (vbo_) gl::glDeleteBuffers(1, &vbo_);
    if (vao_) gl::glDeleteVertexArrays(1, &vao_);
    if (program_) gl::glDeleteProgram(program_);
}

void SpDebugOverlay::capsule(const Vec3& a, const Vec3& b, float radius, const Vec3& color) {
    const Vec3 segment = a - b;
    const float height = length(segment);
    const Vec3 axis = height > 1e-5f ? segment * (1.0f / height) : Vec3{0, 1, 0};
    const Vec3 tangent = cross(axis, std::abs(axis[1]) < 0.9f ? Vec3{0, 1, 0} : Vec3{0, 0, 1});
    const Vec3 u = tangent * (radius / length(tangent));
    const Vec3 v = cross(axis, u);
    const auto line = [&](const Vec3& from, const Vec3& to) {
        lines_.push_back({from, color});
        lines_.push_back({to, color});
    };
    constexpr float pi = std::numbers::pi_v<float>;
    constexpr int sides = 12;
    const auto rim = [&](int step) {
        const float t = step * (2 * pi / sides);
        return u * std::cos(t) + v * std::sin(t);
    };
    for (int i = 0; i < sides; ++i) {
        const Vec3 start = rim(i), end = rim(i + 1);
        line(a + start, a + end);
        line(b + start, b + end);
        if (i % (sides / 4) == 0) line(a + start, b + start);
    }
    for (const Vec3& radial : {u, v}) {
        Vec3 cap_a = radial, cap_b = radial;
        for (int i = 1; i <= sides / 2; ++i) {
            const float t = i * (2 * pi / sides);
            const Vec3 r = radial * std::cos(t), h = axis * (radius * std::sin(t));
            line(a + cap_a, a + r + h);
            line(b + cap_b, b + r - h);
            cap_a = r + h;
            cap_b = r - h;
        }
    }
}

void SpDebugOverlay::draw_collision(const drone::DroneSystem& drones, const Mat4& view_projection) {
    lines_.clear();
    for (const auto& d : drones.drones()) {
        if (!d->alive() || d->hidden) continue;
        const CylinderQuery volume = drone::movement_capsule(*d);
        const Vec3& color = d->side == drone::kSideEnemy ? kEnemy
                            : d->side == drone::kSideFriend ? kAlly : kNeutral;
        capsule(volume.a, volume.b, volume.radius, color);
    }
    if (lines_.empty()) return;

    using namespace gl;
    if (!program_) {
        program_ = compile_program(R"(#version 330 core
            layout(location = 0) in vec3 a_pos;
            layout(location = 1) in vec3 a_color;
            uniform mat4 u_vp;
            out vec3 color;
            void main() {
                gl_Position = u_vp * vec4(a_pos, 1.0);
                color = a_color;
            }
        )", R"(#version 330 core
            in vec3 color;
            out vec4 pixel;
            void main() { pixel = vec4(color, 1.0); }
        )");
        if (!program_) return;
        vp_ = glGetUniformLocation(program_, "u_vp");
        glGenVertexArrays(1, &vao_);
        glGenBuffers(1, &vbo_);
        glBindVertexArray(vao_);
        glBindBuffer(GL_ARRAY_BUFFER, vbo_);
        glEnableVertexAttribArray(0);
        glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, sizeof(Vertex), nullptr);
        glEnableVertexAttribArray(1);
        glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, sizeof(Vertex),
                              reinterpret_cast<const void*>(offsetof(Vertex, color)));
    }
    // Draw over the world and viewmodel so even fully occluded NPCs are visible.
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_BLEND);
    glUseProgram(program_);
    glUniformMatrix4fv(vp_, 1, GL_FALSE, view_projection.data());
    glBindVertexArray(vao_);
    glBindBuffer(GL_ARRAY_BUFFER, vbo_);
    glBufferData(GL_ARRAY_BUFFER, GLsizeiptr(lines_.size() * sizeof(Vertex)), lines_.data(), GL_STREAM_DRAW);
    glDrawArrays(GL_LINES, 0, GLsizei(lines_.size()));
}

void SpDebugOverlay::draw_collision_legend(ui::Renderer& ui, ui::TextRenderer& text) {
    constexpr std::pair<std::string_view, std::uint32_t> labels[] = {
        {"F8  NPC movement collision", kSmall.color}, {"Enemy", 0x802D1D80},
        {"Ally", 0x2B748080}, {"Neutral", 0x806E3380},
    };
    constexpr float left = 16, gap = 10;
    float width = 6;
    for (const auto& [label, color] : labels) width += text.measure(label, kSmall).width + gap;
    ui.fill({left, 11, width, 22}, {7, 12, 17, 110});
    float x = left + 8;
    auto style = kSmall;
    for (const auto& [label, color] : labels) {
        style.color = color;
        x += text.draw(x, 25, label, style).width + gap;
    }
}

void SpDebugOverlay::draw_mission(ui::Renderer& ui, ui::TextRenderer& text, const StringTable& strings,
                                  std::uint32_t level, const MissionSystem* mission) {
    std::vector<std::string> rows;
    char info[96];
    std::snprintf(info, sizeof(info), "Map %08X   %s", level,
                  mission ? state_name(mission->state()) : "No mission state");
    rows.emplace_back(info);
    if (mission) {
        if (const auto* scene = mission->skippable_cutscene()) {
            std::snprintf(info, sizeof(info), "Cutscene %08X   %.1f s", scene->id(), scene->time() / 60.0f);
            rows.emplace_back(info);
        }
        if (const auto pending = mission->pending_level()) {
            std::snprintf(info, sizeof(info), "Next map %08X", pending);
            rows.emplace_back(info);
        }
        if (const auto channel = mission->exit_channel()) {
            std::snprintf(info, sizeof(info), "Exit switch %u=%d", unsigned(channel), int(mission->channel(channel)));
            rows.emplace_back(info);
        }
        const auto objectives = mission->objectives();
        if (objectives.empty()) rows.emplace_back("No objectives on this map");
        for (const auto& objective : objectives) {
            const auto& def = objective.def;
            const auto label = strings.label(def.label);
            if (label.empty()) {
                std::snprintf(info, sizeof(info), "Objective %08X", def.label);
                rows.emplace_back(info);
            } else {
                rows.emplace_back(label);
            }
            std::string status = state_name(objective.state);
            if (def.channel != 0) {
                status += "   CH " + std::to_string(def.channel) + "=" + (mission->channel(def.channel) ? "1" : "0");
                if (def.inverted()) status += " (inverted)";
            }
            if (def.channel2 != 0 && def.channel2 != 255) {
                status += "   Announce " + std::to_string(def.channel2) + "=" +
                          (mission->channel(def.channel2) ? "1" : "0");
            }
            rows.push_back("  " + status);
        }
        std::string active = "Set switches";
        for (std::uint16_t ch = 1; ch < 256; ++ch) {
            if (!mission->channel(ch)) continue;
            if (active.size() > 43) {
                rows.push_back(active);
                active = "    ";
            }
            active += " " + std::to_string(ch);
        }
        if (active == "Set switches") active += "  None";
        rows.push_back(active);
    }
    constexpr float x = 16, y = 37;
    const float line = std::min(14.0f, (ui::kScreenH - y - 40) / float(rows.size()));
    auto style = kSmall;
    style.scale_y *= line / 14;
    float width = 235;
    for (const auto& row : rows) width = std::max(width, text.measure(row, style).width + 16);
    ui.fill({x, y, width, 25 + line * float(rows.size())}, {7, 12, 17, 110});
    text.draw(x + 8, y + 14, "F7  Mission state", kSmall);
    float row_y = y + 27;
    for (const auto& row : rows) {
        text.draw(x + 8, row_y, row, style);
        row_y += line;
    }
}

}  // namespace nf::app

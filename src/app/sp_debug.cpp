#include "app/sp_debug.hpp"

#include "game/player.hpp"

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

// Text colours are 0xRRGGBBAA with 0x80 as full scale.
constexpr std::uint32_t text_color(const Vec3& c) {
    const auto channel = [](float v) { return std::uint32_t(std::clamp(v, 0.0f, 1.0f) * 128.0f); };
    return channel(c[0]) << 24 | channel(c[1]) << 16 | channel(c[2]) << 8 | 0x80u;
}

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
    flush(view_projection);
}

void SpDebugOverlay::flush(const Mat4& view_projection) {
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

void SpDebugOverlay::draw_markers(std::span<const DebugMarker> markers, const Mat4& view_projection, const Vec3& eye) {
    constexpr float pi = std::numbers::pi_v<float>;
    constexpr float kLabelRange = 20.0f;
    constexpr std::size_t kMaxLabels = 48;
    lines_.clear();
    labels_.clear();
    const auto line = [&](const Vec3& from, const Vec3& to, const Vec3& color) {
        lines_.push_back({from, color});
        lines_.push_back({to, color});
    };
    for (const DebugMarker& m : markers) {
        const Vec3& p = m.position;
        switch (m.shape) {
        case DebugMarker::Shape::Cross:
            for (int axis = 0; axis < 3; ++axis) {
                Vec3 arm{};
                arm[std::size_t(axis)] = m.size;
                line(p - arm, p + arm, m.color);
            }
            break;
        case DebugMarker::Shape::Sphere: {
            constexpr int sides = 24;
            for (int plane = 0; plane < 3; ++plane) {
                const std::size_t u = std::size_t(plane), v = std::size_t((plane + 1) % 3);
                Vec3 previous = p;
                previous[u] += m.size;
                for (int i = 1; i <= sides; ++i) {
                    const float t = float(i) * (2 * pi / sides);
                    Vec3 next = p;
                    next[u] += m.size * std::cos(t);
                    next[v] += m.size * std::sin(t);
                    line(previous, next, m.color);
                    previous = next;
                }
            }
            for (int axis = 0; axis < 3; ++axis) {   // the centre, visible when the sphere is larger than the view
                Vec3 arm{};
                arm[std::size_t(axis)] = 0.12f;
                line(p - arm, p + arm, m.color);
            }
            break;
        }
        case DebugMarker::Shape::Post: {
            const Vec3 foot = p - Vec3{0, m.size, 0};
            const Vec3 ahead{std::sin(m.yaw), 0, std::cos(m.yaw)}, side{std::cos(m.yaw), 0, -std::sin(m.yaw)};
            line(foot, p, m.color);
            line(foot - side * 0.25f, foot + side * 0.25f, m.color);
            const Vec3 tip = p + ahead * 0.6f;
            line(p, tip, m.color);
            line(tip, tip - ahead * 0.18f + side * 0.12f, m.color);
            line(tip, tip - ahead * 0.18f - side * 0.12f, m.color);
            break;
        }
        }
        if (m.label.empty()) continue;
        const float distance = length(p - eye);
        if (distance > kLabelRange) continue;
        const Mat4& vp = view_projection;
        const float w = vp[3] * p[0] + vp[7] * p[1] + vp[11] * p[2] + vp[15];
        if (w < 0.05f) continue;
        const float x = (vp[0] * p[0] + vp[4] * p[1] + vp[8] * p[2] + vp[12]) / w;
        const float y = (vp[1] * p[0] + vp[5] * p[1] + vp[9] * p[2] + vp[13]) / w;
        if (std::abs(x) > 1.0f || std::abs(y) > 1.0f) continue;
        labels_.push_back({x, y, distance, m.color, m.label});
    }
    std::sort(labels_.begin(), labels_.end(), [](const Label& a, const Label& b) { return a.distance < b.distance; });
    // Nearest first; a label that would sit on top of a nearer one is dropped (its wireframe stays).
    std::vector<Label> kept;
    for (Label& label : labels_) {
        if (kept.size() == kMaxLabels) break;
        const float half_width = 0.012f * float(label.text.size());
        if (std::none_of(kept.begin(), kept.end(), [&](const Label& other) {
                return std::abs(other.y - label.y) < 0.055f &&
                       std::abs(other.x - label.x) < half_width + 0.012f * float(other.text.size());
            }))
            kept.push_back(std::move(label));
    }
    labels_ = std::move(kept);
    flush(view_projection);
}

void SpDebugOverlay::draw_marker_labels(ui::Renderer& ui, ui::TextRenderer& text) {
    const float width = ui.canvas_width(), left = (ui::kScreenW - width) * 0.5f;
    auto style = kSmall;
    style.scale_x = style.scale_y = 0.7f;
    style.align = ui::Align::Center;
    // Farthest first, so nearer labels end up on top.
    for (auto it = labels_.rbegin(); it != labels_.rend(); ++it) {
        style.color = text_color(it->color);
        const float x = left + (it->x * 0.5f + 0.5f) * width;
        const float y = (0.5f - it->y * 0.5f) * ui::kScreenH - 6.0f;
        text.draw(x, y, it->text, style);
    }
}

void SpDebugOverlay::draw_marker_legend(ui::Renderer& ui, ui::TextRenderer& text, bool below_collision_legend) {
    const std::pair<std::string_view, std::uint32_t> labels[] = {
        {"F9  World markers", kSmall.color}, {"Map light", text_color(marker::kMapLight)},
        {"Live light", text_color(marker::kLiveLight)}, {"Start", text_color(marker::kStart)},
        {"NPC", text_color(marker::kNpc)}, {"Spawner", text_color(marker::kSpawner)},
        {"Pickup", text_color(marker::kPickup)}, {"F10 kills the aimed-at NPC", kSmall.color},
    };
    constexpr float left = 16, gap = 10;
    const float top = below_collision_legend ? 35.0f : 11.0f;
    float width = 6;
    for (const auto& [label, color] : labels) width += text.measure(label, kSmall).width + gap;
    ui.fill({left, top, width, 22}, {7, 12, 17, 110});
    float x = left + 8;
    auto style = kSmall;
    for (const auto& [label, color] : labels) {
        style.color = color;
        x += text.draw(x, top + 14, label, style).width + gap;
    }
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
                                  std::uint32_t level, const MissionSystem* mission, const Player* player) {
    std::vector<std::string> rows;
    char info[96];
    std::snprintf(info, sizeof(info), "Map %08X   %s", level,
                  mission ? state_name(mission->state()) : "No mission state");
    rows.emplace_back(info);
    if (player) {
        // Where Bond is and what he is doing, so a report of a stuck spot can be located.
        std::snprintf(info, sizeof(info), "Bond %.1f, %.1f, %.1f   yaw %.0f   state %d", player->pos[0], player->pos[1],
                      player->pos[2], player->yaw * 57.29578f, int(player->substate));
        rows.emplace_back(info);
    }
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

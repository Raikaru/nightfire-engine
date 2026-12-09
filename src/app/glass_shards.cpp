#include "app/glass_shards.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>

namespace nf::app {
namespace {

constexpr float kMaxEdge = 0.22f;        // panes are a handful of large triangles; cut them down to this
constexpr std::size_t kMaxShards = 900;  // per pane
constexpr float kGravity = 9.8f;
constexpr std::size_t kMaxLanding = 140;  // shards per pane that collide and stay on the ground
constexpr float kRestSeconds = 20.0f;     // how long a landed shard lies there before fading

Vec3 normalised_or(const Vec3& v, const Vec3& fallback) {
    const float len = length(v);
    return len > 1e-6f ? v * (1.0f / len) : fallback;
}

}  // namespace

GlassShards::~GlassShards() {
    if (vbo_) gl::glDeleteBuffers(1, &vbo_);
    if (vao_) gl::glDeleteVertexArrays(1, &vao_);
    if (program_) gl::glDeleteProgram(program_);
}

void GlassShards::shatter(Level& level, const Placement& pane, const Vec3& from) {
    std::uniform_real_distribution<float> unit(0.0f, 1.0f);
    struct Triangle {
        Vec3 v[3];
    };
    std::vector<Triangle> pieces;
    const GfxMesh& mesh = level.mesh(pane.chunk, pane.model);
    for (const GfxBatch& batch : mesh.batches) {
        for (std::size_t i = 0; i + 2 < batch.indices.size(); i += 3) {
            Triangle t;
            for (int k = 0; k < 3; ++k) {
                const auto& p = batch.vertices[batch.indices[i + std::size_t(k)]].pos;
                t.v[k] = transform_point(pane.transform, {p[0], p[1], p[2]});
            }
            pieces.push_back(t);
        }
    }
    if (pieces.empty()) return;
    // Split the longest edge at a jittered point until every piece is small.
    for (std::size_t i = 0; i < pieces.size() && pieces.size() < kMaxShards; ++i) {
        for (;;) {
            Triangle& t = pieces[i];
            int longest = 0;
            float best = 0;
            for (int k = 0; k < 3; ++k) {
                const float edge = length(t.v[(k + 1) % 3] - t.v[k]);
                if (edge > best) best = edge, longest = k;
            }
            if (best <= kMaxEdge || pieces.size() >= kMaxShards) break;
            const Vec3 a = t.v[longest], b = t.v[(longest + 1) % 3], c = t.v[(longest + 2) % 3];
            const Vec3 mid = a + (b - a) * (0.35f + 0.3f * unit(rng_));
            t = {{a, mid, c}};
            pieces.push_back({{mid, b, c}});
        }
    }
    Vec3 middle{};
    for (const Triangle& t : pieces) middle = middle + (t.v[0] + t.v[1] + t.v[2]) * (1.0f / 3.0f);
    middle = middle * (1.0f / float(pieces.size()));
    const Vec3 away = normalised_or(middle - from, {0, 0, 1});
    // An even sample of the pieces gets collision; testing all of them would be several hundred rays a
    // tick for a single window.
    const std::size_t stride = std::max<std::size_t>(1, (pieces.size() + kMaxLanding - 1) / kMaxLanding);
    std::size_t index = 0;
    for (const Triangle& t : pieces) {
        Shard s;
        s.lands = index++ % stride == 0;
        s.centre = (t.v[0] + t.v[1] + t.v[2]) * (1.0f / 3.0f);
        for (int k = 0; k < 3; ++k) s.corner[k] = t.v[k] - s.centre;
        const Vec3 spread = normalised_or(s.centre - middle, {0, 1, 0});
        s.velocity = away * (0.6f + 1.8f * unit(rng_)) + spread * (0.3f + 0.9f * unit(rng_)) +
                     Vec3{unit(rng_) - 0.5f, 0.4f * unit(rng_), unit(rng_) - 0.5f} * 0.8f;
        s.axis = normalised_or({unit(rng_) - 0.5f, unit(rng_) - 0.5f, unit(rng_) - 0.5f}, {1, 0, 0});
        s.spin = 3.0f + 9.0f * unit(rng_);
        s.life = 1.1f + 0.9f * unit(rng_);
        shards_.push_back(s);
    }
}

void GlassShards::tick(float seconds) {
    for (Shard& s : shards_) {
        s.age += seconds;
        if (s.resting) continue;
        s.velocity[1] -= kGravity * seconds;
        const Vec3 next = s.centre + s.velocity * seconds;
        s.angle += s.spin * seconds;
        const auto hit = s.lands && ray_ ? ray_(s.centre, next) : std::nullopt;
        if (!hit) {
            s.centre = next;
            continue;
        }
        const Vec3& n = hit->normal;
        s.centre = hit->point + n * 0.012f;
        s.velocity = (s.velocity - n * (1.25f * dot(s.velocity, n))) * 0.35f;
        s.spin *= 0.5f;
        if (n[1] > 0.6f && length(s.velocity) < 0.9f) {
            // Lie flat where it stopped: keep the shard's shape as it was mid-tumble, pressed onto the surface.
            const float c = std::cos(s.angle), sn = std::sin(s.angle);
            for (Vec3& v : s.corner) {
                const Vec3 turned = v * c + cross(s.axis, v) * sn + s.axis * (dot(s.axis, v) * (1.0f - c));
                v = turned - n * dot(turned, n);
            }
            s.angle = s.spin = 0;
            s.velocity = {};
            s.resting = true;
            s.life = s.age + kRestSeconds;
        }
    }
    std::erase_if(shards_, [](const Shard& s) { return s.age >= s.life; });
}

void GlassShards::draw(const Mat4& view_projection) {
    if (shards_.empty()) return;
    using namespace gl;
    if (!program_) {
        program_ = compile_program(R"(#version 330 core
            layout(location = 0) in vec3 a_pos;
            layout(location = 1) in vec2 a_look;
            uniform mat4 u_vp;
            out vec2 look;
            void main() {
                gl_Position = u_vp * vec4(a_pos, 1.0);
                look = a_look;
            }
        )", R"(#version 330 core
            in vec2 look;
            out vec4 pixel;
            void main() { pixel = vec4(mix(vec3(0.42, 0.56, 0.62), vec3(1.25, 1.35, 1.4), look.x), look.y); }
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
        glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, sizeof(Vertex),
                              reinterpret_cast<const void*>(offsetof(Vertex, shade)));
    }
    vertices_.clear();
    const Vec3 light = normalised_or({0.35f, 0.8f, 0.45f}, {0, 1, 0});
    for (const Shard& s : shards_) {
        const float c = std::cos(s.angle), sn = std::sin(s.angle);
        Vec3 world[3];
        for (int k = 0; k < 3; ++k) {
            const Vec3& v = s.corner[k];
            world[k] = s.centre + v * c + cross(s.axis, v) * sn + s.axis * (dot(s.axis, v) * (1.0f - c));
        }
        // A shard flashes as it turns to face the light.
        const Vec3 normal = normalised_or(cross(world[1] - world[0], world[2] - world[0]), {0, 1, 0});
        // Glass lying on the ground is seen at a shallow angle against the floor: keep it subtle.
        const float shade = std::pow(std::abs(dot(normal, light)), 6.0f) * (s.resting ? 0.35f : 1.0f);
        const float alpha = (0.28f + 0.5f * shade) * std::min(1.0f, (s.life - s.age) * (s.resting ? 0.5f : 3.0f));
        for (const Vec3& p : world) vertices_.push_back({p, shade, alpha});
    }
    glEnable(GL_DEPTH_TEST);
    glDepthMask(GL_FALSE);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glDisable(GL_CULL_FACE);
    glUseProgram(program_);
    glUniformMatrix4fv(vp_, 1, GL_FALSE, view_projection.data());
    glBindVertexArray(vao_);
    glBindBuffer(GL_ARRAY_BUFFER, vbo_);
    glBufferData(GL_ARRAY_BUFFER, GLsizeiptr(vertices_.size() * sizeof(Vertex)), vertices_.data(), GL_STREAM_DRAW);
    glDrawArrays(GL_TRIANGLES, 0, GLsizei(vertices_.size()));
    glDepthMask(GL_TRUE);
    glDisable(GL_BLEND);
}

}  // namespace nf::app

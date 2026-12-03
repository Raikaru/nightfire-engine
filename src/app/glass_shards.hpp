#pragma once

#include <random>
#include <vector>

#include "assets/level.hpp"
#include "core/math.hpp"
#include "render/gl.hpp"

namespace nf::app {

// Flying glass for a pane broken by Break_Kill (type 2). The original turns the pane's triangles into
// shards (psiCreateShard) and lets them fall; this cuts the pane's mesh into small triangles, throws them
// away from the shooter and fades them out. Visual only: nothing here feeds back into the simulation.
class GlassShards {
public:
    GlassShards() = default;
    ~GlassShards();
    GlassShards(const GlassShards&) = delete;
    GlassShards& operator=(const GlassShards&) = delete;

    // `from`: where the breaking shot came from; the shards leave on the far side of the pane.
    void shatter(Level& level, const Placement& pane, const Vec3& from);
    void tick(float seconds);
    void draw(const Mat4& view_projection);
    bool empty() const { return shards_.empty(); }

private:
    struct Shard {
        Vec3 corner[3];   // relative to `centre`, unrotated
        Vec3 centre, velocity, axis;
        float angle = 0, spin = 0, age = 0, life = 1.5f;
    };
    struct Vertex {
        Vec3 position;
        float shade, alpha;
    };

    std::vector<Shard> shards_;
    std::vector<Vertex> vertices_;
    std::minstd_rand rng_{0x61A55};
    GLuint program_ = 0, vao_ = 0, vbo_ = 0;
    GLint vp_ = -1;
};

}  // namespace nf::app

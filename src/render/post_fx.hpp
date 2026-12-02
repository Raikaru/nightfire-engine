#pragma once

#include <array>
#include <span>
#include <vector>

#include "render/gl.hpp"

namespace nf {

// Enhanced-lighting post process (not in the original): the 3D scene renders into a floating-point
// target so the 2x overbright vertex colours (0xFF = ~2.0, see level_renderer.cpp) survive instead of
// clipping at white, then a bloom + filmic shoulder brings them back into display range. Colours stay
// in the game's display-referred space; everything at or below `shoulder` reaches the screen unchanged,
// so mid-tones match the classic path and only the former clipped range gains detail and glow.
struct PostFxSettings {
    bool bloom = true;
    bool ambient_occlusion = true;
    bool fxaa = true;                // post-process edge smoothing after tone mapping (catches what MSAA cannot)
    float exposure = 1.0f;
    float shoulder = 0.9f;           // values above this roll off towards 1.0
    float bloom_threshold = 0.85f;   // the brightest lit surfaces and everything the 8-bit path clipped
    float bloom_strength = 0.6f;
    float ao_radius = 0.45f;         // world units (about metres)
    float ao_strength = 0.5f;
    float ao_fade_start = 25.0f;     // view distance where AO starts to fade ...
    float ao_fade_end = 45.0f;       // ... and is gone (fogged distance should not darken)
};

class PostFx {
public:
    // Pixel rectangle in GL window coordinates (origin bottom left).
    struct Rect {
        int x = 0, y = 0, w = 0, h = 0;
    };

    // `msaa_samples`: multisampling of the scene target (0 = none); the window's own samples no longer
    // apply to the 3D scene once it is drawn off screen.
    explicit PostFx(int msaa_samples = 0);
    ~PostFx();
    PostFx(const PostFx&) = delete;
    PostFx& operator=(const PostFx&) = delete;

    PostFxSettings settings;

    // Binds the scene target (recreated when the size changes) and clears it to black. Everything drawn
    // until end() lands in it; viewport, scissor and clears work as on the back buffer.
    void begin(int width, int height);
    // Screen-space ambient occlusion from the depth drawn so far, multiplied into the scene colour.
    // Call after the world is drawn and before the depth buffer is cleared for the viewmodel.
    // `fovy`/`near_plane`/`far_plane` are those of the projection the view was drawn with.
    // `occluders`: spheres in VIEW space (xyz centre, w radius) standing in for characters, which are drawn
    // after this pass; each darkens the world around it analytically, giving soft contact shadows under feet.
    // At most kMaxOccluders are used.
    static constexpr std::size_t kMaxOccluders = 32;
    void ambient_occlusion(const Rect& view, float fovy, float near_plane, float far_plane,
                           std::span<const std::array<float, 4>> occluders = {});
    // Resolves, blooms and tone-maps `view` into the framebuffer that was bound at begin(), and rebinds it.
    void end(const Rect& view);

private:
    struct Target {
        GLuint fbo = 0, texture = 0;
        int w = 0, h = 0;
    };

    void resize(int width, int height);
    void release();
    Target make_target(int w, int h, GLint internal_format, GLenum format, GLenum type);
    void fullscreen(GLuint program, const Target* target);
    struct Saved {
        GLboolean scissor;
        GLint box[4];
        GLint viewport[4];
    };
    Saved save_state() const;
    void restore_state(const Saved& s) const;

    int samples_ = 0;
    int width_ = 0, height_ = 0;
    GLint output_fbo_ = 0;

    GLuint scene_fbo_ = 0;                   // what the scene draws into (multisampled when samples_ > 0)
    GLuint scene_color_rb_ = 0, scene_depth_rb_ = 0;
    Target resolve_;                         // single-sample colour (the scene target itself without MSAA)
    GLuint resolve_depth_ = 0;               // depth texture of resolve_ when it is the scene target
    Target depth_copy_;                      // depth snapshot the AO pass samples
    Target ao_, ao_blur_;
    Target ldr_;                             // tone-mapped frame the FXAA pass reads
    std::vector<Target> bloom_;              // half resolution downwards

    GLuint vao_ = 0;
    GLuint prefilter_ = 0, down_ = 0, up_ = 0, composite_ = 0, ao_program_ = 0, ao_blur_program_ = 0,
           ao_apply_ = 0, fxaa_ = 0;
};

}  // namespace nf

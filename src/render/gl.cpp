#include "render/gl.hpp"

#include <SDL3/SDL.h>

#include <cstdio>
#include <cstdlib>

namespace nf::gl {

#define NF_GL_DEFINE(type, name) type name = nullptr;
NF_GL_FUNCS(NF_GL_DEFINE)
#undef NF_GL_DEFINE

bool load() {
#define NF_GL_LOAD(type, name)                                           \
    name = reinterpret_cast<type>(SDL_GL_GetProcAddress(#name));         \
    if (!name) {                                                         \
        std::fprintf(stderr, "missing GL function %s\n", #name);         \
        return false;                                                    \
    }
    NF_GL_FUNCS(NF_GL_LOAD)
#undef NF_GL_LOAD
    return true;
}

namespace {
int g_texture_filtering = 0;
bool g_alpha_to_coverage = false;
}

namespace {
std::filesystem::path g_texture_mod_dir;
}

void set_texture_mod_dir(const std::filesystem::path& dir) { g_texture_mod_dir = dir; }
const std::filesystem::path& texture_mod_dir() {
    static const std::filesystem::path from_env = [] {
        const char* dir = std::getenv("NIGHTFIRE_TEXTURE_OVERRIDES");
        return dir && *dir ? std::filesystem::path(dir) : std::filesystem::path();
    }();
    return from_env.empty() ? g_texture_mod_dir : from_env;
}

namespace {
bool g_enhanced_pass = false;
}
void set_enhanced_pass(bool on) { g_enhanced_pass = on; }
bool enhanced_pass() { return g_enhanced_pass; }

void set_alpha_to_coverage(bool on) { g_alpha_to_coverage = on; }
bool alpha_to_coverage() { return g_alpha_to_coverage; }

void set_texture_filtering(int level) { g_texture_filtering = level < 0 ? 0 : level > 16 ? 16 : level; }
int texture_filtering() { return g_texture_filtering; }

void filter_bound_texture(bool always_mipmapped) {
    constexpr GLenum kMaxAnisotropy = 0x84FE, kDriverMaxAnisotropy = 0x84FF;   // EXT_texture_filter_anisotropic
    const bool mips = always_mipmapped || g_texture_filtering >= 1;
    if (mips) glGenerateMipmap(GL_TEXTURE_2D);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, mips ? GL_LINEAR_MIPMAP_LINEAR : GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    if (mips && g_texture_filtering >= 2) {
        static const float driver_max = [] {
            float value = 0;
            glGetFloatv(kDriverMaxAnisotropy, &value);
            if (glGetError() != GL_NO_ERROR) value = 0;   // extension absent: stay trilinear
            return value;
        }();
        if (driver_max >= 2.0f)
            glTexParameterf(GL_TEXTURE_2D, kMaxAnisotropy, float(g_texture_filtering) < driver_max ? float(g_texture_filtering) : driver_max);
    }
}

namespace {

GLuint compile(GLenum type, const char* src) {
    GLuint s = glCreateShader(type);
    glShaderSource(s, 1, &src, nullptr);
    glCompileShader(s);
    GLint ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[2048];
        glGetShaderInfoLog(s, sizeof log, nullptr, log);
        std::fprintf(stderr, "shader: %s\n", log);
    }
    return s;
}

}  // namespace

GLuint compile_program(const char* vertex_src, const char* fragment_src) {
    GLuint program = glCreateProgram();
    glAttachShader(program, compile(GL_VERTEX_SHADER, vertex_src));
    glAttachShader(program, compile(GL_FRAGMENT_SHADER, fragment_src));
    glLinkProgram(program);
    GLint ok = 0;
    glGetProgramiv(program, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[2048];
        glGetProgramInfoLog(program, sizeof log, nullptr, log);
        std::fprintf(stderr, "link: %s\n", log);
    }
    return program;
}

}  // namespace nf::gl

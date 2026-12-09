#pragma once

#include <SDL3/SDL_opengl.h>

#include <filesystem>

namespace nf::gl {

// OpenGL 3.3 core entry points beyond GL 1.1, resolved through SDL after context creation.
#define NF_GL_FUNCS(X)                                                                                 \
    X(PFNGLCREATESHADERPROC, glCreateShader) X(PFNGLSHADERSOURCEPROC, glShaderSource)                  \
    X(PFNGLCOMPILESHADERPROC, glCompileShader) X(PFNGLGETSHADERIVPROC, glGetShaderiv)                  \
    X(PFNGLGETSHADERINFOLOGPROC, glGetShaderInfoLog) X(PFNGLCREATEPROGRAMPROC, glCreateProgram)        \
    X(PFNGLATTACHSHADERPROC, glAttachShader) X(PFNGLLINKPROGRAMPROC, glLinkProgram)                    \
    X(PFNGLGETPROGRAMIVPROC, glGetProgramiv) X(PFNGLGETPROGRAMINFOLOGPROC, glGetProgramInfoLog)        \
    X(PFNGLUSEPROGRAMPROC, glUseProgram) X(PFNGLDELETEPROGRAMPROC, glDeleteProgram)                  \
    X(PFNGLGETUNIFORMLOCATIONPROC, glGetUniformLocation)                                             \
    X(PFNGLUNIFORMMATRIX4FVPROC, glUniformMatrix4fv) X(PFNGLUNIFORM1IPROC, glUniform1i)                \
    X(PFNGLUNIFORM1FVPROC, glUniform1fv) X(PFNGLUNIFORM1FPROC, glUniform1f) X(PFNGLUNIFORM3FPROC, glUniform3f)\
    X(PFNGLUNIFORM4FPROC, glUniform4f) X(PFNGLUNIFORM3FVPROC, glUniform3fv) X(PFNGLUNIFORM4FVPROC, glUniform4fv) \
    X(PFNGLGENVERTEXARRAYSPROC, glGenVertexArrays) X(PFNGLBINDVERTEXARRAYPROC, glBindVertexArray)      \
    X(PFNGLDELETEVERTEXARRAYSPROC, glDeleteVertexArrays) X(PFNGLDELETEBUFFERSPROC, glDeleteBuffers)    \
    X(PFNGLGENBUFFERSPROC, glGenBuffers) X(PFNGLBINDBUFFERPROC, glBindBuffer)                          \
    X(PFNGLBUFFERDATAPROC, glBufferData) X(PFNGLBUFFERSUBDATAPROC, glBufferSubData)                    \
    X(PFNGLENABLEVERTEXATTRIBARRAYPROC, glEnableVertexAttribArray)                                     \
    X(PFNGLVERTEXATTRIBPOINTERPROC, glVertexAttribPointer) X(PFNGLGENERATEMIPMAPPROC, glGenerateMipmap) \
    X(PFNGLACTIVETEXTUREPROC, glActiveTexture) X(PFNGLBLENDFUNCSEPARATEPROC, glBlendFuncSeparate)      \
    X(PFNGLBLENDEQUATIONPROC, glBlendEquation)                                                     \
    X(PFNGLBLENDCOLORPROC, glBlendColor)                                                              \
    X(PFNGLGENFRAMEBUFFERSPROC, glGenFramebuffers) X(PFNGLDELETEFRAMEBUFFERSPROC, glDeleteFramebuffers) \
    X(PFNGLBINDFRAMEBUFFERPROC, glBindFramebuffer) X(PFNGLCHECKFRAMEBUFFERSTATUSPROC, glCheckFramebufferStatus) \
    X(PFNGLFRAMEBUFFERTEXTURE2DPROC, glFramebufferTexture2D)                                          \
    X(PFNGLGENRENDERBUFFERSPROC, glGenRenderbuffers) X(PFNGLDELETERENDERBUFFERSPROC, glDeleteRenderbuffers) \
    X(PFNGLBINDRENDERBUFFERPROC, glBindRenderbuffer)                                                  \
    X(PFNGLRENDERBUFFERSTORAGEMULTISAMPLEPROC, glRenderbufferStorageMultisample)                      \
    X(PFNGLFRAMEBUFFERRENDERBUFFERPROC, glFramebufferRenderbuffer)                                    \
    X(PFNGLBLITFRAMEBUFFERPROC, glBlitFramebuffer) X(PFNGLUNIFORM2FPROC, glUniform2f)

#define NF_GL_DECLARE(type, name) extern type name;
NF_GL_FUNCS(NF_GL_DECLARE)
#undef NF_GL_DECLARE

// Call once with a current context. False (and a message on stderr) if an entry point is missing.
bool load();

GLuint compile_program(const char* vertex_src, const char* fragment_src);

// Texture filtering for 3D textures created from now on (not in the original): 0 = as the game shipped
// (the GS's bilinear, no mip chain on the world), 1 = trilinear mipmaps, 2..16 = that plus anisotropic
// filtering of this degree (clamped to what the driver offers).
void set_texture_filtering(int level);
int texture_filtering();
// Finishes the bound GL_TEXTURE_2D once its level 0 is uploaded: builds the mip chain and sets the min / mag
// filters per the setting. `always_mipmapped`: the texture gets a mip chain even at level 0 (characters and
// driving tracks always had one).
void filter_bound_texture(bool always_mipmapped);

// Texture mod folder: replacement and material-map PNGs looked up by the level and driving renderers
// (file naming: README "Texture mods"). The NIGHTFIRE_TEXTURE_OVERRIDES environment variable, when set,
// always wins; otherwise it is whatever the app set (normally <game data>/texture-overrides), or empty.
void set_texture_mod_dir(const std::filesystem::path& dir);
const std::filesystem::path& texture_mod_dir();

// Alpha-to-coverage for cut-out textures (foliage, fences, hair): set while the 3D scene is drawn into a
// multisampled target, so their edges get MSAA like polygon edges do. Renderers read it per batch.
void set_alpha_to_coverage(bool on);
bool alpha_to_coverage();

// True while the 3D scene is drawn through PostFx (enhanced lighting): renderers switch to their
// per-pixel paths. False reproduces the original's per-vertex results exactly.
void set_enhanced_pass(bool on);
bool enhanced_pass();

}  // namespace nf::gl

#include "android/gl.hpp"

#include <dlfcn.h>

#include <algorithm>
#include <array>
#include <cstdio>
#include <format>

namespace gdr {

namespace {

template <class Function>
void find(const Egl& egl, const char* name, Function& function) {
    function = reinterpret_cast<Function>(egl.GetProcAddress(name));
}

}  // namespace

Result<Egl> Egl::load() {
    void* library = nullptr;
    for (const char* name : {"libEGL.so", "libEGL.so.1"}) {
        if (!library) library = dlopen(name, RTLD_NOW);
    }
    if (!library) return std::unexpected("there is no EGL library");

    Egl egl;
#define X(name)                                                                  \
    egl.name = reinterpret_cast<decltype(egl.name)>(dlsym(library, "egl" #name)); \
    if (!egl.name) return std::unexpected("EGL has no function egl" #name);
    GDR_EGL_FUNCTIONS(X)
#undef X
    find(egl, "eglPresentationTimeANDROID", egl.PresentationTimeANDROID);
    find(egl, "eglCreateSyncKHR", egl.CreateSyncKHR);
    find(egl, "eglDestroySyncKHR", egl.DestroySyncKHR);
    find(egl, "eglClientWaitSyncKHR", egl.ClientWaitSyncKHR);
    find(egl, "eglWaitSyncKHR", egl.WaitSyncKHR);
    return egl;
}

std::string Egl::lastError() const { return std::format("EGL error {:#x}", GetError()); }

Result<Gl> Gl::load(const Egl& egl) {
    Gl gl;
#define X(name)                     \
    find(egl, "gl" #name, gl.name); \
    if (!gl.name) return std::unexpected("OpenGL ES has no function gl" #name);
    GDR_ES2_FUNCTIONS(X)
#undef X
#define X(name) find(egl, "gl" #name, gl.name);
    GDR_ES3_FUNCTIONS(X)
#undef X
    return gl;
}

int Gl::majorVersion() const {
    const auto* text = reinterpret_cast<const char*>(GetString(GL_VERSION));
    int version = 0;
    if (!text || std::sscanf(text, "OpenGL ES %d", &version) != 1 || version < 3) return 2;
    bool complete = true;
#define X(name) complete = complete && name;
    GDR_ES3_FUNCTIONS(X)
#undef X
    return complete ? 3 : 2;
}

Fence Fence::insert(const Egl& egl, const Gl& gl) {
    Fence fence;
    if (gl.majorVersion() >= 3) fence.gl_ = gl.FenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
    if (!fence.gl_ && egl.CreateSyncKHR && egl.DestroySyncKHR && egl.ClientWaitSyncKHR) {
        fence.display_ = egl.GetCurrentDisplay();
        fence.egl_ = egl.CreateSyncKHR(fence.display_, EGL_SYNC_FENCE_KHR, nullptr);
    }
    if (fence.gl_ || fence.egl_ != EGL_NO_SYNC_KHR) {
        gl.Flush();  // another context would wait for ever for a mark that is not on its way
    } else {
        gl.Finish();
    }
    return fence;
}

void Fence::waitOnChip(const Egl& egl, const Gl& gl) {
    if (gl_) gl.WaitSync(gl_, 0, GL_TIMEOUT_IGNORED);
    if (egl_ != EGL_NO_SYNC_KHR) {
        const bool chipWaits = egl.WaitSyncKHR && egl.WaitSyncKHR(display_, egl_, 0) == EGL_TRUE;
        if (!chipWaits) egl.ClientWaitSyncKHR(display_, egl_, 0, EGL_FOREVER_KHR);
    }
    drop(egl, gl);
}

bool Fence::waitHere(const Egl& egl, const Gl& gl, Nanos atMost) {
    bool reached = true;
    if (gl_) {
        const GLenum answer = gl.ClientWaitSync(gl_, GL_SYNC_FLUSH_COMMANDS_BIT, GLuint64(atMost));
        reached = answer == GL_ALREADY_SIGNALED || answer == GL_CONDITION_SATISFIED;
    } else if (egl_ != EGL_NO_SYNC_KHR) {
        const EGLint answer = egl.ClientWaitSyncKHR(display_, egl_, EGL_SYNC_FLUSH_COMMANDS_BIT_KHR, EGLTimeKHR(atMost));
        reached = answer == EGL_CONDITION_SATISFIED_KHR;
    }
    if (reached) drop(egl, gl);
    return reached;
}

void Fence::drop(const Egl& egl, const Gl& gl) {
    if (gl_) gl.DeleteSync(gl_);
    if (egl_ != EGL_NO_SYNC_KHR) egl.DestroySyncKHR(display_, egl_);
    *this = {};
}

GlState GlState::read(const Gl& gl) {
    GlState state;
    const bool es3 = gl.majorVersion() >= 3;
    const auto number = [&](GLenum what) {
        GLint value = 0;
        gl.GetIntegerv(what, &value);
        return value;
    };
    const auto keep = [&](const std::string& name, GLenum what) { state.values_[name] = std::to_string(number(what)); };
    const auto keepFour = [&](const char* name, GLenum what) {
        GLint value[4] = {};
        gl.GetIntegerv(what, value);
        state.values_[name] = std::format("{} {} {} {}", value[0], value[1], value[2], value[3]);
    };
    const auto keepSwitch = [&](const char* name, GLenum what) { state.values_[name] = gl.IsEnabled(what) ? "on" : "off"; };

    keep("framebuffer for drawing", GL_FRAMEBUFFER_BINDING);
    if (es3) {
        keep("framebuffer for reading", GL_READ_FRAMEBUFFER_BINDING);
        keep("read buffer", GL_READ_BUFFER);
        keep("vertex array", GL_VERTEX_ARRAY_BINDING);
        keep("pack buffer", GL_PIXEL_PACK_BUFFER_BINDING);
        keep("unpack buffer", GL_PIXEL_UNPACK_BUFFER_BINDING);
        keepSwitch("rasterizer discard", GL_RASTERIZER_DISCARD);
    }
    keepSwitch("scissor test", GL_SCISSOR_TEST);
    keepSwitch("blending", GL_BLEND);
    keepSwitch("depth test", GL_DEPTH_TEST);
    keepSwitch("stencil test", GL_STENCIL_TEST);
    keepSwitch("culling", GL_CULL_FACE);
    keepSwitch("dithering", GL_DITHER);
    keepFour("viewport", GL_VIEWPORT);
    keepFour("scissor box", GL_SCISSOR_BOX);
    keepFour("colour mask", GL_COLOR_WRITEMASK);
    keep("depth mask", GL_DEPTH_WRITEMASK);
    GLfloat colour[4] = {};
    gl.GetFloatv(GL_COLOR_CLEAR_VALUE, colour);
    state.values_["clear colour"] = std::format("{} {} {} {}", colour[0], colour[1], colour[2], colour[3]);
    keep("blend source colour", GL_BLEND_SRC_RGB);
    keep("blend target colour", GL_BLEND_DST_RGB);
    keep("blend source alpha", GL_BLEND_SRC_ALPHA);
    keep("blend target alpha", GL_BLEND_DST_ALPHA);
    keep("blend equation colour", GL_BLEND_EQUATION_RGB);
    keep("blend equation alpha", GL_BLEND_EQUATION_ALPHA);
    keep("program", GL_CURRENT_PROGRAM);
    keep("array buffer", GL_ARRAY_BUFFER_BINDING);
    keep("element buffer", GL_ELEMENT_ARRAY_BUFFER_BINDING);
    keep("pack alignment", GL_PACK_ALIGNMENT);
    keep("unpack alignment", GL_UNPACK_ALIGNMENT);
    keep("active texture", GL_ACTIVE_TEXTURE);

    const auto active = GLenum(number(GL_ACTIVE_TEXTURE));
    const int units = std::min(16, number(GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS));
    for (int unit = 0; unit < units; unit += 1) {
        gl.ActiveTexture(GL_TEXTURE0 + GLenum(unit));
        keep(std::format("texture on unit {}", unit), GL_TEXTURE_BINDING_2D);
        if (es3) keep(std::format("sampler on unit {}", unit), GL_SAMPLER_BINDING);
    }
    gl.ActiveTexture(active);

    constexpr std::array<GLenum, 6> kParts{GL_VERTEX_ATTRIB_ARRAY_ENABLED, GL_VERTEX_ATTRIB_ARRAY_SIZE, GL_VERTEX_ATTRIB_ARRAY_STRIDE,
                                           GL_VERTEX_ATTRIB_ARRAY_TYPE, GL_VERTEX_ATTRIB_ARRAY_NORMALIZED,
                                           GL_VERTEX_ATTRIB_ARRAY_BUFFER_BINDING};
    const int attributes = std::min(16, number(GL_MAX_VERTEX_ATTRIBS));
    for (int i = 0; i < attributes; i += 1) {
        std::string& all = state.values_[std::format("vertex attribute {}", i)];
        for (const GLenum part : kParts) {
            GLint value = 0;
            gl.GetVertexAttribiv(GLuint(i), part, &value);
            all += std::format("{} ", value);
        }
        void* pointer = nullptr;
        gl.GetVertexAttribPointerv(GLuint(i), GL_VERTEX_ATTRIB_ARRAY_POINTER, &pointer);
        all += std::format("{}", pointer);
    }
    return state;
}

std::string GlState::changesTo(const GlState& later) const {
    std::string changes;
    for (const auto& [name, value] : values_) {
        const auto found = later.values_.find(name);
        const std::string now = found == later.values_.end() ? "unknown" : found->second;
        if (now != value) changes += std::format("{}: was {}, is {}\n", name, value, now);
    }
    return changes;
}

}  // namespace gdr

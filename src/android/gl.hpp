#pragma once
// EGL and OpenGL ES functions looked up at run time, fences, and a check that our drawing leaves no trace.
// Nothing here belongs to Android alone: the tests run it on Ubuntu with Mesa's software driver.
#include "core/common.hpp"

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>

#include <map>
#include <string>

namespace gdr {

#define GDR_EGL_FUNCTIONS(X) \
    X(BindAPI) X(ChooseConfig) X(CreateContext) X(CreatePbufferSurface) X(CreateWindowSurface) X(DestroyContext) \
    X(DestroySurface) X(GetConfigAttrib) X(GetCurrentContext) X(GetCurrentDisplay) X(GetCurrentSurface) X(GetError) \
    X(GetProcAddress) X(MakeCurrent) X(QueryContext) X(QueryString) X(QuerySurface) X(ReleaseThread) X(SwapBuffers)

#define GDR_ES2_FUNCTIONS(X) \
    X(ActiveTexture) X(AttachShader) X(BindAttribLocation) X(BindBuffer) X(BindFramebuffer) X(BindTexture) X(BufferData) \
    X(CheckFramebufferStatus) X(Clear) X(ClearColor) X(CompileShader) X(CopyTexImage2D) X(CopyTexSubImage2D) X(CreateProgram) \
    X(CreateShader) X(DeleteBuffers) X(DeleteFramebuffers) X(DeleteProgram) X(DeleteShader) X(DeleteTextures) X(Disable) X(DrawArrays) \
    X(Enable) X(EnableVertexAttribArray) X(Finish) X(Flush) X(FramebufferTexture2D) X(GenBuffers) X(GenFramebuffers) \
    X(GenTextures) X(GetError) X(GetFloatv) X(GetIntegerv) X(GetProgramiv) X(GetShaderInfoLog) X(GetShaderiv) X(GetString) \
    X(GetUniformLocation) X(GetVertexAttribPointerv) X(GetVertexAttribiv) X(IsEnabled) X(LinkProgram) X(ReadPixels) \
    X(ShaderSource) X(TexImage2D) X(TexParameteri) X(Uniform1i) X(UseProgram) X(VertexAttribPointer) X(Viewport)

// Only to be used when the version string says OpenGL ES 3: some drivers give addresses that do not work on ES 2.
#define GDR_ES3_FUNCTIONS(X) \
    X(BlitFramebuffer) X(ClientWaitSync) X(DeleteSync) X(FenceSync) X(ReadBuffer) X(TexStorage2D) X(WaitSync)

struct Egl {
#define X(name) decltype(&::egl##name) name = nullptr;
    GDR_EGL_FUNCTIONS(X)
#undef X
    // Extensions; each may be missing.
    PFNEGLPRESENTATIONTIMEANDROIDPROC PresentationTimeANDROID = nullptr;
    PFNEGLCREATESYNCKHRPROC CreateSyncKHR = nullptr;
    PFNEGLDESTROYSYNCKHRPROC DestroySyncKHR = nullptr;
    PFNEGLCLIENTWAITSYNCKHRPROC ClientWaitSyncKHR = nullptr;
    PFNEGLWAITSYNCKHRPROC WaitSyncKHR = nullptr;

    // Opens libEGL.so, on Ubuntu libEGL.so.1. The error names the first function that is missing.
    static Result<Egl> load();
    std::string lastError() const;  // "EGL error 0x300d"
};

struct Gl {
#define X(name) decltype(&::gl##name) name = nullptr;
    GDR_ES2_FUNCTIONS(X)
    GDR_ES3_FUNCTIONS(X)
#undef X
    // The ES 3 functions stay null when they are missing; that is not an error.
    static Result<Gl> load(const Egl& egl);
    // 2 or 3, read from GL_VERSION of the current context. Not from eglQueryContext: that can say 2 for an ES 3.2 context.
    int majorVersion() const;
};

// A mark in the drawing commands of one context that another context can wait for.
// An OpenGL ES 3 sync object, else an EGL fence, else no mark at all and glFinish in its place.
class Fence {
public:
    Fence() = default;
    // Puts the mark behind everything drawn so far and sends it off with glFlush.
    static Fence insert(const Egl& egl, const Gl& gl);

    // The graphics chip waits, this thread does not. Then forgets the mark. Call it in the context that will read.
    void waitOnChip(const Egl& egl, const Gl& gl);
    // Waits here until the mark has been reached or the time is up. True: reached and forgotten, or there was no mark.
    bool waitHere(const Egl& egl, const Gl& gl, Nanos atMost);
    void drop(const Egl& egl, const Gl& gl);

private:
    GLsync gl_ = nullptr;
    EGLSyncKHR egl_ = EGL_NO_SYNC_KHR;
    EGLDisplay display_ = EGL_NO_DISPLAY;
};

// Everything the game may rely on, read from the current context: about 100 calls, for debug builds and tests only.
class GlState {
public:
    static GlState read(const Gl& gl);
    // One line per difference, for example "scissor test: was on, is off". Empty when nothing has changed.
    std::string changesTo(const GlState& later) const;

private:
    std::map<std::string, std::string> values_;
};

}  // namespace gdr

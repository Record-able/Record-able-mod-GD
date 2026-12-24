// The libEGL.so.1 of the pretend phone, with the few functions of OpenGL ES that matter. A texture holds the number of a picture. It is
// no atomic, so that the thread checker sees when both threads have the same texture.
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <map>
#include <memory>
#include <string_view>
#include <thread>
#include <utility>

#include "recorder/phone.hpp"

namespace gdr::test {

namespace {

struct Context {
    std::map<GLuint, GLint> sources;  // the length of each shader's text
};
struct Surface {
    EncoderWindow* window = nullptr;
};

std::unique_ptr<Phone> g_phone = std::make_unique<Phone>();
std::array<Context, 2> g_gameContexts;
Context* g_gameContext = g_gameContexts.data();  // the one in use. Of the game's thread
Surface g_gameSurface;
int g_backBuffer = 0;
std::array<int, 100'000> g_textures{};
std::atomic<GLuint> g_names{1};
char g_display = 0, g_config = 0;

// Of the context that is current on this thread.
thread_local Context* t_context = nullptr;
thread_local Surface* t_surface = nullptr;
thread_local GLuint t_texture = 0, t_draw = 0, t_read = 0;
thread_local std::map<GLuint, GLuint> t_framebuffers;  // the texture of each
thread_local int t_shown = 0;
thread_local Nanos t_time = 0;
thread_local GLenum t_error = GL_NO_ERROR;

void names(GLsizei count, GLuint* into) {
    for (GLsizei i = 0; i < count; i += 1) into[i] = g_names++;
}

void question() {
    if (t_context != &g_gameContexts[0] && t_context != &g_gameContexts[1]) return;
    phone().questions += 1;
    if (const int nap = phone().questionNap; nap > 0) std::this_thread::sleep_for(std::chrono::milliseconds(nap));
}

const GLubyte* getString(GLenum what) {
    question();
    return reinterpret_cast<const GLubyte*>(what == GL_VERSION ? "OpenGL ES 3.2 pretend" : "pretend");
}
GLenum getError() {
    question();
    return std::exchange(t_error, GLenum(GL_NO_ERROR));
}
void getIntegerv(GLenum what, GLint* into) {
    question();
    switch (what) {
        case GL_DRAW_FRAMEBUFFER_BINDING: *into = GLint(t_draw); break;
        case GL_READ_FRAMEBUFFER_BINDING: *into = GLint(t_read); break;
        case GL_TEXTURE_BINDING_2D: *into = GLint(t_texture); break;
        case GL_READ_BUFFER: *into = GL_BACK; break;
        case GL_ALPHA_BITS: *into = 8; break;
        default: *into = 0;
    }
}
GLuint createShader(GLenum) { return g_names++; }
void shaderSource(GLuint shader, GLsizei, const GLchar* const* text, const GLint*) {
    t_context->sources[shader] = GLint(std::strlen(text[0]) + 1);
}
void deleteShader(GLuint shader) { t_context->sources.erase(shader); }
void getShaderiv(GLuint shader, GLenum what, GLint* into) {
    question();
    const auto found = t_context->sources.find(shader);
    if (found == t_context->sources.end()) t_error = GL_INVALID_VALUE;
    else *into = what == GL_SHADER_SOURCE_LENGTH ? found->second : GL_TRUE;
}
void getProgramiv(GLuint, GLenum, GLint* into) { *into = GL_TRUE; }
void bindTexture(GLenum, GLuint texture) { t_texture = texture; }
void bindFramebuffer(GLenum target, GLuint framebuffer) {
    if (target != GL_READ_FRAMEBUFFER) t_draw = framebuffer;
    if (target != GL_DRAW_FRAMEBUFFER) t_read = framebuffer;
}
void framebufferTexture(GLenum, GLenum, GLenum, GLuint texture, GLint) { t_framebuffers[t_draw] = texture; }
GLenum framebufferStatus(GLenum) { return GL_FRAMEBUFFER_COMPLETE; }
void blit(GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLbitfield, GLenum) { g_textures[t_framebuffers.at(t_draw)] = g_backBuffer; }
void copyTex(GLenum, GLint, GLint, GLint, GLint, GLint, GLsizei, GLsizei) { g_textures[t_texture] = g_backBuffer; }
void drawArrays(GLenum, GLint, GLsizei) { t_shown = g_textures[t_texture]; }
GLsync fenceSync(GLenum, GLbitfield) { return reinterpret_cast<GLsync>(&g_display); }
GLenum clientWaitSync(GLsync, GLbitfield, GLuint64 atMost) {
    for (const Nanos until = steadyNow() + Nanos(atMost); phone().chipStuck;) {
        if (steadyNow() >= until) return GL_TIMEOUT_EXPIRED;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return GL_ALREADY_SIGNALED;
}
EGLBoolean presentationTime(EGLDisplay, EGLSurface, EGLnsecsANDROID time) {
    t_time = time;
    return EGL_TRUE;
}
long nothing() { return 0; }  // for all that need not be looked at

template <class Function>
__eglMustCastToProperFunctionPointerType plain(Function* function) {
    return reinterpret_cast<__eglMustCastToProperFunctionPointerType>(function);
}

}  // namespace

void Gate::shut(int most) {
    const std::lock_guard lock(mutex_);
    shut_ = true;
    toHold_ = most;
}
void Gate::open() {
    const std::lock_guard lock(mutex_);
    shut_ = false;
    news_.notify_all();
}
void Gate::pass() {
    std::unique_lock lock(mutex_);
    if (!shut_ || toHold_ == 0) return;
    toHold_ -= 1;
    waiting_ += 1;
    news_.wait(lock, [this] { return !shut_; });
    waiting_ -= 1;
}
int Gate::waiting() const {
    const std::lock_guard lock(mutex_);
    return shut_ ? waiting_ : 0;
}

void Phone::wrong(const std::string& what) {
    const std::lock_guard lock(mutex_);
    faults_.push_back(what);
}
std::vector<std::string> Phone::faults() const {
    const std::lock_guard lock(mutex_);
    return faults_;
}
void Phone::heard(const Sound& sound) {
    const std::lock_guard lock(mutex_);
    sounds_.push_back(sound);
}
std::vector<Sound> Phone::sounds() const {
    const std::lock_guard lock(mutex_);
    return sounds_;
}

void Phone::opens(const std::string& encoder) {
    const std::lock_guard lock(mutex_);
    names_.push_back(encoder);
}
std::vector<std::string> Phone::openedNames() const {
    const std::lock_guard lock(mutex_);
    return names_;
}
bool Phone::diskStep() {
    int left = diskSteps;
    while (left > 0 && !diskSteps.compare_exchange_weak(left, left - 1)) {
    }
    return left != 0;
}

void Phone::makeGameCurrent() {
    t_context = g_gameContext;
    t_surface = &g_gameSurface;
}
void Phone::newGameContext() { g_gameContext->sources.clear(); }
void Phone::otherGameContext() {
    newGameContext();
    g_gameContext = g_gameContext == &g_gameContexts[0] ? &g_gameContexts[1] : &g_gameContexts[0];
    makeGameCurrent();
}
int Phone::marks() const { return int(g_gameContext->sources.size()); }
void Phone::draw(int picture) { g_backBuffer = picture; }

Phone& phone() { return *g_phone; }
void newPhone() {
    g_phone = std::make_unique<Phone>();
    g_gameContexts = {};
}

}  // namespace gdr::test

using namespace gdr::test;

extern "C" {

EGLBoolean eglBindAPI(EGLenum) { return EGL_TRUE; }
EGLBoolean eglChooseConfig(EGLDisplay, const EGLint*, EGLConfig* configs, EGLint, EGLint* count) {
    *configs = &g_config;
    *count = 1;
    return EGL_TRUE;
}
EGLContext eglCreateContext(EGLDisplay, EGLConfig, EGLContext, const EGLint*) {
    return phone().secondContext ? new Context : EGL_NO_CONTEXT;
}
EGLSurface eglCreatePbufferSurface(EGLDisplay, EGLConfig, const EGLint*) { return EGL_NO_SURFACE; }
EGLSurface eglCreateWindowSurface(EGLDisplay, EGLConfig, EGLNativeWindowType window, const EGLint*) {
    auto* const surface = new Surface{reinterpret_cast<EncoderWindow*>(window)};
    surface->window->surfaces += 1;
    return surface;
}
EGLBoolean eglDestroyContext(EGLDisplay, EGLContext context) {
    delete static_cast<Context*>(context);
    return EGL_TRUE;
}
EGLBoolean eglDestroySurface(EGLDisplay, EGLSurface surface) {
    static_cast<Surface*>(surface)->window->surfaces -= 1;
    delete static_cast<Surface*>(surface);
    return EGL_TRUE;
}
EGLBoolean eglGetConfigAttrib(EGLDisplay, EGLConfig, EGLint what, EGLint* value) {
    *value = what == EGL_RED_SIZE || what == EGL_GREEN_SIZE || what == EGL_BLUE_SIZE || what == EGL_ALPHA_SIZE ? 8 : 0;
    return EGL_TRUE;
}
EGLContext eglGetCurrentContext() { return t_context; }
EGLDisplay eglGetCurrentDisplay() { return &g_display; }
EGLSurface eglGetCurrentSurface(EGLint) { return t_surface; }
EGLint eglGetError() { return EGL_SUCCESS; }
EGLBoolean eglMakeCurrent(EGLDisplay, EGLSurface draw, EGLSurface, EGLContext context) {
    t_surface = static_cast<Surface*>(draw);
    t_context = static_cast<Context*>(context);
    return EGL_TRUE;
}
EGLBoolean eglQueryContext(EGLDisplay, EGLContext, EGLint, EGLint* value) {
    *value = 2;
    return EGL_TRUE;
}
const char* eglQueryString(EGLDisplay, EGLint) { return "1.5 pretend"; }
EGLBoolean eglQuerySurface(EGLDisplay, EGLSurface, EGLint what, EGLint* value) {
    *value = what == EGL_WIDTH ? phone().width : phone().height;
    return EGL_TRUE;
}
EGLBoolean eglReleaseThread() { return EGL_TRUE; }
EGLBoolean eglSwapBuffers(EGLDisplay, EGLSurface surface) {
    phone().drawing.pass();
    std::deque<EncoderWindow::Picture>& pictures = static_cast<Surface*>(surface)->window->pictures;
    while (phone().encoderStuck && pictures.size() >= EncoderWindow::kRoom) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    pictures.push_back({t_shown, t_time});
    return EGL_TRUE;
}
__eglMustCastToProperFunctionPointerType eglGetProcAddress(const char* name) {
    const std::string_view wanted = name;
    if (wanted == "eglPresentationTimeANDROID") return plain(presentationTime);
    if (!wanted.starts_with("gl")) return nullptr;
    static const std::map<std::string_view, __eglMustCastToProperFunctionPointerType> known{
        {"glGetString", plain(getString)}, {"glGetError", plain(getError)}, {"glGetIntegerv", plain(getIntegerv)},
        {"glCreateShader", plain(createShader)}, {"glShaderSource", plain(shaderSource)}, {"glDeleteShader", plain(deleteShader)},
        {"glGetShaderiv", plain(getShaderiv)}, {"glGetProgramiv", plain(getProgramiv)}, {"glGenTextures", plain(names)},
        {"glGenFramebuffers", plain(names)}, {"glGenBuffers", plain(names)}, {"glBindTexture", plain(bindTexture)},
        {"glBindFramebuffer", plain(bindFramebuffer)}, {"glFramebufferTexture2D", plain(framebufferTexture)},
        {"glCheckFramebufferStatus", plain(framebufferStatus)}, {"glBlitFramebuffer", plain(blit)},
        {"glCopyTexSubImage2D", plain(copyTex)}, {"glDrawArrays", plain(drawArrays)}, {"glFenceSync", plain(fenceSync)},
        {"glClientWaitSync", plain(clientWaitSync)}};
    const auto found = known.find(wanted);
    return found == known.end() ? plain(nothing) : found->second;
}

}  // extern "C"

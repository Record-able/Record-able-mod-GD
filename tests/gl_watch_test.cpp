// The look at the OpenGL state around the drawing of the overlay, on Mesa's software driver.
// Built twice: gl_watch_test has a driver with OpenGL ES 3, gl_watch_es2_test one that only has OpenGL ES 2.
#include "game/gl_watch.hpp"

#include <EGL/egl.h>
#include <GLES3/gl3.h>
#include <doctest/doctest.h>

#include <algorithm>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "core/log.hpp"

using namespace gdr;
using namespace gdr::game;

namespace {

constexpr bool kHasEs3 = GDR_DRIVER_VERSION >= 3;

struct Line {
    LogLevel level;
    std::string text;
};
std::vector<Line> g_lines;

// The game's context, asked for with version number 2 as the launcher does, and the log.
struct Rig {
    EGLDisplay display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    EGLContext context = EGL_NO_CONTEXT;
    EGLSurface surface = EGL_NO_SURFACE;

    Rig() {
        REQUIRE(eglInitialize(display, nullptr, nullptr));
        const EGLint wanted[] = {EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT, EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_NONE};
        EGLConfig config = nullptr;
        EGLint count = 0;
        REQUIRE(eglChooseConfig(display, wanted, &config, 1, &count));
        REQUIRE(count == 1);
        const EGLint size[] = {EGL_WIDTH, 64, EGL_HEIGHT, 32, EGL_NONE};
        surface = eglCreatePbufferSurface(display, config, size);
        const EGLint version[] = {EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE};
        eglBindAPI(EGL_OPENGL_ES_API);
        context = eglCreateContext(display, config, EGL_NO_CONTEXT, version);
        REQUIRE(eglMakeCurrent(display, surface, surface, context));
        const std::string_view driver = reinterpret_cast<const char*>(glGetString(GL_VERSION));
        REQUIRE(driver.starts_with(kHasEs3 ? "OpenGL ES 3" : "OpenGL ES 2"));
        g_lines.clear();
        setLogSink([](LogLevel level, std::string_view line) { g_lines.push_back({level, std::string(line)}); });
    }
    ~Rig() {
        setLogSink(nullptr);
        eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        eglDestroyContext(display, context);
        eglDestroySurface(display, surface);
        eglTerminate(display);
    }
    Rig(const Rig&) = delete;
    Rig& operator=(const Rig&) = delete;
};

struct Change {
    std::string name;  // how the line in the log calls it
    bool cocosKnows;
    std::function<void()> make;
};

GLuint someTexture() {
    GLuint texture = 0;
    glGenTextures(1, &texture);
    return texture;
}
GLuint someBuffer() {
    GLuint buffer = 0;
    glGenBuffers(1, &buffer);
    return buffer;
}
GLuint someFramebuffer() {
    GLuint framebuffer = 0;
    glGenFramebuffers(1, &framebuffer);
    return framebuffer;
}
void useSomeProgram() {
    const GLuint program = glCreateProgram();
    for (const GLenum type : {GL_VERTEX_SHADER, GL_FRAGMENT_SHADER}) {
        const char* const code = type == GL_VERTEX_SHADER ? "void main() { gl_Position = vec4(0); }" : "void main() {}";
        const GLuint shader = glCreateShader(type);
        glShaderSource(shader, 1, &code, nullptr);
        glCompileShader(shader);
        glAttachShader(program, shader);
    }
    glLinkProgram(program);
    glUseProgram(program);
}

// The list of section 6 of the design. Each changes one value of a new context.
std::vector<Change> allChanges() {
    std::vector<Change> all{
        {"program", true, useSomeProgram},
        {"blending", true, [] { glEnable(GL_BLEND); }},
        {"blend factors", true, [] { glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA); }},
        {"texture on unit 0", true, [] { glBindTexture(GL_TEXTURE_2D, someTexture()); }},
        {"vertex attribute 0", true, [] { glEnableVertexAttribArray(0); }},
        {"vertex attribute 2", true, [] { glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, 24, nullptr); }},
        {"vertex attribute 3", false, [] { glEnableVertexAttribArray(3); }},
        {"blend equations", false, [] { glBlendEquation(GL_FUNC_SUBTRACT); }},
        {"scissor test", false, [] { glEnable(GL_SCISSOR_TEST); }},
        {"scissor box", false, [] { glScissor(1, 2, 3, 4); }},
        {"viewport", false, [] { glViewport(1, 2, 3, 4); }},
        {"depth test", false, [] { glEnable(GL_DEPTH_TEST); }},
        {"depth mask", false, [] { glDepthMask(GL_FALSE); }},
        {"stencil test", false, [] { glEnable(GL_STENCIL_TEST); }},
        {"culling", false, [] { glEnable(GL_CULL_FACE); }},
        {"colour mask", false, [] { glColorMask(GL_TRUE, GL_FALSE, GL_TRUE, GL_TRUE); }},
        {"clear colour", false, [] { glClearColor(0.5f, 0, 0, 1); }},
        {"active texture", false, [] { glActiveTexture(GL_TEXTURE3); }},
        {"texture on unit 1", false,
         [] {
             glActiveTexture(GL_TEXTURE1);
             glBindTexture(GL_TEXTURE_2D, someTexture());
             glActiveTexture(GL_TEXTURE0);
         }},
        {"array buffer", false, [] { glBindBuffer(GL_ARRAY_BUFFER, someBuffer()); }},
        {"element buffer", false, [] { glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, someBuffer()); }},
        {"pack alignment", false, [] { glPixelStorei(GL_PACK_ALIGNMENT, 1); }},
        {"unpack alignment", true, [] { glPixelStorei(GL_UNPACK_ALIGNMENT, 1); }},
    };
    if (!kHasEs3) {
        all.push_back({"framebuffer", false, [] { glBindFramebuffer(GL_FRAMEBUFFER, someFramebuffer()); }});
        return all;
    }
    all.push_back({"framebuffer", false, [] { glBindFramebuffer(GL_DRAW_FRAMEBUFFER, someFramebuffer()); }});
    all.push_back({"read buffer", false, [] { glReadBuffer(GL_NONE); }});
    all.push_back({"vertex array", true, [] {
                       GLuint array = 0;
                       glGenVertexArrays(1, &array);
                       glBindVertexArray(array);
                   }});
    all.push_back({"sampler on unit 0", false, [] {
                       GLuint sampler = 0;
                       glGenSamplers(1, &sampler);
                       glBindSampler(0, sampler);
                   }});
    all.push_back({"pack buffer", false, [] { glBindBuffer(GL_PIXEL_PACK_BUFFER, someBuffer()); }});
    all.push_back({"unpack buffer", false, [] { glBindBuffer(GL_PIXEL_UNPACK_BUFFER, someBuffer()); }});
    return all;
}

}  // namespace

TEST_CASE("every value of the list is noticed, and only what cocos2d does not know of is a warning") {
    for (const Change& change : allChanges()) {
        CAPTURE(change.name);
        const Rig rig;
        GlWatch watch;
        watch.before(1);
        change.make();
        REQUIRE(glGetError() == GL_NO_ERROR);
        watch.after();
        REQUIRE(g_lines.size() == 1);
        CAPTURE(g_lines[0].text);
        CHECK(g_lines[0].text.contains(": " + change.name + ": was "));
        CHECK(g_lines[0].level == (change.cocosKnows ? LogLevel::info : LogLevel::warn));
    }
}
TEST_CASE("another framebuffer for reading only is noticed") {
    if (!kHasEs3) return;
    const Rig rig;
    GlWatch watch;
    watch.before(1);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, someFramebuffer());
    watch.after();
    // The read buffer is a value of the framebuffer, so it comes along.
    CHECK(std::ranges::any_of(g_lines, [](const Line& line) { return line.text.contains(": framebuffer for reading: was 0, is "); }));
}
TEST_CASE("looking changes nothing and leaves no error behind") {
    const Rig rig;
    glActiveTexture(GL_TEXTURE2);
    REQUIRE(glGetError() == GL_NO_ERROR);
    const auto first = readGlValues();
    CHECK(glGetError() == GL_NO_ERROR);
    GLint active = 0;
    glGetIntegerv(GL_ACTIVE_TEXTURE, &active);
    CHECK(active == GL_TEXTURE2);
    const auto second = readGlValues();
    REQUIRE(first.size() > 30);
    REQUIRE(first.size() == second.size());
    for (std::size_t i = 0; i < first.size(); i += 1) CHECK(first[i].value == second[i].value);
}
TEST_CASE("a quiet drawing gives one line, after the last look") {
    const Rig rig;
    GlWatch watch;
    for (int i = 0; i < 10; i += 1) {
        watch.before(5);
        watch.after();
        CHECK(g_lines.size() == (i + 1 < GlWatch::kDrawings ? 0u : 1u));
    }
    REQUIRE(g_lines.size() == 1);
    CHECK(g_lines[0].text == "OpenGL after drawing parts 5, looked at 3 times: 0 changes that cocos2d does not know of");
    CHECK(g_lines[0].level == LogLevel::info);
}
TEST_CASE("each mix of parts is looked at, and a change is told once") {
    const Rig rig;
    GlWatch watch;
    const auto draw = [&](unsigned parts) {
        watch.before(parts);
        if (glIsEnabled(GL_DEPTH_TEST)) glDisable(GL_DEPTH_TEST);
        else glEnable(GL_DEPTH_TEST);
        watch.after();
    };
    for (int i = 0; i < 5; i += 1) draw(1);
    REQUIRE(g_lines.size() == 2);
    CHECK(g_lines[0].text == "OpenGL after drawing parts 1: depth test: was off, is on, and cocos2d does not know of it");
    CHECK(g_lines[1].text == "OpenGL after drawing parts 1, looked at 3 times: 3 changes that cocos2d does not know of");
    CHECK(g_lines[1].level == LogLevel::warn);
    for (int i = 0; i < 5; i += 1) draw(9);
    REQUIRE(g_lines.size() == 3);
    CHECK(g_lines[2].text == "OpenGL after drawing parts 9, looked at 3 times: 3 changes that cocos2d does not know of");
}

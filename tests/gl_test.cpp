// The picture's way from the game to the encoder, on Mesa's software driver, with a pbuffer in the encoder's place.
// Built twice: gl_test has a driver with OpenGL ES 3, gl_es2_test one that only has OpenGL ES 2.
#include "android/capture.hpp"
#include "core/log.hpp"
#include "core/quality.hpp"

#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <functional>
#include <semaphore>
#include <thread>
#include <utility>
#include <vector>

using namespace gdr;

namespace {

using Outcome = FrameGrabber::Outcome;
using Pixel = std::array<std::uint8_t, 4>;

constexpr bool kHasEs3 = GDR_DRIVER_VERSION >= 3;
constexpr Size kVideo{600, 270};
constexpr Size kPicture{800, 360};

// The functions that the code under test gets. A test may put others in their place.
struct Tools {
    Egl egl;
    Gl gl;
};

Tools realTools() {
    Tools tools;
    const auto egl = Egl::load();
    REQUIRE_MESSAGE(egl.has_value(), egl.error());
    tools.egl = *egl;
    const auto gl = Gl::load(tools.egl);
    REQUIRE_MESSAGE(gl.has_value(), gl.error());
    tools.gl = *gl;
    return tools;
}

// What the stand-ins below pass their calls on to, and what they have counted. For one test case at a time.
struct Watch {
    Tools real;
    std::thread::id game;
    std::atomic<int> fences, textures, framebuffers, buffers, programs, shaders, contexts, surfaces;  // made and not yet deleted
    std::atomic<int> gameWaited;  // calls of the game's thread that wait for the graphics chip

    void reset() {
        for (auto* count : {&fences, &textures, &framebuffers, &buffers, &programs, &shaders, &contexts, &surfaces, &gameWaited}) *count = 0;
    }
    bool nothingLeft() const {
        return fences == 0 && textures == 0 && framebuffers == 0 && buffers == 0 && programs == 0 && shaders == 0 && contexts == 0 &&
               surfaces == 0;
    }
    void noteWait() {
        if (std::this_thread::get_id() == game) gameWaited += 1;
    }
};
Watch g_watch;

// Tools that count. The calling thread is the game's.
Tools watchedTools() {
    Tools tools = realTools();
    g_watch.real = tools;
    g_watch.game = std::this_thread::get_id();
    g_watch.reset();
    Gl& gl = tools.gl;
    Egl& egl = tools.egl;
#define COUNT(kind, Gen, Delete)                         \
    gl.Gen = [](GLsizei count, GLuint* names) {          \
        g_watch.kind += count;                           \
        g_watch.real.gl.Gen(count, names);               \
    };                                                   \
    gl.Delete = [](GLsizei count, const GLuint* names) { \
        for (int i = 0; i < count; i += 1) {             \
            if (names[i] != 0) g_watch.kind -= 1;        \
        }                                                \
        g_watch.real.gl.Delete(count, names);            \
    }
    COUNT(textures, GenTextures, DeleteTextures);
    COUNT(framebuffers, GenFramebuffers, DeleteFramebuffers);
    COUNT(buffers, GenBuffers, DeleteBuffers);
#undef COUNT
    gl.CreateProgram = [] {
        g_watch.programs += 1;
        return g_watch.real.gl.CreateProgram();
    };
    gl.DeleteProgram = [](GLuint program) {
        g_watch.programs -= 1;
        g_watch.real.gl.DeleteProgram(program);
    };
    gl.CreateShader = [](GLenum type) {
        g_watch.shaders += 1;
        return g_watch.real.gl.CreateShader(type);
    };
    gl.DeleteShader = [](GLuint shader) {
        g_watch.shaders -= 1;
        g_watch.real.gl.DeleteShader(shader);
    };
    if (kHasEs3) {
        gl.FenceSync = [](GLenum condition, GLbitfield flags) {
            g_watch.fences += 1;
            return g_watch.real.gl.FenceSync(condition, flags);
        };
        gl.DeleteSync = [](GLsync fence) {
            g_watch.fences -= 1;
            g_watch.real.gl.DeleteSync(fence);
        };
        gl.ClientWaitSync = [](GLsync fence, GLbitfield flags, GLuint64 atMost) {
            g_watch.noteWait();
            return g_watch.real.gl.ClientWaitSync(fence, flags, atMost);
        };
    }
    egl.CreateSyncKHR = [](EGLDisplay display, EGLenum type, const EGLint* attributes) {
        const EGLSyncKHR fence = g_watch.real.egl.CreateSyncKHR(display, type, attributes);
        if (fence != EGL_NO_SYNC_KHR) g_watch.fences += 1;
        return fence;
    };
    egl.DestroySyncKHR = [](EGLDisplay display, EGLSyncKHR fence) {
        g_watch.fences -= 1;
        return g_watch.real.egl.DestroySyncKHR(display, fence);
    };
    egl.ClientWaitSyncKHR = [](EGLDisplay display, EGLSyncKHR fence, EGLint flags, EGLTimeKHR atMost) {
        g_watch.noteWait();
        return g_watch.real.egl.ClientWaitSyncKHR(display, fence, flags, atMost);
    };
    gl.Finish = [] {
        g_watch.noteWait();
        g_watch.real.gl.Finish();
    };
    gl.ReadPixels = [](GLint x, GLint y, GLsizei width, GLsizei height, GLenum format, GLenum type, void* into) {
        g_watch.noteWait();
        g_watch.real.gl.ReadPixels(x, y, width, height, format, type, into);
    };
    egl.CreateContext = [](EGLDisplay display, EGLConfig config, EGLContext share, const EGLint* attributes) {
        const EGLContext context = g_watch.real.egl.CreateContext(display, config, share, attributes);
        if (context != EGL_NO_CONTEXT) g_watch.contexts += 1;
        return context;
    };
    egl.DestroyContext = [](EGLDisplay display, EGLContext context) {
        g_watch.contexts -= 1;
        return g_watch.real.egl.DestroyContext(display, context);
    };
    egl.CreatePbufferSurface = [](EGLDisplay display, EGLConfig config, const EGLint* attributes) {
        const EGLSurface surface = g_watch.real.egl.CreatePbufferSurface(display, config, attributes);
        if (surface != EGL_NO_SURFACE) g_watch.surfaces += 1;
        return surface;
    };
    egl.DestroySurface = [](EGLDisplay display, EGLSurface surface) {
        g_watch.surfaces -= 1;
        return g_watch.real.egl.DestroySurface(display, surface);
    };
    return tools;
}

struct Image {
    Size size;
    std::vector<Pixel> pixels;
    const Pixel& at(int x, int y) const { return pixels.at(std::size_t(y) * std::size_t(size.width) + std::size_t(x)); }
};

Image readImage(const Gl& gl, Size size) {
    Image image{size, std::vector<Pixel>(std::size_t(size.width) * std::size_t(size.height))};
    gl.ReadPixels(0, 0, size.width, size.height, GL_RGBA, GL_UNSIGNED_BYTE, image.pixels.data());
    return image;
}

Pixel colourOf(std::int64_t frame) {
    return {std::uint8_t(frame * 7 % 256), std::uint8_t(frame * 13 % 256), std::uint8_t(frame * 29 % 256), 255};
}

// The game: a context asked for with version number 2, as the launcher does, and a back buffer. Current on the thread that makes it.
class Game {
public:
    struct Options {
        Size size = kPicture;
        int samples = 0;
        int alpha = 8;
        int versionNumber = 2;
    };
    explicit Game(const Options& options) : tools(realTools()), size(options.size), options_(options) {
        const Egl& egl = tools.egl;
        find("glScissor", scissor);
        find("glColorMask", colorMask);
        find("glBlendFunc", blendFunc);
        decltype(&::eglGetDisplay) getDisplay = nullptr;
        decltype(&::eglInitialize) initialize = nullptr;
        find("eglGetDisplay", getDisplay);
        find("eglInitialize", initialize);
        find("eglTerminate", terminate_);
        display = getDisplay(EGL_DEFAULT_DISPLAY);
        REQUIRE(initialize(display, nullptr, nullptr));

        const EGLint wanted[] = {EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT, EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RED_SIZE, 8,
                                 EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, options.alpha, EGL_DEPTH_SIZE, 16,
                                 EGL_STENCIL_SIZE, 8, EGL_SAMPLES, options.samples, EGL_NONE};
        std::array<EGLConfig, 64> configs{};
        EGLint count = 0;
        REQUIRE(egl.ChooseConfig(display, wanted, configs.data(), EGLint(configs.size()), &count));
        const auto has = [&](EGLConfig one, EGLint attribute, EGLint value) {
            EGLint found = -1;
            egl.GetConfigAttrib(display, one, attribute, &found);
            return found == value;
        };
        for (int i = 0; i < count && !config; i += 1) {
            const EGLConfig one = configs[std::size_t(i)];
            if (has(one, EGL_RED_SIZE, 8) && has(one, EGL_ALPHA_SIZE, options.alpha) && has(one, EGL_SAMPLES, options.samples)) config = one;
        }
        REQUIRE(config);
        context = newContext();
        surface = newSurface(size);
        REQUIRE(egl.MakeCurrent(display, surface, surface, context));
        REQUIRE(tools.gl.majorVersion() == GDR_DRIVER_VERSION);
        makeOwnThings();
    }
    ~Game() {
        tools.egl.MakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        tools.egl.DestroyContext(display, context);
        tools.egl.DestroySurface(display, surface);
        tools.egl.ReleaseThread();
        terminate_(display);
    }
    Game(const Game&) = delete;
    Game& operator=(const Game&) = delete;

    void resize(Size next) {
        if (next == size) return;
        const EGLSurface before = surface;
        surface = newSurface(next);
        REQUIRE(tools.egl.MakeCurrent(display, surface, surface, context));
        tools.egl.DestroySurface(display, before);
        size = next;
    }
    // As when Android takes the context away and the launcher makes another one.
    void replaceContext() {
        const EGLContext before = context;
        context = newContext();
        REQUIRE(tools.egl.MakeCurrent(display, surface, surface, context));
        tools.egl.DestroyContext(display, before);
        makeOwnThings();
    }

    // Everything that a test may have left behind goes back to how it is in a new context.
    void tidy() {
        const Gl& gl = tools.gl;
        gl.BindFramebuffer(GL_FRAMEBUFFER, 0);
        for (const GLenum one : {GL_SCISSOR_TEST, GL_BLEND, GL_DEPTH_TEST, GL_STENCIL_TEST, GL_CULL_FACE}) gl.Disable(one);
        colorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        gl.Viewport(0, 0, size.width, size.height);
        gl.ActiveTexture(GL_TEXTURE0);
        gl.BindTexture(GL_TEXTURE_2D, 0);
        if (kHasEs3) {
            gl.ReadBuffer(GL_BACK);
            gl.Disable(GL_RASTERIZER_DISCARD);
            gl.BindBuffer(GL_PIXEL_PACK_BUFFER, 0);
            gl.BindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
        }
    }
    void fill(int x, int y, int width, int height, Pixel colour, float alpha = 0) {
        tools.gl.Enable(GL_SCISSOR_TEST);
        scissor(x, y, width, height);
        tools.gl.ClearColor(float(colour[0]) / 255, float(colour[1]) / 255, float(colour[2]) / 255, alpha);
        tools.gl.Clear(GL_COLOR_BUFFER_BIT);
        tools.gl.Disable(GL_SCISSOR_TEST);
    }
    // Each frame in a colour of its own, see through, with a red corner at the bottom left and a green one at the top right.
    void drawFrame(std::int64_t frame) {
        tidy();
        const int width = size.width / 10, height = size.height / 10;
        fill(0, 0, size.width, size.height, colourOf(frame), 0.3f);
        fill(0, 0, width, height, {255, 0, 0, 0});
        fill(size.width - width, size.height - height, width, height, {0, 255, 0, 0});
        tools.gl.Enable(GL_SCISSOR_TEST);  // left like this, as the game does now and then
        scissor(3, 4, 5, 6);
    }

    Tools tools;
    EGLDisplay display = EGL_NO_DISPLAY;
    EGLConfig config = nullptr;
    EGLContext context = EGL_NO_CONTEXT;
    EGLSurface surface = EGL_NO_SURFACE;
    Size size;
    decltype(&::glScissor) scissor = nullptr;
    decltype(&::glColorMask) colorMask = nullptr;
    decltype(&::glBlendFunc) blendFunc = nullptr;
    GLuint texture = 0, framebuffer = 0, buffer = 0;  // some that the game may leave bound

private:
    template <class Function>
    void find(const char* name, Function& into) {
        into = reinterpret_cast<Function>(tools.egl.GetProcAddress(name));
        REQUIRE(into);
    }
    EGLContext newContext() {
        const EGLint attributes[] = {EGL_CONTEXT_CLIENT_VERSION, options_.versionNumber, EGL_NONE};
        const EGLContext made = tools.egl.CreateContext(display, config, EGL_NO_CONTEXT, attributes);
        REQUIRE(made != EGL_NO_CONTEXT);
        return made;
    }
    EGLSurface newSurface(Size wanted) {
        const EGLint attributes[] = {EGL_WIDTH, wanted.width, EGL_HEIGHT, wanted.height, EGL_NONE};
        const EGLSurface made = tools.egl.CreatePbufferSurface(display, config, attributes);
        REQUIRE(made != EGL_NO_SURFACE);
        return made;
    }
    void makeOwnThings() {
        const Gl& gl = tools.gl;
        gl.GenTextures(1, &texture);
        gl.BindTexture(GL_TEXTURE_2D, texture);
        gl.TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 32, 32, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        gl.GenFramebuffers(1, &framebuffer);
        gl.BindFramebuffer(GL_FRAMEBUFFER, framebuffer);
        gl.FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
        REQUIRE(gl.CheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
        gl.GenBuffers(1, &buffer);
        gl.BindBuffer(GL_ARRAY_BUFFER, buffer);
        gl.BufferData(GL_ARRAY_BUFFER, 64, nullptr, GL_STATIC_DRAW);
        gl.BindBuffer(GL_ARRAY_BUFFER, 0);
        tidy();
        REQUIRE(gl.GetError() == GL_NO_ERROR);
    }

    Options options_;
    decltype(&::eglTerminate) terminate_ = nullptr;
};

bool same(Pixel a, Pixel b) {
    for (std::size_t i = 0; i < a.size(); i += 1) {
        if (std::abs(a[i] - b[i]) > 1) return false;
    }
    return true;
}

// What is wrong with the video's picture of this frame, or nothing: colours, alpha, corners and black bars.
std::string faultIn(const Image& image, std::int64_t frame, Size picture) {
    const Box box = fitInto(picture, image.size);
    const int right = box.x + box.width - 1, top = box.y + box.height - 1;
    const int middleX = box.x + box.width / 2, middleY = box.y + box.height / 2;
    const Pixel colour = colourOf(frame), black{0, 0, 0, 255}, red{255, 0, 0, 255}, green{0, 255, 0, 255};
    std::string faults;
    const auto expect = [&](const char* where, int x, int y, Pixel wanted) {
        const Pixel found = image.at(x, y);
        if (same(found, wanted)) return;
        faults += std::string(where) + " is";
        for (const int part : found) faults += " " + std::to_string(part);
        faults += "; ";
    };
    expect("the middle", middleX, middleY, colour);
    expect("the left edge", box.x, middleY, colour);
    expect("the right edge", right, middleY, colour);
    expect("the bottom edge", middleX, box.y, colour);
    expect("the top edge", middleX, top, colour);
    expect("the corner at the top left", box.x, top, colour);
    expect("the corner at the bottom right", right, box.y, colour);
    expect("the corner at the bottom left", box.x, box.y, red);
    expect("the corner at the top right", right, top, green);
    // The corners are a tenth of the picture. Three pixels away from their edge, because scaling makes it soft.
    expect("the end of the red corner", box.x + box.width / 10 - 3, box.y + box.height / 10 - 3, red);
    expect("beside the red corner", box.x + box.width / 10 + 3, box.y, colour);
    expect("above the red corner", box.x, box.y + box.height / 10 + 3, colour);
    if (box.x > 0) {
        expect("the left bar", 0, middleY, black);
        expect("the end of the left bar", box.x - 1, middleY, black);
        expect("the beginning of the right bar", right + 1, middleY, black);
        expect("the right bar", image.size.width - 1, middleY, black);
    }
    if (box.y > 0) {
        expect("the bottom bar", middleX, 0, black);
        expect("the end of the bottom bar", middleX, box.y - 1, black);
        expect("the beginning of the top bar", middleX, top + 1, black);
        expect("the top bar", middleX, image.size.height - 1, black);
    }
    return faults;
}

GameGraphics readGraphics(const Tools& tools) {
    const auto info = GameGraphics::read(tools.egl, tools.gl);
    REQUIRE_MESSAGE(info.has_value(), info.error());
    return *info;
}

std::vector<CapturePath> paths() {
    if (kHasEs3) return {CapturePath::blit, CapturePath::copy};
    return {CapturePath::copy};
}

std::string nameOf(CapturePath path) { return path == CapturePath::blit ? "blit" : "copy"; }

// Does one piece of work after the other on a thread of its own, and the caller waits for each.
class Worker {
public:
    ~Worker() {
        work_ = nullptr;
        begin_.release();
        thread_.join();
    }
    void run(std::function<void()> work) {
        work_ = std::move(work);
        begin_.release();
        done_.acquire();
    }

private:
    std::function<void()> work_;
    std::binary_semaphore begin_{0}, done_{0};
    std::thread thread_{[this] {
        for (;;) {
            begin_.acquire();
            if (!work_) return;
            work_();
            done_.release();
        }
    }};
};

// A game and an encoder thread that take turns, for the cases in which the order counts.
class Stage {
public:
    Stage(Game& game, const Tools& tools, CapturePath path)
        : game_(game), tools_(tools), info_(readGraphics(tools)),
          grabber(tools.egl, tools.gl, withPath(info_, path), ContextMark(tools.egl, tools.gl), queue) {
        info_ = withPath(info_, path);
        encoder_.run([&] {
            auto opened = EncoderCanvas::open(tools_.egl, tools_.gl, info_, EGLNativeWindowType{}, kVideo, queue);
            if (opened) canvas_ = std::move(*opened);
            else problem = opened.error();
        });
    }
    ~Stage() {
        close();
        grabber.release();
    }
    void close() {
        encoder_.run([&] { canvas_.reset(); });
    }

    // Draws the frame and grabs it.
    Outcome film(std::int64_t frame, std::uint64_t file = 0) {
        game_.drawFrame(frame);
        return grabber.grab(frame, file);
    }
    // The next picture on its way, as it is in the video. A pbuffer keeps its content after the swap.
    std::optional<Image> next() {
        std::optional<Image> image;
        encoder_.run([&] {
            const std::optional<SharedPicture> picture = queue.receive(steadyNow());
            if (!picture) return;
            last = *picture;
            canvas_->show(*picture);
            const Status drawn = canvas_->draw(steadyNow());
            if (drawn) image = readImage(tools_.gl, kVideo);
            else problem = drawn.error();
        });
        return image;
    }
    // Both, and what is wrong then.
    std::string filmAndLook(std::int64_t frame) {
        if (film(frame) != Outcome::taken) return "not taken: " + grabber.failure();
        const auto image = next();
        return image ? faultIn(*image, frame, game_.size) : "nothing drawn: " + problem;
    }
    void onEncoder(const std::function<void(EncoderCanvas&)>& work) {
        encoder_.run([&] { work(*canvas_); });
    }

private:
    static GameGraphics withPath(GameGraphics info, CapturePath path) {
        info.path = path;
        return info;
    }

    Game& game_;
    const Tools& tools_;
    GameGraphics info_;
    std::unique_ptr<EncoderCanvas> canvas_;
    Worker encoder_;

public:
    PictureQueue queue;
    FrameGrabber grabber;
    std::string problem;
    SharedPicture last;  // as it came out of the queue
};

struct Film {
    int pictures = 0;     // that reached the encoder in the right order
    int files = 0;        // that began with the right picture
    std::string problem;  // on the game's side or on the encoder's side
    std::string fault;    // in the first picture that is not as it should be
    std::string changes;  // of the game's OpenGL state
    std::string canvas;
};

constexpr int kFrames = 200;
constexpr int kFramesPerFile = 50;

// Both threads at work, as in a real recording. The game's picture has sizes[0] first, sizes[1] after 50 frames and so on. When
// every texture is in use, the same frame is tried again, so that all of them have to arrive.
Film makeFilm(Game& game, const Tools& tools, const GameGraphics& info, Size video, const std::vector<Size>& sizes) {
    const auto sizeAt = [&](std::int64_t frame) { return sizes[std::min(std::size_t(frame) / 50, sizes.size() - 1)]; };
    Film film;
    std::string gameProblem;
    PictureQueue queue;
    std::atomic<bool> filmed = false, given = false;

    std::thread encoder([&] {
        const auto canvas = EncoderCanvas::open(tools.egl, tools.gl, info, EGLNativeWindowType{}, video, queue);
        if (!canvas) {
            film.problem = canvas.error();
            given = true;
            return;
        }
        film.canvas = (*canvas)->description();
        Nanos time = kSecond;
        for (;;) {
            const bool last = filmed;
            const auto picture = queue.receive(steadyNow() + 5 * kMillisecond);
            if (picture) {
                if (picture->file != 0 && picture->file == std::uint64_t(film.files) + 1 && picture->slot == film.files * kFramesPerFile) {
                    film.files += 1;
                }
                if (picture->slot == film.pictures) film.pictures += 1;
                (*canvas)->show(*picture);
            } else if (last) {
                break;
            }
            if (!(*canvas)->hasPicture()) continue;
            time += 16 * kMillisecond;
            const Status drawn = (*canvas)->draw(time);  // without a new picture it repeats the one before
            if (!drawn && film.problem.empty()) film.problem = drawn.error();
            const std::int64_t frame = film.pictures - 1;
            const std::string fault = faultIn(readImage(tools.gl, video), frame, sizeAt(frame));
            if (!fault.empty() && film.fault.empty()) film.fault = "frame " + std::to_string(frame) + ": " + fault;
        }
    });

    while (!queue.ready() && !given) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    FrameGrabber grabber(tools.egl, tools.gl, info, ContextMark(tools.egl, tools.gl), queue);
    const Nanos deadline = steadyNow() + 60 * kSecond;
    for (int frame = 0; frame < kFrames && !given && gameProblem.empty(); frame += 1) {
        game.resize(sizeAt(frame));
        game.drawFrame(frame);
        const std::uint64_t file = frame % kFramesPerFile == 0 ? std::uint64_t(frame / kFramesPerFile) + 1 : 0;
        const GlState before = GlState::read(game.tools.gl);
        Outcome outcome = grabber.grab(frame, file);
        while (outcome == Outcome::busy && steadyNow() < deadline) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            outcome = grabber.grab(frame, file);
        }
        const std::string changes = before.changesTo(GlState::read(game.tools.gl));
        if (film.changes.empty()) film.changes = changes;
        if (outcome == Outcome::busy) gameProblem = "every texture stays in use";
        if (outcome == Outcome::failed) gameProblem = grabber.failure();
    }
    filmed = true;
    queue.wake();
    encoder.join();
    grabber.release();
    if (film.problem.empty()) film.problem = gameProblem;
    if (film.problem.empty() && game.tools.gl.GetError() != GL_NO_ERROR) film.problem = "the game finds an OpenGL error";
    return film;
}

// What was written to the log since it was made.
class Listener {
public:
    Listener() {
        lines().clear();
        setLogSink([](LogLevel, std::string_view line) { lines() += std::string(line) + "\n"; });
    }
    ~Listener() { setLogSink(nullptr); }
    bool heard(std::string_view text) const { return lines().find(text) != std::string::npos; }

private:
    static std::string& lines() {
        static std::string all;
        return all;
    }
};

// A driver that refuses to share with a context asked for with any other number.
template <EGLint kNumber>
EGLContext createStrictly(EGLDisplay display, EGLConfig config, EGLContext share, const EGLint* attributes) {
    for (const EGLint* one = attributes; *one != EGL_NONE; one += 2) {
        if (one[0] == EGL_CONTEXT_CLIENT_VERSION && one[1] != kNumber) return EGL_NO_CONTEXT;
    }
    return g_watch.real.egl.CreateContext(display, config, share, attributes);
}

GLenum endlessError() { return GL_INVALID_OPERATION; }

}  // namespace

TEST_CASE("graphics: 200 of 200 pictures arrive, and the game notices nothing") {
    struct Case {
        const char* name;
        Game::Options game;
        std::vector<Size> sizes;
        bool copy = false;
        Size video = kVideo;
    };
    // Smaller, larger, only a little narrower, on its side: always while pictures of the size before are still on their way.
    const std::vector<Size> changing{kPicture, {480, 360}, {1000, 700}, {760, 360}};
    const std::vector<Size> turning{{360, 800}, kPicture, {300, 600}, {1600, 720}};
    const std::vector<Case> cases{
        {"same size", {.size = kVideo}, {kVideo}},
        {"same size, copy", {.size = kVideo}, {kVideo}, true},
        {"scaled down", {}, {kPicture}},
        {"scaled down, copy", {}, {kPicture}, true},
        {"a video in steps of 16", {}, {kPicture}, false, {576, 256}},
        {"a video in steps of 16, copy", {}, {kPicture}, true, {576, 256}},
        {"multisampled", {.samples = 4}, {kPicture}},
        {"without alpha", {.alpha = 0}, {kPicture}},
        {"without alpha, copy", {.alpha = 0}, {kPicture}, true},
        {"size changes", {}, changing},
        {"size changes, copy", {}, changing, true},
        {"size changes, without alpha, copy", {.alpha = 0}, changing, true},
        {"size changes, multisampled", {.samples = 4}, changing},
        {"turned", {.size = {360, 800}}, turning},
        {"turned, copy", {.size = {360, 800}}, turning, true},
    };
    for (const Case& one : cases) {
        CAPTURE(std::string(one.name));
        Game game(one.game);
        const Tools tools = watchedTools();
        GameGraphics info = readGraphics(tools);
        CHECK(info.path == (kHasEs3 && one.game.samples == 0 ? CapturePath::blit : CapturePath::copy));
        if (one.copy) info.path = CapturePath::copy;
        const Film film = makeFilm(game, tools, info, one.video, one.sizes);
        CHECK(film.problem == "");
        CHECK(film.fault == "");
        CHECK(film.changes == "");
        CHECK(film.pictures == kFrames);
        CHECK(film.files == kFrames / kFramesPerFile);
        CHECK(film.canvas.starts_with("RGB"));
        CHECK(g_watch.nothingLeft());
        CHECK(g_watch.gameWaited == 0);
    }
}

TEST_CASE("graphics: a driver that only shares contexts asked for with the game's number") {
    for (const int number : {2, 3}) {
        if (number == 3 && !kHasEs3) continue;
        for (const CapturePath path : paths()) {
            CAPTURE(number);
            CAPTURE(nameOf(path));
            Game game({.versionNumber = number});
            Tools tools = watchedTools();
            tools.egl.CreateContext = number == 2 ? createStrictly<2> : createStrictly<3>;
            GameGraphics info = readGraphics(tools);
            info.path = path;
            const Film film = makeFilm(game, tools, info, kVideo, {kPicture});
            CHECK(film.problem == "");
            CHECK(film.fault == "");
            CHECK(film.changes == "");
            CHECK(film.pictures == kFrames);
        }
    }
}

TEST_CASE("graphics: without a second context there is an error, a log line for every try, and nothing left behind") {
    Game game({});
    Tools tools = watchedTools();
    tools.egl.MakeCurrent = [](EGLDisplay display, EGLSurface draw, EGLSurface read, EGLContext context) {
        if (context == EGL_NO_CONTEXT) return g_watch.real.egl.MakeCurrent(display, draw, read, context);
        return EGLBoolean(EGL_FALSE);
    };
    const GameGraphics info = readGraphics(tools);
    PictureQueue queue;
    const Listener log;
    std::string problem;
    std::thread([&] {
        const auto canvas = EncoderCanvas::open(tools.egl, tools.gl, info, EGLNativeWindowType{}, kVideo, queue);
        if (!canvas) problem = canvas.error();
    }).join();
    CHECK(problem != "");
    for (const char* tried : {"RGBA 8888 recordable, version 2", "RGBA 8888 recordable, version 3", "RGBX 8888 recordable, version 2",
                              "RGBA 8888, version 2", "RGBA 8888, version 3", "the game's config, version 2", "the game's config, version 3"}) {
        CAPTURE(std::string(tried));
        CHECK(log.heard(tried));
    }
    CHECK_FALSE(queue.ready());
    CHECK(g_watch.nothingLeft());
}

TEST_CASE("graphics: with equal sizes every pixel arrives as it was") {
    for (const CapturePath path : paths()) {
        CAPTURE(nameOf(path));
        Game game({.size = kVideo});
        const Tools tools = watchedTools();
        Stage stage(game, tools, path);
        REQUIRE(stage.problem == "");
        game.drawFrame(1);
        for (int i = 0; i < 300; i += 1) {  // single pixels, lines and small boxes
            game.fill(i * 97 % kVideo.width, i * 61 % kVideo.height, 1 + i % 7, 1 + i % 5, colourOf(i * 5 + 3), 1);
        }
        const Image drawn = readImage(game.tools.gl, kVideo);
        REQUIRE(stage.grabber.grab(0, 0) == Outcome::taken);
        const auto arrived = stage.next();
        REQUIRE(arrived);
        int different = 0;
        for (std::size_t i = 0; i < drawn.pixels.size(); i += 1) {
            Pixel wanted = drawn.pixels[i];
            wanted[3] = 255;
            different += arrived->pixels[i] != wanted;
        }
        CHECK(different == 0);
    }
}

TEST_CASE("graphics: whatever the game leaves switched on or bound") {
    struct LeftOver {
        const char* name;
        bool es3;
        void (*leave)(Game&);
    };
    const std::vector<LeftOver> all{
        // First, right after a new size: whoever clears the bars in the game's context fails with these.
        {"no colour is written", false, [](Game& g) { g.colorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE); }},
        {"nothing is drawn", true, [](Game& g) { g.tools.gl.Enable(GL_RASTERIZER_DISCARD); }},
        {"nothing", false, [](Game&) {}},
        {"the scissor test off", false, [](Game& g) { g.tools.gl.Disable(GL_SCISSOR_TEST); }},
        {"blending to nothing", false, [](Game& g) {
             g.tools.gl.Enable(GL_BLEND);
             g.blendFunc(GL_ZERO, GL_ZERO);
         }},
        {"depth, stencil and culling", false, [](Game& g) {
             for (const GLenum one : {GL_DEPTH_TEST, GL_STENCIL_TEST, GL_CULL_FACE}) g.tools.gl.Enable(one);
         }},
        {"a tiny viewport", false, [](Game& g) { g.tools.gl.Viewport(1, 1, 1, 1); }},
        {"a framebuffer of its own", false, [](Game& g) { g.tools.gl.BindFramebuffer(GL_FRAMEBUFFER, g.framebuffer); }},
        {"a texture", false, [](Game& g) { g.tools.gl.BindTexture(GL_TEXTURE_2D, g.texture); }},
        {"another texture unit", false, [](Game& g) {
             g.tools.gl.ActiveTexture(GL_TEXTURE3);
             g.tools.gl.BindTexture(GL_TEXTURE_2D, g.texture);
         }},
        {"no buffer to read from", true, [](Game& g) { g.tools.gl.ReadBuffer(GL_NONE); }},
        {"a framebuffer of its own that reads from nothing", true, [](Game& g) {
             g.tools.gl.BindFramebuffer(GL_FRAMEBUFFER, g.framebuffer);
             g.tools.gl.ReadBuffer(GL_NONE);
         }},
        {"a framebuffer only for reading", true, [](Game& g) { g.tools.gl.BindFramebuffer(GL_READ_FRAMEBUFFER, g.framebuffer); }},
        {"a framebuffer only for drawing", true, [](Game& g) { g.tools.gl.BindFramebuffer(GL_DRAW_FRAMEBUFFER, g.framebuffer); }},
        {"pixel buffers", true, [](Game& g) {
             g.tools.gl.BindBuffer(GL_PIXEL_PACK_BUFFER, g.buffer);
             g.tools.gl.BindBuffer(GL_PIXEL_UNPACK_BUFFER, g.buffer);
         }},
    };
    for (const CapturePath path : paths()) {
        Game game({});
        const Tools tools = watchedTools();
        Stage stage(game, tools, path);
        REQUIRE(stage.problem == "");
        std::int64_t frame = 0;
        for (const Size size : {kPicture, Size{480, 360}, Size{1000, 700}}) {
            game.resize(size);
            for (const LeftOver& one : all) {
                if (one.es3 && !kHasEs3) continue;
                CAPTURE(nameOf(path));
                CAPTURE(size.width);
                CAPTURE(std::string(one.name));
                frame += 1;
                game.drawFrame(frame);
                one.leave(game);
                const GlState before = GlState::read(game.tools.gl);
                CHECK(stage.grabber.grab(frame, 0) == Outcome::taken);
                CHECK(before.changesTo(GlState::read(game.tools.gl)) == "");
                CHECK(game.tools.gl.GetError() == GL_NO_ERROR);
                const auto image = stage.next();
                REQUIRE(image);
                CHECK(faultIn(*image, frame, size) == "");
            }
        }
    }
}

TEST_CASE("graphics: when every texture is in use the picture is left out, and OpenGL is only asked for the mark") {
    for (const CapturePath path : paths()) {
        CAPTURE(nameOf(path));
        Game game({});
        Tools tools = watchedTools();
        const Tools good = tools;
        Stage stage(game, tools, path);
        REQUIRE(stage.problem == "");
        for (int frame = 0; frame < kSharedTextures; frame += 1) CHECK(stage.film(frame) == Outcome::taken);
        tools.gl = Gl{};  // now every other call would crash
        tools.gl.GetShaderiv = good.gl.GetShaderiv;
        CHECK(stage.film(4, 9) == Outcome::busy);
        CHECK(stage.film(5, 9) == Outcome::busy);
        tools.gl = good.gl;

        // The newest picture stays on show for repeats, so it takes a second one to set a texture free.
        CHECK(stage.next());
        CHECK_FALSE(stage.last.afterBusy);
        CHECK(stage.film(6, 9) == Outcome::busy);
        CHECK(stage.next());
        CHECK(stage.film(7, 9) == Outcome::taken);
        CHECK(stage.next());
        CHECK(stage.next());
        CHECK_FALSE(stage.last.afterBusy);
        const auto image = stage.next();
        REQUIRE(image);
        CHECK(stage.last.slot == 7);
        CHECK(stage.last.file == 9);
        CHECK(stage.last.afterBusy);
        CHECK(faultIn(*image, 7, kPicture) == "");
        CHECK(stage.film(8) == Outcome::taken);
        CHECK(stage.next());
        CHECK_FALSE(stage.last.afterBusy);
        CHECK(stage.last.file == 0);
    }
}

TEST_CASE("graphics: a texture that the chip is still reading does not go back to the game before it has been read") {
    Game game({});
    for (const bool recovers : {true, false}) {
        CAPTURE(recovers);
        Tools tools = watchedTools();
        const Tools good = tools;
        // The marks behind the encoder's drawing are not reached.
        tools.gl.ClientWaitSync = [](GLsync, GLbitfield, GLuint64) { return GLenum(GL_TIMEOUT_EXPIRED); };
        tools.egl.ClientWaitSyncKHR = [](EGLDisplay, EGLSyncKHR, EGLint, EGLTimeKHR) { return EGLint(EGL_TIMEOUT_EXPIRED_KHR); };
        {
            const Listener log;
            Stage stage(game, tools, paths().front());
            REQUIRE(stage.problem == "");
            for (int frame = 0; frame < kSharedTextures; frame += 1) CHECK(stage.film(frame) == Outcome::taken);
            for (int frame = 0; frame < kSharedTextures; frame += 1) {
                const auto image = stage.next();
                REQUIRE(image);
                CHECK(faultIn(*image, frame, kPicture) == "");
                CHECK(stage.film(10 + frame) == Outcome::busy);
            }
            CHECK(log.heard("still being read"));

            // Now only the picture on show is left, and no other can come.
            std::string problem;
            const auto repeat = [&](EncoderCanvas& canvas) {
                const Status drawn = canvas.draw(steadyNow());
                problem = drawn ? "" : drawn.error();
            };
            stage.onEncoder(repeat);
            CHECK(problem == "");
            CHECK(stage.film(20) == Outcome::busy);
            if (recovers) {
                tools = good;
                stage.onEncoder(repeat);
                CHECK(problem == "");
                for (int frame = 1; frame < kSharedTextures; frame += 1) CHECK(stage.film(20 + frame) == Outcome::taken);
                CHECK(stage.film(30) == Outcome::busy);
                for (int frame = 1; frame < kSharedTextures; frame += 1) {
                    const auto image = stage.next();
                    REQUIRE(image);
                    CHECK(faultIn(*image, 20 + frame, kPicture) == "");
                }
            } else {  // better an end with a saved video than a still picture for the rest of it
                const Nanos begin = steadyNow();
                while (problem.empty() && steadyNow() - begin < 10 * kSecond) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(20));
                    stage.onEncoder(repeat);
                }
                CHECK(problem.find("does not finish reading") != std::string::npos);
                CHECK(steadyNow() - begin > 2 * kSecond);
            }
        }
        CHECK(g_watch.nothingLeft());
    }
}

TEST_CASE("graphics: moments in which the chip is late do not add up") {
    static std::atomic<bool> late;
    for (const CapturePath path : paths()) {
        CAPTURE(nameOf(path));
        Game game({});
        Tools tools = watchedTools();
        late = false;
        tools.gl.ClientWaitSync = [](GLsync fence, GLbitfield flags, GLuint64 atMost) {
            if (late.exchange(false)) return GLenum(GL_TIMEOUT_EXPIRED);
            return g_watch.real.gl.ClientWaitSync(fence, flags, atMost);
        };
        tools.egl.ClientWaitSyncKHR = [](EGLDisplay display, EGLSyncKHR fence, EGLint flags, EGLTimeKHR atMost) {
            if (late.exchange(false)) return EGLint(EGL_TIMEOUT_EXPIRED_KHR);
            return g_watch.real.egl.ClientWaitSyncKHR(display, fence, flags, atMost);
        };
        {
            Stage stage(game, tools, path);
            REQUIRE(stage.problem == "");
            for (int frame = 0; frame < 60; frame += 1) {
                CAPTURE(frame);
                late = frame % 10 == 5;  // six times, and there are four textures
                CHECK(stage.filmAndLook(frame) == "");
                CHECK_FALSE(late);
            }
            // None of them is lost: all but the one on show can be on their way at once.
            for (int frame = 1; frame < kSharedTextures; frame += 1) CHECK(stage.film(60 + frame) == Outcome::taken);
        }
        CHECK(g_watch.nothingLeft());
    }
}

TEST_CASE("graphics: errors of OpenGL that never end do not hang anything") {
    for (const CapturePath path : paths()) {
        CAPTURE(nameOf(path));
        Game game({});
        Tools tools = watchedTools();
        const Tools good = tools;
        {
            Stage stage(game, tools, path);
            REQUIRE(stage.problem == "");
            tools.gl.GetError = endlessError;
            game.drawFrame(1);
            const GlState before = GlState::read(game.tools.gl);
            CHECK(stage.grabber.grab(1, 0) == Outcome::failed);
            CHECK(before.changesTo(GlState::read(game.tools.gl)) == "");
            CHECK(stage.grabber.failure().find("0x502") != std::string::npos);
            CHECK(readGraphics(tools).describe(tools.egl, tools.gl) != "");
            stage.grabber.release();
            tools = good;
        }
        CHECK(g_watch.nothingLeft());

        tools.gl.GetError = endlessError;
        Stage never(game, tools, path);
        CHECK(never.problem.find("0x502") != std::string::npos);
        CHECK_FALSE(never.queue.ready());
        never.grabber.release();
        CHECK(g_watch.nothingLeft());
    }
}

TEST_CASE("graphics: a copy that fails gives its texture back and restores the game's state") {
    Game game({});
    for (const CapturePath path : paths()) {
        CAPTURE(nameOf(path));
        Tools tools = watchedTools();
        const Tools good = tools;
        {
            Stage stage(game, tools, path);
            REQUIRE(stage.problem == "");
            // The driver refuses the framebuffer around our texture, or the copy itself.
            for (const bool framebuffer : {true, false}) {
                if (framebuffer && path == CapturePath::copy) continue;
                CAPTURE(framebuffer);
                if (framebuffer) tools.gl.CheckFramebufferStatus = [](GLenum) { return GLenum(GL_FRAMEBUFFER_UNSUPPORTED); };
                tools.gl.BlitFramebuffer = [](GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLbitfield, GLenum) {
                    g_watch.real.gl.Enable(GL_NONE);  // GL_INVALID_ENUM, 0x500
                };
                tools.gl.CopyTexSubImage2D = [](GLenum, GLint, GLint, GLint, GLint, GLint, GLsizei, GLsizei) {
                    g_watch.real.gl.Enable(GL_NONE);
                };
                tools.gl.CopyTexImage2D = [](GLenum, GLint, GLenum, GLint, GLint, GLsizei, GLsizei, GLint) {
                    g_watch.real.gl.Enable(GL_NONE);
                };
                for (int i = 0; i < 2 * kSharedTextures; i += 1) {  // more often than there are textures
                    game.drawFrame(i);
                    game.tools.gl.BindFramebuffer(GL_FRAMEBUFFER, game.framebuffer);
                    game.tools.gl.BindTexture(GL_TEXTURE_2D, game.texture);
                    const GlState before = GlState::read(game.tools.gl);
                    CHECK(stage.grabber.grab(i, 0) == Outcome::failed);
                    CHECK(stage.grabber.failure().find(framebuffer ? "0x8cdd" : "0x500") != std::string::npos);
                    CHECK(before.changesTo(GlState::read(game.tools.gl)) == "");
                    CHECK(game.tools.gl.GetError() == GL_NO_ERROR);
                }
                tools = good;
            }
            CHECK_FALSE(stage.next());  // none of them was sent
            CHECK(stage.filmAndLook(5) == "");
        }
        CHECK(g_watch.nothingLeft());
    }
}

TEST_CASE("graphics: a new size of the picture is checked for errors again") {
    for (const CapturePath path : paths()) {
        CAPTURE(nameOf(path));
        Game game({});
        Tools tools = watchedTools();
        const Tools good = tools;
        Stage stage(game, tools, path);
        REQUIRE(stage.problem == "");
        for (int frame = 0; frame < 5; frame += 1) CHECK(stage.filmAndLook(frame) == "");
        tools.gl.GetError = endlessError;
        CHECK(stage.film(5) == Outcome::taken);  // nobody asks any more, that could cost the game time
        game.resize({480, 360});
        CHECK(stage.film(6) == Outcome::failed);
        tools = good;
    }
}

TEST_CASE("graphics: each texture is checked for errors when it gets a new size, however late that is") {
    static int remade;
    Game game({});
    Tools tools = watchedTools();
    Stage stage(game, tools, CapturePath::copy);
    REQUIRE(stage.problem == "");
    for (int frame = 0; frame < kSharedTextures; frame += 1) CHECK(stage.film(frame) == Outcome::taken);
    for (int frame = 0; frame < kSharedTextures; frame += 1) CHECK(stage.next());

    // As when the memory of the graphics chip is only enough for three textures of the new size.
    remade = 0;
    tools.gl.CopyTexImage2D = [](GLenum target, GLint level, GLenum format, GLint x, GLint y, GLsizei width, GLsizei height, GLint border) {
        remade += 1;
        if (remade == kSharedTextures) g_watch.real.gl.Enable(GL_NONE);  // GL_INVALID_ENUM, 0x500
        else g_watch.real.gl.CopyTexImage2D(target, level, format, x, y, width, height, border);
    };
    game.resize({480, 360});
    const auto arrives = [&](std::int64_t frame) {
        const auto image = stage.next();
        REQUIRE(image);
        CHECK(faultIn(*image, frame, game.size) == "");
    };
    // The fourth texture is on show, so the first three get their new size, and those pictures are checked anyway.
    for (int frame = 10; frame < 13; frame += 1) CHECK(stage.film(frame) == Outcome::taken);
    for (int frame = 10; frame < 13; frame += 1) arrives(frame);
    // Now the third one is on show, and the fourth has its turn after two more pictures.
    for (int frame = 13; frame < 15; frame += 1) CHECK(stage.film(frame) == Outcome::taken);
    CHECK(remade == kSharedTextures - 1);
    CHECK(stage.film(15) == Outcome::failed);
    CHECK(remade == kSharedTextures);
    CHECK(stage.grabber.failure().find("0x500") != std::string::npos);
    CHECK(game.tools.gl.GetError() == GL_NO_ERROR);
    CHECK(stage.film(16) == Outcome::taken);
    CHECK(remade == kSharedTextures + 1);  // the same texture, and it does not count as one that fits
    for (const int frame : {13, 14, 16}) arrives(frame);
    for (int frame = 20; frame < 30; frame += 1) CHECK(stage.filmAndLook(frame) == "");
}

TEST_CASE("graphics: a new context of the game ends the copying and is left alone") {
    for (const CapturePath path : paths()) {
        CAPTURE(nameOf(path));
        Game game({});
        Tools tools = watchedTools();
        Stage stage(game, tools, path);
        REQUIRE(stage.problem == "");
        CHECK(stage.filmAndLook(0) == "");
        CHECK(stage.film(1) == Outcome::taken);  // still on its way when the context goes
        CHECK(stage.grabber.sameContext());

        game.replaceContext();
        CHECK_FALSE(stage.grabber.sameContext());
        game.drawFrame(2);
        const GlState before = GlState::read(game.tools.gl);
        CHECK(stage.grabber.grab(2, 0) == Outcome::failed);
        CHECK(stage.grabber.failure().find("new OpenGL context") != std::string::npos);
        tools.gl.DeleteFramebuffers = nullptr;  // a call would crash: our names may belong to the game now
        stage.grabber.release();
        CHECK(before.changesTo(GlState::read(game.tools.gl)) == "");

        // What was copied before is still there for the encoder.
        const auto image = stage.next();
        REQUIRE(image);
        CHECK(faultIn(*image, 1, kPicture) == "");
        stage.close();
        CHECK(g_watch.fences == 0);
        CHECK(g_watch.textures == 0);
    }
}

TEST_CASE("graphics: a new context at the address of the old one is not taken for it") {
    enum class Shaders { none, games, nextRecordings };  // who made the first shader of the new context, which has the name of ours
    static EGLContext address;
    for (const CapturePath path : paths()) {
        for (const Shaders shaders : {Shaders::none, Shaders::games, Shaders::nextRecordings}) {
            CAPTURE(nameOf(path));
            CAPTURE(int(shaders));
            Game game({});
            Tools tools = watchedTools();
            address = game.context;
            // Drivers give the address of a destroyed context out again, but nobody can say when.
            tools.egl.GetCurrentContext = [] { return address; };
            Stage stage(game, tools, path);
            REQUIRE(stage.problem == "");
            for (int frame = 0; frame < 2 * kSharedTextures; frame += 1) CHECK(stage.filmAndLook(frame) == "");
            CHECK(stage.film(8) == Outcome::taken);
            CHECK(stage.film(9) == Outcome::taken);
            CHECK(stage.next());
            CHECK(stage.next());
            CHECK(stage.grabber.sameContext());

            game.replaceContext();
            const Gl& gl = game.tools.gl;
            if (shaders == Shaders::games) {
                const char* source = "void main() { gl_FragColor = vec4(1.0); }";
                gl.ShaderSource(gl.CreateShader(GL_FRAGMENT_SHADER), 1, &source, nullptr);
            }
            std::optional<FrameGrabber> next;
            if (shaders == Shaders::nextRecordings) {
                next.emplace(tools.egl, tools.gl, readGraphics(tools), ContextMark(tools.egl, tools.gl), stage.queue);
            }
            std::array<GLuint, 8> textures{}, framebuffers{};  // they have the names that ours had
            gl.GenTextures(8, textures.data());
            gl.GenFramebuffers(8, framebuffers.data());
            for (std::size_t i = 0; i < 8; i += 1) {
                gl.BindTexture(GL_TEXTURE_2D, textures[i]);
                gl.TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 32, 32, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
                gl.BindFramebuffer(GL_FRAMEBUFFER, framebuffers[i]);
                gl.FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, textures[i], 0);
                game.fill(0, 0, 32, 32, colourOf(100 + std::int64_t(i)), 1);
            }
            game.drawFrame(10);
            REQUIRE(gl.GetError() == GL_NO_ERROR);

            const GlState before = GlState::read(gl);
            CHECK_FALSE(stage.grabber.sameContext());
            CHECK(stage.grabber.grab(10, 0) == Outcome::failed);
            CHECK(stage.grabber.failure().find("new OpenGL context") != std::string::npos);
            stage.grabber.release();
            CHECK_FALSE(stage.grabber.sameContext());
            CHECK(gl.GetError() == GL_NO_ERROR);
            CHECK(before.changesTo(GlState::read(gl)) == "");
            for (std::size_t i = 0; i < 8; i += 1) {
                CAPTURE(i);
                gl.BindFramebuffer(GL_FRAMEBUFFER, framebuffers[i]);
                CHECK(gl.CheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
                CHECK(same(readImage(gl, {32, 32}).at(16, 16), colourOf(100 + std::int64_t(i))));
            }
            game.tidy();
            if (next) {
                CHECK(next->sameContext());
                next->release();
            }
        }
    }
}

TEST_CASE("graphics: while the surface has no size the picture is left out") {
    for (const bool refused : {true, false}) {
        CAPTURE(refused);
        Game game({});
        Tools tools = watchedTools();
        const Tools good = tools;
        Stage stage(game, tools, paths().front());
        REQUIRE(stage.problem == "");
        if (refused) {
            tools.egl.QuerySurface = [](EGLDisplay, EGLSurface, EGLint, EGLint*) { return EGLBoolean(EGL_FALSE); };
        } else {
            tools.egl.QuerySurface = [](EGLDisplay, EGLSurface, EGLint, EGLint* value) {
                *value = 0;
                return EGLBoolean(EGL_TRUE);
            };
        }
        for (int i = 0; i < 2 * kSharedTextures; i += 1) CHECK(stage.film(i, 3) == Outcome::noSize);
        CHECK_FALSE(GameGraphics::read(tools.egl, tools.gl));
        tools = good;
        CHECK(stage.film(9, 3) == Outcome::taken);
        CHECK(stage.next());
        CHECK_FALSE(stage.last.afterBusy);  // that is only for an encoder that is late
    }
}

TEST_CASE("graphics: closing with pictures still on their way leaves nothing behind") {
    for (const CapturePath path : paths()) {
        CAPTURE(nameOf(path));
        Game game({});
        const Tools tools = watchedTools();
        Stage stage(game, tools, path);
        REQUIRE(stage.problem == "");
        CHECK(stage.filmAndLook(0) == "");
        for (int frame = 1; frame < kSharedTextures; frame += 1) CHECK(stage.film(frame) == Outcome::taken);
        CHECK(g_watch.fences > 0);
        stage.close();
        CHECK(stage.film(9) == Outcome::busy);
        stage.grabber.release();
        CHECK(g_watch.nothingLeft());
    }
}

TEST_CASE("graphics: the encoder waits for the copy, draws it, gives it its time and hands it over") {
    static std::string calls;
    static Nanos time;
    Game game({});
    Tools tools = watchedTools();
    tools.gl.WaitSync = [](GLsync fence, GLbitfield flags, GLuint64 atMost) {
        calls += "wait ";
        g_watch.real.gl.WaitSync(fence, flags, atMost);
    };
    tools.egl.WaitSyncKHR = [](EGLDisplay display, EGLSyncKHR fence, EGLint flags) {
        calls += "wait ";
        return g_watch.real.egl.WaitSyncKHR(display, fence, flags);
    };
    // A texture shows what another context has put into it only when it is bound after the wait.
    tools.gl.BindTexture = [](GLenum target, GLuint texture) {
        if (std::this_thread::get_id() != g_watch.game) calls += "bind ";
        g_watch.real.gl.BindTexture(target, texture);
    };
    tools.gl.DrawArrays = [](GLenum mode, GLint first, GLsizei count) {
        calls += "draw ";
        g_watch.real.gl.DrawArrays(mode, first, count);
    };
    tools.egl.PresentationTimeANDROID = [](EGLDisplay, EGLSurface, EGLnsecsANDROID at) {
        calls += "time ";
        time = at;
        return EGLBoolean(EGL_TRUE);
    };
    tools.egl.SwapBuffers = [](EGLDisplay, EGLSurface) {
        calls += "swap ";
        return EGLBoolean(EGL_TRUE);
    };
    Stage stage(game, tools, paths().front());
    REQUIRE(stage.problem == "");
    calls.clear();
    stage.onEncoder([](EncoderCanvas& canvas) {
        CHECK_FALSE(canvas.hasPicture());
        CHECK_FALSE(canvas.draw(1));
    });
    CHECK(calls == "");
    CHECK(stage.film(0) == Outcome::taken);
    CHECK(stage.next());
    CHECK(calls == "wait bind draw time swap ");
    calls.clear();
    stage.onEncoder([](EncoderCanvas& canvas) {
        CHECK(canvas.hasPicture());
        CHECK(canvas.draw(5'123'456'789));
    });
    CHECK(calls == "bind draw time swap ");  // the same picture again
    CHECK(time == 5'123'456'789);

    // A picture without its time, or one the encoder did not get, must not go unnoticed.
    tools.egl.SwapBuffers = [](EGLDisplay, EGLSurface) { return EGLBoolean(EGL_FALSE); };
    std::string problem;
    const auto drawAgain = [&](EncoderCanvas& canvas) {
        const Status drawn = canvas.draw(5'200'000'000);
        problem = drawn ? "" : drawn.error();
    };
    stage.onEncoder(drawAgain);
    CHECK(problem.find("EGL error") != std::string::npos);
    calls.clear();
    tools.egl.SwapBuffers = [](EGLDisplay, EGLSurface) {
        calls += "swap ";
        return EGLBoolean(EGL_TRUE);
    };
    tools.egl.PresentationTimeANDROID = [](EGLDisplay, EGLSurface, EGLnsecsANDROID) { return EGLBoolean(EGL_FALSE); };
    stage.onEncoder(drawAgain);
    CHECK(problem.find("EGL error") != std::string::npos);
    CHECK(calls == "bind draw ");
}

TEST_CASE("graphics: what the game's context is like") {
    Game game({.samples = 4, .alpha = 0});
    const Tools tools = watchedTools();
    game.drawFrame(0);
    game.tools.gl.BindFramebuffer(GL_FRAMEBUFFER, game.framebuffer);
    const GlState before = GlState::read(game.tools.gl);
    const GameGraphics info = readGraphics(tools);
    CHECK(info.display == game.display);
    CHECK(info.context == game.context);
    CHECK(info.config == game.config);
    CHECK(info.version == GDR_DRIVER_VERSION);
    CHECK(info.samples == 4);  // of the back buffer, not of the framebuffer that is bound
    CHECK(info.alphaBits == 0);
    CHECK(info.picture == kPicture);
    CHECK(info.path == CapturePath::copy);
    const std::string text = info.describe(tools.egl, tools.gl);
    CAPTURE(text);
    CHECK(before.changesTo(GlState::read(game.tools.gl)) == "");
    CHECK(game.tools.gl.GetError() == GL_NO_ERROR);
    for (const char* part : {"OpenGL ES", "llvmpipe", "800x360", "4 samples", "alpha 0", "viewport 0 0 800 360", "copy", "asked for as version 2"}) {
        CAPTURE(std::string(part));
        CHECK(text.find(part) != std::string::npos);
    }

    std::string problem;
    std::thread([&] {
        const auto none = GameGraphics::read(tools.egl, tools.gl);
        if (!none) problem = none.error();
    }).join();
    CHECK(problem.find("no OpenGL context") != std::string::npos);
}

TEST_CASE("graphics: drivers with fewer kinds of fences") {
    Game game({});
    for (const bool eglFences : {true, false}) {
        CAPTURE(eglFences);
        Tools tools = watchedTools();
        tools.gl.FenceSync = nullptr;  // a driver without all functions of ES 3 counts as ES 2
        if (!eglFences) tools.egl.CreateSyncKHR = nullptr;
        tools.egl.WaitSyncKHR = nullptr;
        CHECK(tools.gl.majorVersion() == 2);
        const CapturePath path = readGraphics(tools).path;
        CHECK(path == CapturePath::copy);
        {
            Stage stage(game, tools, path);
            REQUIRE(stage.problem == "");
            for (int frame = 0; frame < 10; frame += 1) CHECK(stage.filmAndLook(frame) == "");
        }
        CHECK(g_watch.nothingLeft());
        CHECK((g_watch.gameWaited > 0) == !eglFences);  // glFinish is all that is left then
    }
}

TEST_CASE("graphics: fences are reached, dropped and forgotten") {
    Game game({});
    const Tools tools = watchedTools();
    Fence none;
    CHECK(none.waitHere(tools.egl, tools.gl, 0));
    none.waitOnChip(tools.egl, tools.gl);
    none.drop(tools.egl, tools.gl);
    CHECK(g_watch.fences == 0);

    Fence fence = Fence::insert(tools.egl, tools.gl);
    CHECK(g_watch.fences == 1);
    CHECK(fence.waitHere(tools.egl, tools.gl, 10 * kSecond));
    CHECK(g_watch.fences == 0);
    CHECK(fence.waitHere(tools.egl, tools.gl, 0));
    fence = Fence::insert(tools.egl, tools.gl);
    fence.waitOnChip(tools.egl, tools.gl);
    CHECK(g_watch.fences == 0);
    fence = Fence::insert(tools.egl, tools.gl);
    fence.drop(tools.egl, tools.gl);
    fence.drop(tools.egl, tools.gl);
    CHECK(g_watch.fences == 0);

    // A wait that fails says nothing about the drawing before the mark.
    Tools broken = tools;
    broken.gl.ClientWaitSync = [](GLsync, GLbitfield, GLuint64) { return GLenum(GL_WAIT_FAILED); };
    broken.egl.ClientWaitSyncKHR = [](EGLDisplay, EGLSyncKHR, EGLint, EGLTimeKHR) { return EGLint(EGL_FALSE); };
    fence = Fence::insert(broken.egl, broken.gl);
    CHECK_FALSE(fence.waitHere(broken.egl, broken.gl, kSecond));
    CHECK(g_watch.fences == 1);
    fence.drop(broken.egl, broken.gl);
    CHECK(g_watch.fences == 0);
}

TEST_CASE("graphics: the state check names what has changed") {
    Game game({});
    const Gl& gl = game.tools.gl;
    const GlState before = GlState::read(gl);
    CHECK(before.changesTo(GlState::read(gl)) == "");
    gl.Enable(GL_SCISSOR_TEST);
    CHECK(before.changesTo(GlState::read(gl)) == "scissor test: was off, is on\n");
    gl.Disable(GL_SCISSOR_TEST);
    gl.ActiveTexture(GL_TEXTURE5);
    gl.BindTexture(GL_TEXTURE_2D, game.texture);
    gl.ActiveTexture(GL_TEXTURE0);
    CHECK(before.changesTo(GlState::read(gl)) == "texture on unit 5: was 0, is " + std::to_string(game.texture) + "\n");
    CHECK(gl.GetError() == GL_NO_ERROR);
}

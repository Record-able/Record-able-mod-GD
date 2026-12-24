#include "android/capture.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <format>
#include <utility>

#include "core/log.hpp"
#include "core/quality.hpp"

namespace gdr {

namespace {

constexpr int kCheckedPictures = 3;        // after them the copy works, and asking for errors every time could slow the game down
constexpr int kMostErrors = 16;            // a lost context can report errors for ever
constexpr Nanos kReadPatience = kSecond;   // for the graphics chip to read a texture to its end
constexpr Nanos kStuckPatience = 3 * kSecond;  // while it still reads every texture but the one on show and no picture can come
constexpr int kMarkLength = 4099;          // of the first mark's source; that a shader of the game has just this length is unlikely
constexpr EGLint kRecordable = 0x3142;     // EGL_RECORDABLE_ANDROID, which not every EGL header has

void clearErrors(const Gl& gl) {
    for (int i = 0; i < kMostErrors && gl.GetError() != GL_NO_ERROR; i += 1) {
    }
}

GLint numberOf(const Gl& gl, GLenum what) {
    GLint value = 0;
    gl.GetIntegerv(what, &value);
    return value;
}

std::string textOf(const Gl& gl, GLenum what) {
    const auto* text = reinterpret_cast<const char*>(gl.GetString(what));
    return text ? text : "unknown";
}

// A shader that is never compiled, only there to be found again. No two marks have a source of the same length.
GLuint makeMark(const Gl& gl) {
    static std::atomic<int> made = 0;
    const std::string source(std::size_t(kMarkLength + made.fetch_add(1)), ' ');
    const char* text = source.c_str();
    const GLuint mark = gl.CreateShader(GL_VERTEX_SHADER);
    if (mark != 0) gl.ShaderSource(mark, 1, &text, nullptr);
    return mark;
}

// -1 when the current context has no shader of this name; then there is an OpenGL error as well.
GLint sourceLength(const Gl& gl, GLuint shader) {
    GLint length = -1;
    gl.GetShaderiv(shader, GL_SHADER_SOURCE_LENGTH, &length);
    return length;
}

// The size of the window surface that the game draws on. Nothing while there is none.
std::optional<Size> surfaceSize(const Egl& egl) {
    const EGLDisplay display = egl.GetCurrentDisplay();
    const EGLSurface surface = egl.GetCurrentSurface(EGL_DRAW);
    Size size;
    if (surface == EGL_NO_SURFACE || !egl.QuerySurface(display, surface, EGL_WIDTH, &size.width) ||
        !egl.QuerySurface(display, surface, EGL_HEIGHT, &size.height) || size.width <= 0 || size.height <= 0) {
        return {};
    }
    return size;
}

// The format of the textures on the copy path. OpenGL ES does not copy from a back buffer without alpha into a texture with it.
GLenum copyFormat(const GameGraphics& game) { return game.alphaBits > 0 ? GL_RGBA : GL_RGB; }

// One way to get a config for the encoder's surface.
struct Wish {
    const char* name;
    int alphaBits;
    bool recordable;
    bool gamesOwn;
};
constexpr Wish kWishes[] = {
    {"RGBA 8888 recordable", 8, true, false},
    {"RGBX 8888 recordable", 0, true, false},
    {"RGBA 8888", 8, false, false},
    {"the game's config", 0, false, true},
};

// Null when there is none.
EGLConfig findConfig(const Egl& egl, const GameGraphics& game, const Wish& wish, int version, bool window) {
    if (wish.gamesOwn) return game.config;
    const EGLint wanted[] = {EGL_RENDERABLE_TYPE, version >= 3 ? EGL_OPENGL_ES3_BIT_KHR : EGL_OPENGL_ES2_BIT,
                             EGL_SURFACE_TYPE, window ? EGL_WINDOW_BIT : EGL_PBUFFER_BIT,
                             EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, wish.alphaBits,
                             wish.recordable ? kRecordable : EGL_NONE, EGL_TRUE, EGL_NONE};
    std::array<EGLConfig, 64> configs{};
    EGLint count = 0;
    if (!egl.ChooseConfig(game.display, wanted, configs.data(), EGLint(configs.size()), &count)) return nullptr;
    // EGL puts configs with more bits than asked for first, and the encoder must not get pictures with 10 bits for a colour.
    const auto fits = [&](EGLConfig config) {
        const auto is = [&](EGLint attribute, EGLint value) {
            EGLint found = -1;
            egl.GetConfigAttrib(game.display, config, attribute, &found);
            return found == value;
        };
        return is(EGL_RED_SIZE, 8) && is(EGL_GREEN_SIZE, 8) && is(EGL_BLUE_SIZE, 8) && is(EGL_ALPHA_SIZE, wish.alphaBits) &&
               is(EGL_SAMPLES, 0);
    };
    const auto end = configs.begin() + count;
    const auto found = std::find_if(configs.begin(), end, fits);
    return found == end ? nullptr : *found;
}

// Also right when nothing or only a part of it was made.
void closeContext(const Egl& egl, EGLDisplay display, EGLContext& context, EGLSurface& surface) {
    egl.MakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    if (surface != EGL_NO_SURFACE) egl.DestroySurface(display, surface);
    if (context != EGL_NO_CONTEXT) egl.DestroyContext(display, context);
    surface = EGL_NO_SURFACE;
    context = EGL_NO_CONTEXT;
}

constexpr const char* kCornerShader = R"(
attribute vec2 corner;
varying vec2 place;
void main() {
    place = corner * 0.5 + 0.5;
    gl_Position = vec4(corner, 0.0, 1.0);
}
)";
// Medium precision has too few bits for the place of each pixel in a row of 2400. The alpha is always 1, whatever the game left.
constexpr const char* kPictureShader = R"(
#ifdef GL_FRAGMENT_PRECISION_HIGH
precision highp float;
#else
precision mediump float;
#endif
uniform sampler2D picture;
varying vec2 place;
void main() {
    gl_FragColor = vec4(texture2D(picture, place).rgb, 1.0);
}
)";

// A program with "corner" as attribute 0.
Result<GLuint> makeProgram(const Gl& gl) {
    const GLuint program = gl.CreateProgram();
    std::string complaints;
    for (const auto& [type, source] : {std::pair{GL_VERTEX_SHADER, kCornerShader}, std::pair{GL_FRAGMENT_SHADER, kPictureShader}}) {
        const GLuint shader = gl.CreateShader(GLenum(type));
        gl.ShaderSource(shader, 1, &source, nullptr);
        gl.CompileShader(shader);
        GLint good = GL_FALSE;
        gl.GetShaderiv(shader, GL_COMPILE_STATUS, &good);
        if (!good) {
            char text[512] = "";
            gl.GetShaderInfoLog(shader, sizeof text, nullptr, text);
            complaints += std::format(" {}", text);
        }
        gl.AttachShader(program, shader);
        gl.DeleteShader(shader);  // the program keeps it
    }
    gl.BindAttribLocation(program, 0, "corner");
    gl.LinkProgram(program);
    GLint good = GL_FALSE;
    gl.GetProgramiv(program, GL_LINK_STATUS, &good);
    if (good) return program;
    gl.DeleteProgram(program);
    return std::unexpected("the shaders do not work:" + complaints);
}

}  // namespace

bool windowHasSize(const Egl& egl) { return surfaceSize(egl).has_value(); }

Result<GameGraphics> GameGraphics::read(const Egl& egl, const Gl& gl) {
    GameGraphics game;
    game.display = egl.GetCurrentDisplay();
    game.context = egl.GetCurrentContext();
    if (game.context == EGL_NO_CONTEXT) return std::unexpected("this thread has no OpenGL context");
    const std::optional<Size> picture = surfaceSize(egl);
    if (!picture) return std::unexpected("the game has no surface with a size: " + egl.lastError());
    game.picture = *picture;

    EGLint id = 0;
    EGLint count = 0;
    egl.QueryContext(game.display, game.context, EGL_CONFIG_ID, &id);
    const EGLint wanted[] = {EGL_CONFIG_ID, id, EGL_NONE};
    if (!egl.ChooseConfig(game.display, wanted, &game.config, 1, &count) || count < 1) game.config = nullptr;

    game.version = gl.majorVersion();
    const GLenum target = game.version >= 3 ? GL_DRAW_FRAMEBUFFER : GL_FRAMEBUFFER;
    const GLint bound = numberOf(gl, GL_FRAMEBUFFER_BINDING);
    if (bound != 0) gl.BindFramebuffer(target, 0);
    game.samples = numberOf(gl, GL_SAMPLES);
    game.alphaBits = numberOf(gl, GL_ALPHA_BITS);
    if (bound != 0) gl.BindFramebuffer(target, GLuint(bound));
    // A blit from a multisampled back buffer can neither scale nor change the format.
    game.path = game.version >= 3 && game.samples == 0 ? CapturePath::blit : CapturePath::copy;
    return game;
}

bool GameGraphics::stillTrue(const Egl& egl) const { return egl.GetCurrentContext() == context && surfaceSize(egl) == picture; }

std::string GameGraphics::describe(const Egl& egl, const Gl& gl) const {
    const char* eglVersion = egl.QueryString(display, EGL_VERSION);
    EGLint number = 0;
    egl.QueryContext(display, context, EGL_CONTEXT_CLIENT_VERSION, &number);
    std::string text = std::format("{} on {} by {}, asked for as version {}, used as ES {}, EGL {}", textOf(gl, GL_VERSION),
                                   textOf(gl, GL_RENDERER), textOf(gl, GL_VENDOR), number, version, eglVersion ? eglVersion : "unknown");
    text += std::format("; picture {}x{}, {} samples, alpha {}, by {}", picture.width, picture.height, samples, alphaBits,
                        path == CapturePath::blit ? "blit" : "copy");
    if (config) {
        const auto attribute = [&](EGLint what) {
            EGLint value = -1;
            egl.GetConfigAttrib(display, config, what, &value);
            return value;
        };
        text += std::format("; config {}: {} {} {} {}, depth {}, stencil {}, recordable {}", attribute(EGL_CONFIG_ID), attribute(EGL_RED_SIZE),
                            attribute(EGL_GREEN_SIZE), attribute(EGL_BLUE_SIZE), attribute(EGL_ALPHA_SIZE), attribute(EGL_DEPTH_SIZE),
                            attribute(EGL_STENCIL_SIZE), attribute(kRecordable));
    }
    GLint viewport[4] = {};
    gl.GetIntegerv(GL_VIEWPORT, viewport);
    text += std::format("; left by the game: framebuffer {}, viewport {} {} {} {}, scissor test {}", numberOf(gl, GL_FRAMEBUFFER_BINDING),
                        viewport[0], viewport[1], viewport[2], viewport[3], gl.IsEnabled(GL_SCISSOR_TEST) ? "on" : "off");
    return text;
}

void PictureQueue::open(const std::array<GLuint, kSharedTextures>& names, Size size) {
    const std::lock_guard lock(lock_);
    names_ = names;
    size_ = size;
    free_.fill(true);
    open_ = true;
}

std::optional<SharedPicture> PictureQueue::receive(Nanos until) {
    std::unique_lock lock(lock_);
    const std::chrono::steady_clock::time_point time{std::chrono::nanoseconds(until)};
    news_.wait_until(lock, time, [this] { return woken_ || !waiting_.empty(); });
    woken_ = false;
    if (waiting_.empty()) return {};
    const SharedPicture picture = waiting_.front();
    waiting_.pop_front();
    return picture;
}

void PictureQueue::giveBack(int texture) {
    const std::lock_guard lock(lock_);
    free_[std::size_t(texture)] = true;
    if (copying_ == texture) copying_.reset();
    news_.notify_one();
}

void PictureQueue::close() {
    std::unique_lock lock(lock_);
    open_ = false;
    news_.wait(lock, [this] { return !copying_; });
}

bool PictureQueue::ready() const {
    const std::lock_guard lock(lock_);
    return open_;
}

std::optional<int> PictureQueue::take() {
    const std::lock_guard lock(lock_);
    if (!open_) return {};
    const auto found = std::ranges::find(free_, true);
    if (found == free_.end()) return {};
    *found = false;
    copying_ = int(found - free_.begin());
    return copying_;
}

void PictureQueue::send(const SharedPicture& picture) {
    // Notified under the lock: once close() has seen that nothing is being copied, the queue may be gone.
    const std::lock_guard lock(lock_);
    waiting_.push_back(picture);
    copying_.reset();
    news_.notify_one();
}

GLuint PictureQueue::name(int texture) const {
    const std::lock_guard lock(lock_);
    return names_[std::size_t(texture)];
}

Size PictureQueue::size() const {
    const std::lock_guard lock(lock_);
    return size_;
}

void PictureQueue::wake() {
    const std::lock_guard lock(lock_);
    woken_ = true;
    news_.notify_one();
}

ContextMark::ContextMark(const Egl& egl, const Gl& gl)
    : context_(egl.GetCurrentContext()), shader_(makeMark(gl)), length_(sourceLength(gl, shader_)) {}

bool ContextMark::isHere(const Egl& egl, const Gl& gl) const {
    if (shader_ == 0 || egl.GetCurrentContext() != context_) return false;
    if (sourceLength(gl, shader_) == length_) return true;
    clearErrors(gl);  // the question was ours, not the game's
    return false;
}

void ContextMark::remove(const Egl& egl, const Gl& gl) {
    if (isHere(egl, gl)) gl.DeleteShader(shader_);
    shader_ = 0;
}

FrameGrabber::FrameGrabber(const Egl& egl, const Gl& gl, const GameGraphics& game, const ContextMark& mark, PictureQueue& queue)
    : egl_(egl), gl_(gl), game_(game), queue_(queue), mark_(mark) {
    sizes_.fill(game.picture);  // that is how EncoderCanvas makes them
}

FrameGrabber::Outcome FrameGrabber::grab(std::int64_t slot, std::uint64_t file) {
    if (!sameContext()) {
        failure_ = "the game has a new OpenGL context";
        return Outcome::failed;
    }
    const std::optional<Size> picture = surfaceSize(egl_);
    if (!picture) return Outcome::noSize;
    const std::optional<int> texture = queue_.take();
    if (!texture) {
        leftOut_ = true;
        return Outcome::busy;
    }
    if (*picture != game_.picture) {
        writeLog(LogLevel::info, std::format("the game's picture was {}x{} and is {}x{} now", game_.picture.width, game_.picture.height,
                                             picture->width, picture->height));
        game_.picture = *picture;
        unchecked_ = kCheckedPictures;
    }

    SharedPicture out;
    out.texture = *texture;
    out.slot = slot;
    out.file = file;
    out.afterBusy = leftOut_;
    out.size = *picture;
    // A texture gets its new size when its turn comes, which can be long after the first pictures of that size.
    const bool remade = game_.path == CapturePath::copy && sizes_[std::size_t(*texture)] != *picture;
    const bool checked = unchecked_ > 0 || remade;
    if (checked) clearErrors(gl_);
    Outcome outcome = game_.path == CapturePath::blit ? blit(*texture, out, *picture) : copy(*texture, out, *picture);
    if (outcome == Outcome::taken && checked) {
        if (unchecked_ > 0) unchecked_ -= 1;
        if (const GLenum error = gl_.GetError(); error != GL_NO_ERROR) {
            failure_ = std::format("copying the picture failed: OpenGL error {:#x}", error);
            outcome = Outcome::failed;
        }
    }
    if (outcome == Outcome::failed) {
        clearErrors(gl_);  // they are ours, not the game's
        unchecked_ = kCheckedPictures;
        sizes_[std::size_t(*texture)] = {};  // perhaps it did not get its new size
        out.copied.drop(egl_, gl_);
        queue_.giveBack(*texture);
        return outcome;
    }
    leftOut_ = false;
    queue_.send(out);
    return outcome;
}

FrameGrabber::Outcome FrameGrabber::blit(int texture, SharedPicture& out, Size picture) {
    const GLint readBefore = numberOf(gl_, GL_READ_FRAMEBUFFER_BINDING);
    const GLint drawBefore = numberOf(gl_, GL_DRAW_FRAMEBUFFER_BINDING);
    const bool scissor = gl_.IsEnabled(GL_SCISSOR_TEST);
    if (scissor) gl_.Disable(GL_SCISSOR_TEST);  // of all that the game can leave behind, only this spoils a blit
    if (readBefore != 0) gl_.BindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    const GLint bufferBefore = numberOf(gl_, GL_READ_BUFFER);  // each framebuffer has its own
    if (bufferBefore != GL_BACK) gl_.ReadBuffer(GL_BACK);

    GLuint& framebuffer = framebuffers_[std::size_t(texture)];
    GLenum status = GL_FRAMEBUFFER_COMPLETE;
    if (framebuffer == 0) {
        gl_.GenFramebuffers(1, &framebuffer);
        gl_.BindFramebuffer(GL_DRAW_FRAMEBUFFER, framebuffer);
        gl_.FramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, queue_.name(texture), 0);
        status = gl_.CheckFramebufferStatus(GL_DRAW_FRAMEBUFFER);
    } else {
        gl_.BindFramebuffer(GL_DRAW_FRAMEBUFFER, framebuffer);
    }
    if (status == GL_FRAMEBUFFER_COMPLETE) {
        const Size video = queue_.size();
        gl_.BlitFramebuffer(0, 0, picture.width, picture.height, 0, 0, video.width, video.height, GL_COLOR_BUFFER_BIT,
                            picture == video ? GL_NEAREST : GL_LINEAR);
        out.copied = Fence::insert(egl_, gl_);
    }

    if (bufferBefore != GL_BACK) gl_.ReadBuffer(GLenum(bufferBefore));
    if (readBefore != 0) gl_.BindFramebuffer(GL_READ_FRAMEBUFFER, GLuint(readBefore));
    gl_.BindFramebuffer(GL_DRAW_FRAMEBUFFER, GLuint(drawBefore));
    if (scissor) gl_.Enable(GL_SCISSOR_TEST);
    if (status == GL_FRAMEBUFFER_COMPLETE) return Outcome::taken;
    gl_.DeleteFramebuffers(1, &framebuffer);
    framebuffer = 0;
    failure_ = std::format("the shared texture cannot be drawn into: framebuffer status {:#x}", status);
    return Outcome::failed;
}

FrameGrabber::Outcome FrameGrabber::copy(int texture, SharedPicture& out, Size picture) {
    const bool es3 = game_.version >= 3;
    const GLenum target = es3 ? GL_READ_FRAMEBUFFER : GL_FRAMEBUFFER;
    const GLint framebufferBefore = numberOf(gl_, es3 ? GL_READ_FRAMEBUFFER_BINDING : GL_FRAMEBUFFER_BINDING);
    const GLint textureBefore = numberOf(gl_, GL_TEXTURE_BINDING_2D);
    if (framebufferBefore != 0) gl_.BindFramebuffer(target, 0);
    const GLint bufferBefore = es3 ? numberOf(gl_, GL_READ_BUFFER) : GL_BACK;
    if (bufferBefore != GL_BACK) gl_.ReadBuffer(GL_BACK);

    gl_.BindTexture(GL_TEXTURE_2D, queue_.name(texture));
    Size& size = sizes_[std::size_t(texture)];
    if (size == picture) {
        gl_.CopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 0, 0, picture.width, picture.height);
    } else {
        gl_.CopyTexImage2D(GL_TEXTURE_2D, 0, copyFormat(game_), 0, 0, picture.width, picture.height, 0);
        size = picture;
    }
    out.copied = Fence::insert(egl_, gl_);

    gl_.BindTexture(GL_TEXTURE_2D, GLuint(textureBefore));
    if (bufferBefore != GL_BACK) gl_.ReadBuffer(GLenum(bufferBefore));
    if (framebufferBefore != 0) gl_.BindFramebuffer(target, GLuint(framebufferBefore));
    return Outcome::taken;
}

void FrameGrabber::release() {
    if (sameContext()) {
        gl_.Flush();  // Chromium does this before every deletion, because drivers of newer Mali chips crashed without it
        gl_.DeleteFramebuffers(kSharedTextures, framebuffers_.data());
    }
    framebuffers_.fill(0);
    mark_.remove(egl_, gl_);
}

bool FrameGrabber::sameContext() const { return mark_.isHere(egl_, gl_); }

const std::string& FrameGrabber::failure() const { return failure_; }

EncoderCanvas::EncoderCanvas(const Egl& egl, const Gl& gl, PictureQueue& queue) : egl_(egl), gl_(gl), queue_(queue) {}

Result<std::unique_ptr<EncoderCanvas>> EncoderCanvas::open(const Egl& egl, const Gl& gl, const GameGraphics& game,
                                                           EGLNativeWindowType window, Size video, PictureQueue& queue) {
    std::unique_ptr<EncoderCanvas> canvas(new EncoderCanvas(egl, gl, queue));
    canvas->path_ = game.path;
    canvas->video_ = video;
    canvas->display_ = game.display;
    egl.BindAPI(EGL_OPENGL_ES_API);

    const bool onWindow = window != EGLNativeWindowType{};
    // Tries one combination. Afterwards the context is current, or there is none and this says why.
    const auto tryIt = [&](const Wish& wish, EGLint version) -> Status {
        const EGLConfig config = findConfig(egl, game, wish, version, onWindow);
        if (!config) return std::unexpected("no such config");
        const EGLint contextWish[] = {EGL_CONTEXT_CLIENT_VERSION, version, EGL_NONE};
        const EGLint windowWish[] = {EGL_NONE};
        const EGLint pbufferWish[] = {EGL_WIDTH, video.width, EGL_HEIGHT, video.height, EGL_NONE};
        canvas->context_ = egl.CreateContext(game.display, config, game.context, contextWish);
        if (canvas->context_ == EGL_NO_CONTEXT) return std::unexpected("no context, " + egl.lastError());
        canvas->surface_ = onWindow ? egl.CreateWindowSurface(game.display, config, window, windowWish)
                                    : egl.CreatePbufferSurface(game.display, config, pbufferWish);
        if (canvas->surface_ == EGL_NO_SURFACE) return std::unexpected("no surface, " + egl.lastError());
        if (!egl.MakeCurrent(game.display, canvas->surface_, canvas->surface_, canvas->context_)) {
            return std::unexpected("cannot be made current, " + egl.lastError());
        }
        // It could not wait for the marks that the game's context makes.
        if (gl.majorVersion() < game.version) return std::unexpected("it only is OpenGL ES 2");
        return {};
    };
    for (const Wish& wish : kWishes) {
        for (const EGLint version : {2, 3}) {
            if (!canvas->description_.empty()) break;
            const std::string name = std::format("{}, version {}", wish.name, version);
            if (const Status made = tryIt(wish, version); made) {
                canvas->description_ = name;
                writeLog(LogLevel::info, std::format("second OpenGL context: {}: {}", name, textOf(gl, GL_VERSION)));
            } else {
                writeLog(LogLevel::warn, std::format("second OpenGL context: {}: {}", name, made.error()));
                closeContext(egl, game.display, canvas->context_, canvas->surface_);  // a window takes only one surface at a time
            }
        }
    }
    if (canvas->description_.empty()) return std::unexpected("no second OpenGL context");

    const Size size = game.path == CapturePath::blit ? video : game.picture;
    gl.GenTextures(kSharedTextures, canvas->textures_.data());
    for (const GLuint texture : canvas->textures_) {
        gl.BindTexture(GL_TEXTURE_2D, texture);
        if (game.path == CapturePath::blit) {
            gl.TexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, size.width, size.height);
        } else {  // not TexStorage2D: the game's thread must be able to give them another size
            const GLenum format = copyFormat(game);
            gl.TexImage2D(GL_TEXTURE_2D, 0, GLint(format), size.width, size.height, 0, format, GL_UNSIGNED_BYTE, nullptr);
        }
        gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    }

    const Result<GLuint> program = makeProgram(gl);
    if (!program) return std::unexpected(program.error());
    canvas->program_ = *program;
    gl.UseProgram(canvas->program_);
    gl.Uniform1i(gl.GetUniformLocation(canvas->program_, "picture"), 0);
    constexpr float kCorners[] = {-1, -1, 1, -1, -1, 1, 1, 1};
    gl.GenBuffers(1, &canvas->corners_);
    gl.BindBuffer(GL_ARRAY_BUFFER, canvas->corners_);
    gl.BufferData(GL_ARRAY_BUFFER, sizeof kCorners, kCorners, GL_STATIC_DRAW);
    gl.EnableVertexAttribArray(0);
    gl.VertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, nullptr);
    gl.Disable(GL_DITHER);
    gl.ClearColor(0, 0, 0, 1);
    if (const GLenum error = gl.GetError(); error != GL_NO_ERROR) {
        return std::unexpected(std::format("the second OpenGL context cannot be set up: OpenGL error {:#x}", error));
    }
    gl.Finish();  // the game's context only sees textures whose making has reached the graphics chip
    queue.open(canvas->textures_, size);
    return canvas;
}

EncoderCanvas::~EncoderCanvas() {
    queue_.close();
    if (context_ != EGL_NO_CONTEXT) {
        while (std::optional<SharedPicture> picture = queue_.receive(0)) picture->copied.drop(egl_, gl_);
        shown_.copied.drop(egl_, gl_);
        read_.drop(egl_, gl_);
        for (std::optional<Fence>& late : late_) {
            if (late) late->drop(egl_, gl_);
        }
        gl_.DeleteTextures(kSharedTextures, textures_.data());
        gl_.DeleteBuffers(1, &corners_);
        if (program_ != 0) gl_.DeleteProgram(program_);
        closeContext(egl_, display_, context_, surface_);
    }
    egl_.ReleaseThread();
}

void EncoderCanvas::show(SharedPicture picture) {
    if (hasPicture()) {
        shown_.copied.drop(egl_, gl_);  // still there when it was never drawn
        if (read_.waitHere(egl_, gl_, kReadPatience)) {
            queue_.giveBack(shown_.texture);
        } else {
            writeLog(LogLevel::warn, std::format("texture {} is still being read after {} ms and has to wait", shown_.texture,
                                                 kReadPatience / kMillisecond));
            late_[std::size_t(shown_.texture)] = std::exchange(read_, {});
            lastLate_ = steadyNow();
        }
    }
    shown_ = picture;
}

Status EncoderCanvas::takeBackLate() {
    int left = 0;
    for (int texture = 0; texture < kSharedTextures; texture += 1) {
        std::optional<Fence>& late = late_[std::size_t(texture)];
        if (!late) continue;
        if (!late->waitHere(egl_, gl_, 0)) {
            left += 1;
            continue;
        }
        late.reset();
        queue_.giveBack(texture);
        writeLog(LogLevel::info, std::format("texture {} has been read and is used again", texture));
    }
    if (left < kSharedTextures - 1 || steadyNow() - lastLate_ < kStuckPatience) return {};
    return std::unexpected("the graphics chip does not finish reading the pictures");
}

bool EncoderCanvas::hasPicture() const { return shown_.texture >= 0; }

Status EncoderCanvas::draw(Nanos presentationTime) {
    if (!hasPicture()) return std::unexpected("there is no picture to draw");
    if (Status read = takeBackLate(); !read) return read;
    const Box box = fitInto(shown_.size, video_);
    const Size texture = path_ == CapturePath::blit ? video_ : shown_.size;
    const GLint filter = texture == Size{box.width, box.height} ? GL_NEAREST : GL_LINEAR;

    shown_.copied.waitOnChip(egl_, gl_);
    // Bound again for every picture: only then does this context have to see what the other one has changed.
    gl_.BindTexture(GL_TEXTURE_2D, textures_[std::size_t(shown_.texture)]);
    gl_.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filter);
    gl_.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter);
    gl_.Clear(GL_COLOR_BUFFER_BIT);  // the bars, and it spares the chip from loading what was there before
    gl_.Viewport(box.x, box.y, box.width, box.height);
    gl_.DrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    read_.drop(egl_, gl_);
    read_ = Fence::insert(egl_, gl_);
    if (const GLenum error = gl_.GetError(); error != GL_NO_ERROR) {
        return std::unexpected(std::format("drawing a picture for the encoder failed: OpenGL error {:#x}", error));
    }

    if (egl_.PresentationTimeANDROID && !egl_.PresentationTimeANDROID(display_, surface_, presentationTime)) {
        return std::unexpected("a picture for the encoder did not get its time: " + egl_.lastError());
    }
    if (!egl_.SwapBuffers(display_, surface_)) return std::unexpected("handing a picture to the encoder failed: " + egl_.lastError());
    return {};
}

const std::string& EncoderCanvas::description() const { return description_; }

}  // namespace gdr

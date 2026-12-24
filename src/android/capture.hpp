#pragma once
// The picture's way from the game to the encoder: the game's thread copies the back buffer into a shared texture, the
// encoder thread draws that texture onto the encoder's input surface with a context of its own.
// Only EGL and OpenGL ES: the tests run it on Ubuntu with a pbuffer in the encoder's place.
#include "android/gl.hpp"

#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <optional>
#include <string>

namespace gdr {

constexpr int kSharedTextures = 4;  // one is always kept for repeats, so three are on their way

enum class CapturePath {
    blit,  // OpenGL ES 3 without multisampling: glBlitFramebuffer, already scaled to the video's size
    copy,  // everything else: glCopyTexSubImage2D at the game's size, scaled later on the encoder thread
           // Either way the picture fills its whole texture. The encoder thread gives it its shape back and adds the black bars:
           // clearing on the game's thread would depend on more of the game's state, such as its colour mask.
};

// Game thread. While Android changes the window it can be without a size for a moment, and then no picture can be copied.
bool windowHasSize(const Egl& egl);

// What the game's context is like. Read on the game's thread, after a frame. Each question can wait for all that the game has drawn,
// so a recording begins with what was read before, for as long as that is still true.
struct GameGraphics {
    EGLDisplay display = EGL_NO_DISPLAY;
    EGLContext context = EGL_NO_CONTEXT;
    EGLConfig config = nullptr;  // for the last fallback only
    int version = 2;             // 2 or 3
    int samples = 0;             // more than 0: the back buffer is multisampled
    int alphaBits = 0;
    Size picture;                // the window surface in pixels
    CapturePath path = CapturePath::copy;

    // Binds framebuffer 0 for its questions when needed and puts the old one back.
    static Result<GameGraphics> read(const Egl& egl, const Gl& gl);
    // Whether the same context is current and its window has the same size. Asks nothing that has to wait for the graphics chip.
    bool stillTrue(const Egl& egl) const;
    std::string describe(const Egl& egl, const Gl& gl) const;  // everything worth knowing, for the log
};

struct SharedPicture {
    int texture = -1;        // index, 0 to kSharedTextures - 1
    std::int64_t slot = 0;
    std::uint64_t file = 0;  // not 0: this picture is the first of that file, see FileThread::cut
    bool afterBusy = false;  // pictures were left out before this one because every texture was in use
    Size size;               // of the game's picture, for the black bars
    Fence copied;
};

// The only thing both threads touch. Its lock is held for a few instructions, never around a graphics or codec call.
class PictureQueue {
public:
    // Encoder thread.
    void open(const std::array<GLuint, kSharedTextures>& names, Size size);  // from now on take() can succeed
    std::optional<SharedPicture> receive(Nanos until);  // waits for a picture, for wake() or for the time
    void giveBack(int texture);  // read to the end, may be copied into again
    void close();  // take() fails from now on. Waits until the game's thread is not in the middle of a copy

    // Game thread.
    bool ready() const;                                 // open() has been called and close() has not
    std::optional<int> take();                          // a free texture, or nothing when all are in use
    void send(const SharedPicture& picture);
    GLuint name(int texture) const;
    Size size() const;

    // Any thread: receive() returns at once.
    void wake();

private:
    mutable std::mutex lock_;
    std::condition_variable news_;
    std::deque<SharedPicture> waiting_;
    std::array<GLuint, kSharedTextures> names_{};
    std::array<bool, kSharedTextures> free_{};
    Size size_;
    bool open_ = false;
    std::optional<int> copying_;  // the texture between take() and send() or giveBack(); the encoder thread gives back others
    bool woken_ = false;
};

// Game thread. Something in the game's context by which it is known again: a shader that is never compiled. A new context can have the
// address of the old one, but it has no mark.
class ContextMark {
public:
    ContextMark(const Egl& egl, const Gl& gl);  // in the context that is current
    bool isHere(const Egl& egl, const Gl& gl) const;
    void remove(const Egl& egl, const Gl& gl);  // if it is here. Afterwards it is nowhere

private:
    EGLContext context_;
    GLuint shader_;
    GLint length_;  // of its source, different for each mark
};

// Game thread. Never waits: when every texture is in use, the picture is left out.
class FrameGrabber {
public:
    // Takes over the mark, which was made in the context of `game`.
    FrameGrabber(const Egl& egl, const Gl& gl, const GameGraphics& game, const ContextMark& mark, PictureQueue& queue);

    enum class Outcome { taken, busy, noSize, failed };
    // Copies the back buffer and hands it over. Changes only the framebuffer bindings, the read buffer and the scissor
    // switch (blit), or the framebuffer binding, the read buffer and one texture binding (copy), and puts them back.
    // `file` travels with the picture. When the outcome is busy or noSize, the caller gives the same number to the next picture.
    // The surface is asked for its size every time (eglQuerySurface), never the game. While it has none, the outcome is noSize:
    // there is no picture then, and the encoder is not behind. A size that differs from the start of the recording is fitted in
    // with black bars.
    Outcome grab(std::int64_t slot, std::uint64_t file);
    // Deletes the framebuffers and the mark, after glFlush. Only while the context it was made for is current; otherwise just
    // forget the object. Every loop over glGetError stops after 16 rounds: a lost context can report errors for ever.
    void release();
    // False after the game got a new context: nothing of ours exists there any more. Also false after release().
    bool sameContext() const;
    const std::string& failure() const;  // set after failed

private:
    Outcome blit(int texture, SharedPicture& out, Size picture);
    Outcome copy(int texture, SharedPicture& out, Size picture);

    const Egl& egl_;
    const Gl& gl_;
    GameGraphics game_;
    PictureQueue& queue_;
    std::array<GLuint, kSharedTextures> framebuffers_{};
    std::array<Size, kSharedTextures> sizes_{};  // of the textures (copy); one that does not fit is made anew
    ContextMark mark_;
    int unchecked_ = 3;       // the first pictures ask glGetError afterwards, and so does each one that makes its texture anew
    bool leftOut_ = false;    // for afterBusy
    std::string failure_;
};

// Encoder thread: the second context, the shared textures and the input surface of the encoder.
class EncoderCanvas {
public:
    // `window` is the encoder's input surface. Null makes a pbuffer, for the tests.
    // Tries, in this order: RGBA 8888 recordable, RGBX 8888 recordable, RGBA 8888, the game's own config. Each one with the
    // context version number 2 first, the number the launcher asks with, and then 3: some Mali drivers only share between equal
    // numbers. The new context must say OpenGL ES 3 when the game's does. Every try goes into the log.
    static Result<std::unique_ptr<EncoderCanvas>> open(const Egl& egl, const Gl& gl, const GameGraphics& game,
                                                       EGLNativeWindowType window, Size video, PictureQueue& queue);
    ~EncoderCanvas();  // on the encoder thread, after the last draw()

    // Takes the place of the picture shown so far, whose texture goes back to the game's thread. Waits until the graphics chip
    // has read it. A texture that it still reads after a second goes back later, in the takeBackLate() that finds it read.
    void show(SharedPicture picture);
    bool hasPicture() const;
    // Draws the shown picture and hands it to the encoder with this time on the steady clock. Blocks while the encoder has
    // no free buffer, so drain its output right before. Begins with takeBackLate().
    Status draw(Nanos presentationTime);
    // Gives back the late textures that the chip has read by now, without waiting. Call it again and again, also while there is
    // nothing to draw: when all other textures are late, no new picture comes. An error when that has been so for seconds,
    // because the video would stand still.
    Status takeBackLate();

    const std::string& description() const;  // the config that was chosen, for the log

private:
    EncoderCanvas(const Egl& egl, const Gl& gl, PictureQueue& queue);

    const Egl& egl_;
    const Gl& gl_;
    PictureQueue& queue_;
    CapturePath path_ = CapturePath::copy;
    Size video_;
    EGLDisplay display_ = EGL_NO_DISPLAY;
    EGLContext context_ = EGL_NO_CONTEXT;
    EGLSurface surface_ = EGL_NO_SURFACE;
    std::array<GLuint, kSharedTextures> textures_{};
    GLuint program_ = 0;
    GLuint corners_ = 0;
    SharedPicture shown_;
    Fence read_;  // behind the last draw of the shown picture
    std::array<std::optional<Fence>, kSharedTextures> late_;  // the same for textures that were still being read after a second
    Nanos lastLate_ = 0;  // when the latest of them was found to be late
    std::string description_;
};

}  // namespace gdr

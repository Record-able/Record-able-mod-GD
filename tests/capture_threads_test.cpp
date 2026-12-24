#include "android/capture.hpp"

#include <doctest/doctest.h>

#include <atomic>
#include <chrono>
#include <optional>
#include <thread>
#include <vector>

using namespace gdr;

namespace {

constexpr std::array<GLuint, kSharedTextures> kNames{11, 12, 13, 14};

SharedPicture pictureIn(int texture, std::int64_t slot) {
    SharedPicture picture;
    picture.texture = texture;
    picture.slot = slot;
    return picture;
}

}  // namespace

TEST_CASE("picture queue: a texture is never with both threads at once") {
    PictureQueue queue;
    queue.open(kNames, {600, 270});
    // Not atomic: the thread checker sees it when both threads have the same texture. It also stands for the pixels.
    std::array<std::int64_t, kSharedTextures> content{};
    constexpr std::int64_t kPictures = 20'000;

    std::thread encoder([&] {
        std::optional<int> shown;
        std::int64_t next = 0;
        while (next < kPictures) {
            const auto picture = queue.receive(steadyNow() + kSecond);
            if (!picture) continue;
            if (shown) queue.giveBack(*shown);
            shown = picture->texture;
            CHECK(picture->slot == next);
            CHECK(content[std::size_t(picture->texture)] == next);
            next += 1;
        }
    });
    for (std::int64_t slot = 0; slot < kPictures; slot += 1) {
        std::optional<int> texture = queue.take();
        while (!texture) {
            std::this_thread::yield();
            texture = queue.take();
        }
        content[std::size_t(*texture)] = slot;
        queue.send(pictureIn(*texture, slot));
    }
    encoder.join();
}

TEST_CASE("picture queue: closing waits for the copy that is being made, and only for that") {
    for (const bool sent : {true, false}) {
        CAPTURE(sent);
        PictureQueue queue;
        CHECK_FALSE(queue.ready());
        CHECK_FALSE(queue.take());
        queue.open(kNames, {600, 270});
        CHECK(queue.ready());
        const std::optional<int> shown = queue.take();
        REQUIRE(shown);
        queue.send(pictureIn(*shown, 0));
        REQUIRE(queue.receive(steadyNow()));
        const std::optional<int> copying = queue.take();
        REQUIRE(copying);
        CHECK(queue.name(*copying) == kNames[std::size_t(*copying)]);

        std::atomic<bool> closed = false;
        std::thread encoder([&] {
            queue.giveBack(*shown);  // says nothing about the copy
            queue.close();
            closed = true;
        });
        while (queue.ready()) std::this_thread::yield();
        std::this_thread::sleep_for(std::chrono::milliseconds(30));
        CHECK_FALSE(closed);
        CHECK_FALSE(queue.take());
        if (sent) queue.send(pictureIn(*copying, 1));
        else queue.giveBack(*copying);
        encoder.join();
        CHECK(closed);
        CHECK(queue.receive(steadyNow()).has_value() == sent);  // what was sent can still be fetched
    }
}

TEST_CASE("picture queue: waiting ends with a picture, a wake up or the time") {
    PictureQueue queue;
    queue.open(kNames, {600, 270});
    const Nanos begin = steadyNow();
    CHECK_FALSE(queue.receive(begin + 30 * kMillisecond));
    CHECK(steadyNow() - begin >= 30 * kMillisecond);

    queue.wake();  // also when nobody waits yet
    CHECK_FALSE(queue.receive(steadyNow() + 60 * kSecond));
    CHECK_FALSE(queue.receive(steadyNow() + 10 * kMillisecond));  // it counts once

    std::thread other([&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        queue.wake();
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        queue.send(pictureIn(queue.take().value(), 7));
    });
    CHECK_FALSE(queue.receive(steadyNow() + 60 * kSecond));
    const auto picture = queue.receive(steadyNow() + 60 * kSecond);
    REQUIRE(picture);
    CHECK(picture->slot == 7);
    other.join();
    CHECK(steadyNow() - begin < 30 * kSecond);
}

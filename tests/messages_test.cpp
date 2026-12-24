// The step told of the test app: a plan names every message about trouble, and any other one is a fault.
#include "messages.hpp"

#include <doctest/doctest.h>

using namespace gdrtest;
using gdr::Problem;
using Type = gdr::RecorderEvent::Type;

TEST_CASE("messages: what is no trouble is not kept") {
    Messages messages;
    messages.hear({.type = Type::started});
    messages.hear({.type = Type::saved});
    messages.hear({.type = Type::recovered, .count = 1});
    CHECK(messages.unexpected() == "");
}

TEST_CASE("messages: each kind has its words") {
    Messages messages;
    messages.hear({.type = Type::ended, .problem = Problem::spaceRanOut});
    messages.hear({.type = Type::notStarted, .problem = Problem::noSpace});
    messages.hear({.type = Type::noSound});
    messages.hear({.type = Type::lost});
    messages.hear({.type = Type::saved, .problem = Problem::notInGallery});
    messages.hear({.type = Type::saved, .silent = true});
    messages.hear({.type = Type::started, .software = true});
    CHECK(messages.unexpected() == "ended=spaceRanOut, notStarted=noSpace, noSound, lost, kept=notInGallery, silent, software");
    messages.forget();
    CHECK(messages.unexpected() == "");
}

TEST_CASE("messages: told waits for the one it names, and takes no other") {
    Messages messages;
    const auto told = [&](std::vector<std::string> values) {
        const auto over = messages.told(values);
        return over ? *over ? "yes" : "not yet" : over.error();
    };
    CHECK(told({"ended=encoderFailed"}) == "not yet");
    messages.hear({.type = Type::ended, .problem = Problem::encoderFailed});
    CHECK(messages.unexpected() == "ended=encoderFailed");
    CHECK(told({"ended=spaceRanOut"}) == "the recorder said ended=encoderFailed");
    CHECK(told({"ended=encoderFailed", "noSound"}) == "not yet");
    CHECK(told({"ended=encoderFailed"}) == "yes");
    CHECK(messages.unexpected() == "");
    CHECK(told({"ended=encoderFailed"}) == "not yet");  // it counts once
}

TEST_CASE("messages: the same one twice is one too many") {
    Messages messages;
    messages.hear({.type = Type::ended, .problem = Problem::encoderFailed});
    messages.hear({.type = Type::ended, .problem = Problem::encoderFailed});
    CHECK(messages.told({"ended=encoderFailed"}).error() == "the recorder said ended=encoderFailed, ended=encoderFailed");
}

TEST_CASE("messages: one that may come is fine before, after and never, but nothing else is") {
    Messages messages;
    const std::vector<std::string> values{"ended=encoderFailed", "maybe=noSound"};
    messages.hear({.type = Type::noSound});
    CHECK(messages.told(values) == false);  // it does not stand in for the one that has to come
    messages.hear({.type = Type::ended, .problem = Problem::encoderFailed});
    CHECK(messages.told(values) == true);
    messages.hear({.type = Type::noSound});
    CHECK(messages.unexpected() == "");
    messages.hear({.type = Type::lost});
    CHECK(messages.unexpected() == "lost");
    messages.forget();
    messages.hear({.type = Type::noSound});
    CHECK(messages.unexpected() == "noSound");
}

// The step shade of the test app is over when the shade has closed again, not when it opens.
#include "focus.hpp"

#include <doctest/doctest.h>

TEST_CASE("focus: the app gets it when it starts, and that does not count for the shade") {
    gdrtest::Focus focus;
    focus.change(true);
    const int before = focus.losses();
    CHECK(!focus.wasAwaySince(before));
    focus.change(false);
    CHECK(!focus.wasAwaySince(before));
    focus.change(true);
    CHECK(focus.wasAwaySince(before));
}

TEST_CASE("focus: a second time needs a second loss") {
    gdrtest::Focus focus;
    focus.change(true);
    focus.change(false);
    focus.change(true);
    const int before = focus.losses();
    CHECK(!focus.wasAwaySince(before));
    focus.change(false);
    CHECK(!focus.wasAwaySince(before));
    focus.change(true);
    CHECK(focus.wasAwaySince(before));
}

TEST_CASE("focus: what was lost before does not count when it comes back") {
    gdrtest::Focus focus;
    focus.change(true);
    focus.change(false);
    const int before = focus.losses();
    focus.change(true);
    CHECK(!focus.wasAwaySince(before));
    focus.change(false);
    CHECK(!focus.wasAwaySince(before));
    focus.change(true);
    CHECK(focus.wasAwaySince(before));
}

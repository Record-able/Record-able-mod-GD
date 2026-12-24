// The main() of the tests that need Java. doctest must not catch signals: the JVM works with SIGSEGV itself.
#define DOCTEST_CONFIG_IMPLEMENT
#define DOCTEST_CONFIG_NO_POSIX_SIGNALS
#include <doctest/doctest.h>

#include "services/phone.hpp"

int main(int argc, char** argv) {
    gdr::test::startJava();
    return doctest::Context(argc, argv).run();
}

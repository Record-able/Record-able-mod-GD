#pragma once
// Stops the whole process for a while, as Android does with an app that nobody sees. The steady clock goes on in that time.
#include <signal.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "core/common.hpp"

namespace gdr::test {

// Begins `after` from now, and lives until it is over. A second process does it, for this one cannot wake itself.
class Freeze {
public:
    Freeze(Nanos after, Nanos length) : helper_(fork()) {
        if (helper_ != 0) return;
        const pid_t game = getppid();
        sleepFor(after);
        kill(game, SIGSTOP);
        sleepFor(length);
        kill(game, SIGCONT);
        _exit(0);
    }
    ~Freeze() { waitpid(helper_, nullptr, 0); }
    Freeze(const Freeze&) = delete;
    Freeze& operator=(const Freeze&) = delete;

private:
    static void sleepFor(Nanos time) {
        const timespec length{.tv_sec = time_t(time / kSecond), .tv_nsec = long(time % kSecond)};
        nanosleep(&length, nullptr);
    }

    const pid_t helper_;
};

}  // namespace gdr::test

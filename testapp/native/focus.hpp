#pragma once
// Whether the app's window has the focus. The notification shade takes it away and gives it back, without a pause.
#include <atomic>

namespace gdrtest {

// change() belongs to the main thread, the others to any.
class Focus {
public:
    void change(bool has) {
        if (has) lossesAtGain_ = losses_.load();
        else losses_ += 1;
    }
    int losses() const { return losses_; }
    // It was lost after the moment when losses() gave this number, and has come back since then.
    bool wasAwaySince(int losses) const { return lossesAtGain_ > losses; }

private:
    std::atomic<int> losses_ = 0;
    std::atomic<int> lossesAtGain_ = 0;  // as many there had been when it came back the last time
};

}  // namespace gdrtest

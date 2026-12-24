#pragma once
// A recorder that records nothing but follows the rules of core/recorder.hpp and notes what it is asked for.
#include <string>
#include <utility>
#include <vector>

#include "core/recorder.hpp"

namespace gdr::test {

class PretendRecorder final : public Recorder {
public:
    struct Order {
        FileOrder files;
        RecordingOptions options;
    };
    Problem problem = Problem::none;            // what support() says
    bool storageMissing = false;                // what needsStoragePermission() says
    RecorderState now = RecorderState::idle;    // orders change it. The first picture and a failure are up to the test
    std::vector<Order> orders;
    std::vector<Nanos> frames;
    std::vector<RecorderEvent> events;          // what the next takeEvents() gives
    std::vector<std::string> steps;             // "order" and "finish". The test adds its own, to see what came first
    Nanos waited = 0;                           // the longest time that finish() was allowed
    bool finishesInTime = true;

    Problem support() const override { return problem; }
    std::string supportDetail() const override { return "7.1.2"; }
    bool needsStoragePermission() const override { return storageMissing; }
    RecorderState state() const override { return now; }
    void order(const FileOrder& files, const RecordingOptions& options) override {
        steps.push_back("order");
        orders.push_back({files, options});
        if (files.start) {
            if (now == RecorderState::idle) now = RecorderState::starting;
        } else if (files.end) {
            now = RecorderState::idle;
        }
    }
    void frame(Nanos time) override { frames.push_back(time); }
    std::vector<RecorderEvent> takeEvents() override { return std::exchange(events, {}); }
    bool finish(Nanos atMost) override {
        steps.push_back("finish");
        waited = atMost;
        return finishesInTime;
    }
};

}  // namespace gdr::test

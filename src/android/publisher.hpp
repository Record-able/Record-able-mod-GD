#pragma once
// The publish thread, gdr-save: finds the encoders when the game starts, finishes what a crash left behind, and brings every video into
// the gallery. It also keeps each recording that is over until its threads are done, because the game must never wait for them.
#include <condition_variable>
#include <deque>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "android/files.hpp"
#include "android/recording.hpp"
#include "core/common.hpp"
#include "core/quality.hpp"
#include "core/recorder.hpp"
#include "core/workfiles.hpp"

namespace gdr {

class Publisher {
public:
    struct Setup {
        std::string unfinished;  // the working folder
        std::string kept;        // where a video stays that does not reach the gallery
        WorkDisk* disk = nullptr;
        bool mayMove = true;
        bool abortWhileFinishing = false;
        std::function<void(RecorderEvent)> tell;  // on the publish thread
    };
    explicit Publisher(Setup setup);  // starts the thread
    ~Publisher();                     // tests only. finish() first

    // Any thread. All of these return at once, except finish().

    std::shared_future<std::vector<EncoderLimits>> encoders() const;
    // What earlier runs of the game have left in the working folder. Once, before the first save(), may be empty. The videos that did
    // not reach the gallery then are tried again too. One event says how many of all these arrived, and one that some still do not.
    void recover(std::vector<ReadyVideo> leftovers);
    void save(ReadyVideo video);
    // Takes over a recording that is over. `name` says in the log which one it is.
    void keepUntilDone(std::shared_ptr<Recording> recording, std::string name);

    // Waits until every video is in its place, and for the threads of the recordings too if there is time left. False: a video was not
    // in time. From now on nothing is done any more that only the log needs.
    bool finish(Nanos until);

private:
    struct Ending {
        std::shared_ptr<Recording> recording;
        std::string name;
        Nanos since = 0;
        bool late = false;  // the log says already that it does not end
    };
    struct Moved {
        std::string path;
        Nanos since = 0;
    };
    using Lock = std::unique_lock<std::mutex>;

    void add(std::function<void()> job);
    void run();
    void findThem();
    void carryOut(Lock& lock);
    void lookAtRecordings(Lock& lock);
    void lookAtGallery(Lock& lock);

    void recoverNow(const std::vector<ReadyVideo>& leftovers);
    std::optional<Published> put(const ReadyVideo& video, bool leftover);
    bool readable(const std::string& work) const;
    bool finishFile(const ReadyVideo& video, bool leftover);
    Problem whyNotWritten() const;
    Published bring(const std::string& file, const std::string& name);
    void tellKept(const ReadyVideo& video, Problem problem, std::string fileName, std::string folder);

    const Setup setup_;
    bool toldKept_ = false;  // of the publish thread: some video has its own message that it is not in the gallery
    std::promise<std::vector<EncoderLimits>> found_;
    const std::shared_future<std::vector<EncoderLimits>> encoders_ = found_.get_future().share();

    std::mutex mutex_;  // for the next seven
    std::condition_variable news_;
    std::deque<std::function<void()>> jobs_;
    std::vector<Ending> endings_;
    std::deque<Moved> unseen_;  // moved, and perhaps not yet seen by other apps
    bool busy_ = false;         // with a job
    bool finishing_ = false;
    bool closing_ = false;
    std::thread thread_;
};

}  // namespace gdr

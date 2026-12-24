#include "core/file_thread.hpp"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <exception>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <utility>

#include "core/awake_clock.hpp"
#include "core/file_desk.hpp"
#include "core/log.hpp"

namespace gdr {

namespace {

constexpr Nanos kLook = 250 * kMillisecond;  // how often free space, silence and deadlines are looked at
constexpr Nanos kMostAtOnce = kSecond;       // of the time counts from one look at the clock to the next
constexpr Nanos kSlow = 500 * kMillisecond;  // a step that takes longer gets a line in the log at once

}  // namespace

// The queue, the thread and the clock around the desk, which only the thread knows.
struct FileThread::Inside {
    using Work = std::function<void(FileDesk& desk, Nanos arrived)>;
    struct Message {
        Work work;
        Nanos arrived = 0;
        std::int64_t bytes = 0;  // of a packet
    };

    void start(Outside outside);
    void stop();

    void addOrder(Work work);  // the caller holds the mutex
    void add(Work work);       // whatever has to keep its place between the packets
    bool addPacket(Stream stream, std::int64_t bytes, Work work);

    std::mutex mutex;
    std::condition_variable wake;      // for the thread
    std::condition_variable finished;  // for finish()
    std::deque<Message> orders;        // these go first
    std::deque<Message> packets;       // and everything else
    std::int64_t waiting = 0;          // bytes of the packets
    std::set<Stream> full;             // the streams of which a packet was refused
    Stream lastStream = 0;
    std::uint64_t lastFile = 0;
    bool idle = false;                 // the desk has nothing to do
    bool failed = false;               // there is no thread any more
    bool closing = false;

private:
    void push(Work work, std::int64_t bytes);
    void run(Outside outside);
    void carryOut(FileDesk& desk, const Message& message, std::unique_lock<std::mutex>& lock);
    void fail(const std::string& why);

    AwakeClock clock_{kMostAtOnce};  // for all that the desk hears of the time. Behind the mutex
    std::int64_t mostWaiting_ = 0;  // since the last time that everything was done
    Nanos longest_ = 0;             // step
    std::thread thread_;
};

void FileThread::Inside::start(Outside outside) {
    // The system can refuse a thread, and that must not be thrown into the game.
    try {
        thread_ = std::thread([this, outside = std::move(outside)]() mutable {
            try {
                run(std::move(outside));
            } catch (const std::exception& error) {
                fail(error.what());
            } catch (...) {
                fail("nobody knows why");
            }
        });
    } catch (const std::exception& error) {
        fail(error.what());
    }
}

void FileThread::Inside::stop() {
    {
        const std::lock_guard lock(mutex);
        closing = true;
    }
    wake.notify_one();
    if (thread_.joinable()) thread_.join();
}

// What is on the disk by now is saved at the next start of the game.
void FileThread::Inside::fail(const std::string& why) {
    writeLog(LogLevel::error, "files: the file thread has failed: " + why);
    const std::lock_guard lock(mutex);
    failed = true;
    orders.clear();
    packets.clear();
    finished.notify_all();
}

void FileThread::Inside::addOrder(Work work) {
    if (failed) return;
    orders.push_back({.work = std::move(work)});
    wake.notify_one();
}

void FileThread::Inside::add(Work work) {
    const std::lock_guard lock(mutex);
    if (!failed) push(std::move(work), 0);
}

bool FileThread::Inside::addPacket(Stream stream, std::int64_t bytes, Work work) {
    {
        const std::lock_guard lock(mutex);
        // Nothing after a missing packet is of any use: a picture needs the ones before it, and packets of sound are counted.
        if (failed || full.contains(stream)) return false;
        if (waiting + bytes <= kMostWaitingBytes) {
            push(std::move(work), bytes);
            return true;
        }
        full.insert(stream);
    }
    writeLog(LogLevel::error, "files: more than 32 MiB wait for the disk, so the recording has to end");
    return false;
}

void FileThread::Inside::push(Work work, std::int64_t bytes) {
    waiting += bytes;
    mostWaiting_ = std::max(mostWaiting_, waiting);
    packets.push_back({std::move(work), clock_.now(), bytes});
    wake.notify_one();
}

void FileThread::Inside::run(Outside outside) {
    FileDesk desk(std::move(outside));
    std::unique_lock lock(mutex);
    Nanos nextLook = 0;
    while (!closing) {
        idle = desk.idle();
        // The desk lives in the time of the packets. When the disk has held everything up, an encoder must not seem silent or late
        // while its packets are still waiting here. Nor when Android had frozen the process, with its last pictures ready to be taken.
        const Nanos time = clock_.now();
        const Nanos now = packets.empty() ? time : packets.front().arrived;
        if (!orders.empty()) {
            const Message order = std::move(orders.front());
            orders.pop_front();
            carryOut(desk, order, lock);
        } else if (!idle && now >= nextLook) {
            nextLook = now + kLook;
            carryOut(desk, {.work = [](FileDesk& all, Nanos when) { all.tick(when); }, .arrived = now}, lock);
        } else if (!packets.empty()) {
            const Message packet = std::move(packets.front());
            packets.pop_front();
            waiting -= packet.bytes;
            carryOut(desk, packet, lock);
        } else if (!idle) {
            wake.wait_for(lock, std::chrono::nanoseconds(nextLook - now));
        } else if (mostWaiting_ > 0) {
            const std::string line = "files: all done, at most " + std::to_string(mostWaiting_) +
                                     " bytes had to wait, the longest step took " + std::to_string(longest_ / kMillisecond) + " ms";
            mostWaiting_ = longest_ = 0;
            idle = false;  // finish() waits for the line as well
            lock.unlock();
            writeLog(LogLevel::info, line);
            lock.lock();
        } else {
            finished.notify_all();
            wake.wait(lock);
        }
    }
}

// Without the mutex, so that nobody waits for the disk or for the log.
void FileThread::Inside::carryOut(FileDesk& desk, const Message& message, std::unique_lock<std::mutex>& lock) {
    idle = false;
    lock.unlock();
    const Nanos begun = steadyNow();
    message.work(desk, message.arrived);
    const Nanos took = steadyNow() - begun;
    if (took > kSlow) writeLog(LogLevel::warn, "files: a step took " + std::to_string(took / kMillisecond) + " ms");
    lock.lock();
    longest_ = std::max(longest_, took);
}

FileThread::FileThread(Outside outside) : inside_(std::make_unique<Inside>()) { inside_->start(std::move(outside)); }

FileThread::~FileThread() { inside_->stop(); }

FileThread::Stream FileThread::begin(bool withSound) {
    const std::lock_guard lock(inside_->mutex);
    const Stream stream = ++inside_->lastStream;
    inside_->addOrder([=](FileDesk& desk, Nanos) { desk.beginStream(stream, withSound); });
    return stream;
}

std::uint64_t FileThread::order(Stream stream, const FileOrder& order) {
    const std::lock_guard lock(inside_->mutex);
    const std::uint64_t file = order.start ? ++inside_->lastFile : 0;
    inside_->addOrder([=](FileDesk& desk, Nanos) { desk.order(stream, order, file); });
    return file;
}

void FileThread::cut(Stream stream, Nanos at, std::uint64_t file) {
    inside_->add([=](FileDesk& desk, Nanos arrived) { desk.cut(stream, at, file, arrived); });
}

void FileThread::video(Stream stream, VideoHeader header) {
    inside_->add([stream, header = std::move(header)](FileDesk& desk, Nanos) { desk.video(stream, header); });
}

bool FileThread::video(Stream stream, VideoPacket packet) {
    const std::int64_t bytes = std::ssize(packet.data);
    return inside_->addPacket(stream, bytes, [stream, packet = std::move(packet)](FileDesk& desk, Nanos arrived) mutable {
        desk.video(stream, std::move(packet), arrived);
    });
}

void FileThread::sound(Stream stream, SoundHeader header) {
    inside_->add([stream, header = std::move(header)](FileDesk& desk, Nanos) { desk.sound(stream, header); });
}

bool FileThread::sound(Stream stream, Bytes packet) {
    const std::int64_t bytes = std::ssize(packet);
    return inside_->addPacket(stream, bytes, [stream, packet = std::move(packet)](FileDesk& desk, Nanos) mutable {
        desk.sound(stream, std::move(packet));
    });
}

void FileThread::noSound(Stream stream) { soundEnded(stream); }

void FileThread::end(Stream stream, bool failed) {
    inside_->add([=](FileDesk& desk, Nanos arrived) { desk.end(stream, arrived, failed); });
}

void FileThread::videoEnded(Stream stream) {
    inside_->add([=](FileDesk& desk, Nanos) { desk.videoEnded(stream); });
}

void FileThread::soundEnded(Stream stream) {
    inside_->add([=](FileDesk& desk, Nanos) { desk.soundEnded(stream); });
}

bool FileThread::failed() const {
    const std::lock_guard lock(inside_->mutex);
    return inside_->failed;
}

bool FileThread::finish(Nanos atMost) {
    std::unique_lock lock(inside_->mutex);
    const auto done = [this] { return inside_->failed || (inside_->idle && inside_->orders.empty() && inside_->packets.empty()); };
    return inside_->finished.wait_for(lock, std::chrono::nanoseconds(atMost), done) && !inside_->failed;
}

}  // namespace gdr

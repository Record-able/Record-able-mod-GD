#pragma once
// The steps that try the Android services of the recorder on a real Android: what a desktop JVM with stand-ins cannot show.
#include <jni.h>

#include <string>

#include "core/common.hpp"
#include "core/names.hpp"
#include "plan.hpp"
#include "results.hpp"

namespace gdrtest {

struct Folders {
    std::string shared;    // the app's own in shared storage, where it works as the mod does in Geode's: unfinished, videos, sample.mp4
    std::string internal;  // only for this app, on the same disk
};

gdr::LocalTime localTime();

// GL thread, in a call from Java. Afterwards java::start() has worked again, with all ways open.
gdr::Status tryContext(JavaVM* vm);

// These take their time. On a thread of their own.
gdr::Status tryEncoders(const Step& step);
gdr::Status tryThreads();
gdr::Status tryGallery(const std::string& what, const Folders& folders, Results& results);

}  // namespace gdrtest

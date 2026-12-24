#pragma once
// The phone of these tests: a desktop JVM with stand-ins for Android's classes from tests/java, and a folder as shared storage.
#include <doctest/doctest.h>
#include <jni.h>

#include <string>
#include <vector>

namespace gdr::test {

inline constexpr const char* kGallery = "/Movies/GD Record-able/";

// For main(), once, before the first Phone.
void startJava();
JavaVM* vm();
JNIEnv* env();  // of the main thread

// One test case with everything as new. java::startWith() has already worked.
class Phone {
public:
    explicit Phone(int sdk = 36);
    ~Phone();
    Phone(const Phone&) = delete;
    Phone& operator=(const Phone&) = delete;

    // Of the stand-ins, see tests/java/gdr/Phone.java.
    void set(const char* field, const std::string& value);
    std::string get(const char* field);
    void openWay(const char* way);
    void addEncoder(const std::string& facts);
    std::string kindOf(jobject context);

    void changeSdk(int sdk);                          // as if the game had been started on another Android
    void failAt(const std::string& call);             // of the stand-in for MediaStore
    std::vector<std::string> storeCalls();            // since the last time, each whole
    std::string storeWords();                         // the same, only the first word of each: "insert open update"
    std::string heard();                              // our log since the last time, "! " before warnings and errors

    // The file operations of the tests know nothing of files.cpp.
    std::string write(const std::string& path, const std::string& content);  // gives back the path
    static std::string content(const std::string& path);
    static bool exists(const std::string& path);
    static std::vector<std::string> names(const std::string& folder);  // everything in it, in alphabetical order

    std::string root;     // shared storage
    std::string gallery;  // Movies/GD Record-able in it, ends with /
    std::string work;     // for unfinished files
    std::string kept;     // for what cannot get into the gallery, not made yet
};

// A disk of its own at this path, which is made if needed. Ends with the program at the latest, whatever happens to it.
class OtherDisk {
public:
    OtherDisk(std::string path, const char* options);  // "size=2m"
    ~OtherDisk();
    OtherDisk(const OtherDisk&) = delete;
    OtherDisk& operator=(const OtherDisk&) = delete;

private:
    std::string path_;
};

// The files and folders given to fsync and fdatasync since the last time.
std::vector<std::string> flushed();
// From here on flushing this path, or any when it is empty, fails with this errno. 0: nothing fails.
void failFlush(int error, std::string path = "");

}  // namespace gdr::test

template <>
struct doctest::StringMaker<std::vector<std::string>> {
    static String convert(const std::vector<std::string>& texts) {
        std::string all;
        for (const std::string& text : texts) all += "\n    " + text;
        return all.c_str();
    }
};

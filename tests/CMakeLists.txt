# The tests that run on Ubuntu, without a phone and without the game. tools/test.sh builds and runs them, three times over:
# with clang++, with g++ and GDR_SANITIZE=address,undefined, and with g++ and GDR_SANITIZE=thread.
cmake_minimum_required(VERSION 3.25)
project(gdr_tests LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_package(doctest REQUIRED)  # the package doctest-dev
find_package(Threads REQUIRED)
enable_testing()

add_compile_options(-Wall -Wextra -Wshadow -Werror -g)
add_compile_definitions(_GLIBCXX_ASSERTIONS)  # an empty optional or an index outside a vector stops the test
set(GDR_SANITIZE "" CACHE STRING "What to watch for while the tests run, as in -fsanitize=")
if(GDR_SANITIZE)
    add_compile_options(-O1 -fno-omit-frame-pointer -fsanitize=${GDR_SANITIZE} -fno-sanitize-recover=all)
    add_link_options(-fsanitize=${GDR_SANITIZE})
else()
    add_compile_options(-O2)
endif()

cmake_path(GET CMAKE_CURRENT_SOURCE_DIR PARENT_PATH gdr_root)
file(GLOB core_files CONFIGURE_DEPENDS ${gdr_root}/src/core/*.cpp)
add_library(gdr_core STATIC ${core_files})
target_include_directories(gdr_core PUBLIC ${gdr_root}/src)
target_link_libraries(gdr_core PUBLIC Threads::Threads)

# What every test program shares: the only main(), and the helpers in support/.
file(GLOB support_files CONFIGURE_DEPENDS support/*.cpp)
add_library(gdr_test_main OBJECT main.cpp ${support_files})
target_include_directories(gdr_test_main PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(gdr_test_main PUBLIC gdr_core doctest::doctest)
if(CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
    # For clang only, doctest 2.4.12 includes <ciso646>, and all there is to that header of g++ 15 is a #warning.
    target_compile_options(gdr_test_main PUBLIC "-Wno-#warnings")
endif()

function(gdr_add_test name)  # gdr_add_test(<name> <source>...)
    if(GDR_SANITIZE STREQUAL "thread" AND NOT name MATCHES "_threads_test$")
        return()
    endif()
    add_executable(${name} ${ARGN})
    target_link_libraries(${name} PRIVATE gdr_test_main)
    add_test(NAME ${name} COMMAND ${name})
    set_tests_properties(${name} PROPERTIES LABELS doctest)  # test.sh then insists on doctest's summary
endfunction()

# One program per file.
file(GLOB test_files CONFIGURE_DEPENDS *_test.cpp)
foreach(file IN LISTS test_files)
    cmake_path(GET file STEM name)
    gdr_add_test(${name} ${file})
endforeach()

if(TEST sound_timeline_test)
    set_tests_properties(sound_timeline_test PROPERTIES TIMEOUT 300)  # a minute with the address checker, longer on a busy PC
endif()

# The files of src/game that know neither Geode nor the game. The others only build as part of the mod.
set(plain_game_files ${gdr_root}/src/game/rules ${gdr_root}/src/game/texts ${gdr_root}/src/game/message_line
    ${gdr_root}/src/game/frame_log ${gdr_root}/src/game/session)
list(TRANSFORM plain_game_files APPEND .hpp OUTPUT_VARIABLE plain_game_headers)
list(TRANSFORM plain_game_files APPEND .cpp)

# Every header of core, every plain one of game and those for graphics and the encoders compile alone, as the first line of a file,
# and may be included twice. One test case per header.
file(GLOB plain_headers RELATIVE ${gdr_root}/src CONFIGURE_DEPENDS ${gdr_root}/src/core/*.hpp ${plain_game_headers}
    ${gdr_root}/src/game/gl_watch.hpp ${gdr_root}/src/android/gl.hpp ${gdr_root}/src/android/capture.hpp
    ${gdr_root}/src/android/video_encoder.hpp ${gdr_root}/src/android/sound_encoder.hpp ${gdr_root}/src/android/phone.hpp
    ${gdr_root}/src/android/recording.hpp ${gdr_root}/src/android/publisher.hpp)
foreach(header IN LISTS plain_headers)
    file(CONFIGURE OUTPUT headers/${header}.cpp @ONLY CONTENT [[
#include "@header@"
#include "@header@"
#include <doctest/doctest.h>
TEST_CASE("@header@ compiles alone") {}
]])
    list(APPEND header_files ${CMAKE_CURRENT_BINARY_DIR}/headers/${header}.cpp)
endforeach()
gdr_add_test(headers_test ${header_files})

# Programs that need more than core go below, each in a section of its own: the Android services in a desktop JVM, graphics on
# Mesa, files with real streams. A file <name>_test.cpp in this folder has its target already, and only lacks target_sources() and
# target_link_libraries(). tools/test.sh finds, builds and runs whatever is a CTest entry with a target of the same name:
#     add_executable(<name> ...), or add_custom_target(<name> DEPENDS ...) for a script
#     add_test(NAME <name> COMMAND ...)
# Without doctest, the last line that it prints has to say what it has looked at.
# Environment, TIMEOUT and forbidden output are CTest properties. What only has to run once goes into if(NOT GDR_SANITIZE).

# The rules of the game part.
foreach(name game_test session_test)
    if(TARGET ${name})  # neither exists for the thread checker
        target_sources(${name} PRIVATE ${plain_game_files})
    endif()
endforeach()

# The parts of the test app that need no Android.
foreach(part plan mixer memory messages room storm opening beginnings)
    if(TARGET ${part}_test)  # none exists for the thread checker
        target_sources(${part}_test PRIVATE ${gdr_root}/testapp/native/${part}.cpp)
        target_include_directories(${part}_test PRIVATE ${gdr_root}/testapp/native)
    endif()
endforeach()
foreach(part messages storm)
    if(TARGET ${part}_test)
        target_sources(${part}_test PRIVATE ${gdr_root}/testapp/native/plan.cpp)
    endif()
endforeach()
if(TARGET storm_test)
    target_sources(storm_test PRIVATE ${gdr_root}/testapp/native/opening.cpp)
endif()
if(TARGET plan_test)
    target_compile_definitions(plan_test PRIVATE GDR_LISTS="${gdr_root}/tools")
endif()
if(TARGET focus_test)
    target_include_directories(focus_test PRIVATE ${gdr_root}/testapp/native)
endif()

# Real streams from ffmpeg through SegmentWriter, looked at by ffmpeg. Once is enough: the unit tests run with every checker.
# tests/tools/test_sh_test.sh builds a small copy of the project without this folder.
if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/media AND NOT GDR_SANITIZE)
    set(media_streams ${CMAKE_CURRENT_BINARY_DIR}/media/streams)
    add_custom_command(OUTPUT ${media_streams}/made
        COMMAND ${CMAKE_COMMAND} -E rm -rf ${media_streams}
        COMMAND ${CMAKE_COMMAND} -E make_directory ${media_streams}
        COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/media/make_media.sh ${media_streams}
        COMMAND ${CMAKE_COMMAND} -E touch ${media_streams}/made
        DEPENDS media/make_media.sh)
    add_executable(media_encoders media/encoders.cpp)
    target_include_directories(media_encoders PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_link_libraries(media_encoders PRIVATE gdr_core)
    add_custom_target(media_test DEPENDS media_encoders ${media_streams}/made)
    # Flash and click have to be within 1 ms.
    add_test(NAME media_test COMMAND python3 -I ${CMAKE_CURRENT_SOURCE_DIR}/media/check_media.py $<TARGET_FILE:media_encoders>
        ${media_streams} ${CMAKE_CURRENT_BINARY_DIR}/media/files 1)
    set_tests_properties(media_test PROPERTIES TIMEOUT 300)
endif()

# The headers of the NDK for the parts below. They are copied, because the folder they lie in also has Android's C library.
set(ndk $ENV{ANDROID_NDK_ROOT})
if(NOT ndk)
    set(ndk /opt/android/android-ndk-r29)
endif()
set(ndk_headers ${ndk}/toolchains/llvm/prebuilt/linux-x86_64/sysroot/usr/include)

# Graphics on Mesa's software driver.
set(graphics_driver EGL_PLATFORM=surfaceless LIBGL_ALWAYS_SOFTWARE=1 GALLIUM_DRIVER=llvmpipe)
if(TARGET gl_watch_test OR EXISTS ${gdr_root}/src/android/capture.hpp)
    foreach(folder EGL GLES2 GLES3 KHR)
        file(COPY ${ndk_headers}/${folder} DESTINATION graphics_headers)
    endforeach()
endif()

# The picture's way from the game to the encoder.
if(EXISTS ${gdr_root}/src/android/capture.hpp)
    add_library(gdr_graphics STATIC ${gdr_root}/src/android/gl.cpp ${gdr_root}/src/android/capture.cpp)
    target_include_directories(gdr_graphics SYSTEM PUBLIC ${CMAKE_CURRENT_BINARY_DIR}/graphics_headers)
    target_compile_definitions(gdr_graphics PUBLIC EGL_NO_X11)
    target_link_libraries(gdr_graphics PUBLIC gdr_core ${CMAKE_DL_LIBS})

    gdr_add_test(gl_es2_test gl_test.cpp)  # the same cases on a driver that only has OpenGL ES 2
    foreach(name gl_test gl_es2_test capture_threads_test headers_test)
        if(TARGET ${name})  # most of them do not exist for the thread checker
            target_link_libraries(${name} PRIVATE gdr_graphics)
            set_property(TEST ${name} PROPERTY ENVIRONMENT ${graphics_driver})
        endif()
    endforeach()
    if(TARGET gl_es2_test)
        set_property(TEST gl_es2_test APPEND PROPERTY ENVIRONMENT MESA_GLES_VERSION_OVERRIDE=2.0)
        target_compile_definitions(gl_test PRIVATE GDR_DRIVER_VERSION=3)
        target_compile_definitions(gl_es2_test PRIVATE GDR_DRIVER_VERSION=2)
    endif()
endif()

# The look at the OpenGL state around our drawing, with OpenGL ES 3 and with ES 2 only.
if(TARGET gl_watch_test)
    find_library(gdr_egl NAMES libEGL.so.1 REQUIRED)
    find_library(gdr_gles NAMES libGLESv2.so.2 REQUIRED)
    gdr_add_test(gl_watch_es2_test gl_watch_test.cpp)
    foreach(name gl_watch_test gl_watch_es2_test)
        target_sources(${name} PRIVATE ${gdr_root}/src/game/gl_watch.cpp)
        target_include_directories(${name} SYSTEM PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/graphics_headers)
        target_compile_definitions(${name} PRIVATE EGL_NO_X11)
        target_link_libraries(${name} PRIVATE ${gdr_egl} ${gdr_gles})
        set_property(TEST ${name} PROPERTY ENVIRONMENT ${graphics_driver})
    endforeach()
    set_property(TEST gl_watch_es2_test APPEND PROPERTY ENVIRONMENT MESA_GLES_VERSION_OVERRIDE=2.0)
    target_compile_definitions(gl_watch_test PRIVATE GDR_DRIVER_VERSION=3)
    target_compile_definitions(gl_watch_es2_test PRIVATE GDR_DRIVER_VERSION=2)
endif()

# The two encoders, with a stand-in for Android's codecs that has their library's name, because some calls are looked up in it.
if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/codecs AND NOT GDR_SANITIZE STREQUAL "thread")
    foreach(folder android media)
        file(COPY ${ndk_headers}/${folder} DESTINATION codec_headers)
    endforeach()
    add_library(gdr_codec_stand_in SHARED codecs/stand_in.cpp)
    set_target_properties(gdr_codec_stand_in PROPERTIES OUTPUT_NAME mediandk)
    target_include_directories(gdr_codec_stand_in PUBLIC ${CMAKE_CURRENT_SOURCE_DIR} ${gdr_root}/src)
    target_include_directories(gdr_codec_stand_in SYSTEM PUBLIC ${CMAKE_CURRENT_BINARY_DIR}/codec_headers)
    # What Android's own C library defines for them.
    target_compile_options(gdr_codec_stand_in PUBLIC "-D__INTRODUCED_IN(level)=" "-D__BIONIC_AVAILABILITY_GUARD(level)=1"
        $<$<CXX_COMPILER_ID:GNU>:-D_Nullable= -D_Nonnull=>)
    add_library(gdr_codecs STATIC ${gdr_root}/src/android/codec.cpp ${gdr_root}/src/android/video_encoder.cpp
        ${gdr_root}/src/android/sound_encoder.cpp)
    target_link_libraries(gdr_codecs PUBLIC gdr_core gdr_codec_stand_in ${CMAKE_DL_LIBS})
    foreach(name video_encoder_test sound_encoder_test)
        target_link_libraries(${name} PRIVATE gdr_codecs)
    endforeach()
endif()

# The whole recorder with all of its threads on a pretend phone, whose libEGL.so.1 has the real one's name because it is looked up.
if(TARGET recorder_threads_test)
    file(COPY ${ndk_headers}/jni.h DESTINATION recorder_headers)
    add_library(gdr_pretend_graphics SHARED recorder/graphics.cpp)
    set_target_properties(gdr_pretend_graphics PROPERTIES OUTPUT_NAME EGL VERSION 1 SOVERSION 1)
    target_include_directories(gdr_pretend_graphics PUBLIC ${CMAKE_CURRENT_SOURCE_DIR} ${gdr_root}/src)
    target_include_directories(gdr_pretend_graphics SYSTEM PUBLIC ${CMAKE_CURRENT_BINARY_DIR}/graphics_headers)
    target_compile_definitions(gdr_pretend_graphics PUBLIC EGL_NO_X11)
    foreach(name recorder_threads_test storm_threads_test)
        target_sources(${name} PRIVATE recorder/services.cpp ${gdr_root}/src/android/recorder.cpp
            ${gdr_root}/src/android/recording.cpp ${gdr_root}/src/android/publisher.cpp ${gdr_root}/src/android/capture.cpp
            ${gdr_root}/src/android/gl.cpp ${gdr_root}/src/android/java.cpp)
        target_include_directories(${name} SYSTEM PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/recorder_headers)
        target_link_libraries(${name} PRIVATE gdr_pretend_graphics ${CMAKE_DL_LIBS})
        set_tests_properties(${name} PROPERTIES TIMEOUT 1200)  # eight minutes: they wait for encoders that never answer, and for a storm
    endforeach()
    foreach(part storm messages memory plan opening beginnings)
        target_sources(storm_threads_test PRIVATE ${gdr_root}/testapp/native/${part}.cpp)
    endforeach()
    target_include_directories(storm_threads_test PRIVATE ${gdr_root}/testapp/native)
endif()

# The Android services in a desktop JVM, with stand-ins for Android's classes. The JVM does not run under the thread checker.
if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/services AND NOT GDR_SANITIZE STREQUAL "thread")
    find_package(Java 21 REQUIRED COMPONENTS Development)
    find_package(JNI REQUIRED COMPONENTS JVM)
    file(GLOB_RECURSE stand_ins CONFIGURE_DEPENDS java/*.java)
    set(stand_in_classes ${CMAKE_CURRENT_BINARY_DIR}/stand_ins)
    add_custom_command(OUTPUT ${stand_in_classes}/made
        COMMAND ${CMAKE_COMMAND} -E rm -rf ${stand_in_classes}
        COMMAND ${Java_JAVAC_EXECUTABLE} -Xlint:all -Werror -d ${stand_in_classes} ${stand_ins}
        COMMAND ${CMAKE_COMMAND} -E touch ${stand_in_classes}/made
        DEPENDS ${stand_ins})
    file(GLOB service_files CONFIGURE_DEPENDS services/*.cpp)
    set(service_sources ${gdr_root}/src/android/java.cpp ${gdr_root}/src/android/encoders.cpp ${gdr_root}/src/android/files.cpp)
    add_executable(services ${service_files} ${service_sources} ${stand_in_classes}/made)
    target_include_directories(services PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_compile_definitions(services PRIVATE GDR_STAND_INS="${stand_in_classes}" DOCTEST_CONFIG_TREAT_CHAR_STAR_AS_STRING)
    target_link_libraries(services PRIVATE gdr_core doctest::doctest JNI::JVM)
    if(CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
        target_compile_options(services PRIVATE "-Wno-#warnings")  # as for gdr_test_main
    endif()
    add_test(NAME services COMMAND services)
    # The JVM's own checks only print what they find. The JVM needs SIGSEGV for itself, and its memory looks like leaks.
    set_tests_properties(services PROPERTIES LABELS doctest
        FAIL_REGULAR_EXPRESSION "WARNING in native method;FATAL ERROR in native method"
        ENVIRONMENT "ASAN_OPTIONS=handle_segv=0:allow_user_segv_handler=1:detect_leaks=0")

    if(NOT GDR_SANITIZE)
        add_custom_target(jni_names)
        add_test(NAME jni_names COMMAND python3 -I ${gdr_root}/tools/check_jni_names.py
            /opt/android/sdk/platforms/android-35/data/api-versions.xml ${gdr_root}/src/android ${gdr_root}/testapp/native)
    endif()
endif()

# Core and the Android part with the NDK for the three kinds of phone: without a warning, and without a function that Android 7
# lacks. Twice would say nothing new.
if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/android_builds AND NOT GDR_SANITIZE)
    set(phones ${CMAKE_CURRENT_BINARY_DIR}/android_builds)
    add_custom_target(android_builds COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/android_builds/build.sh ${phones})
    add_test(NAME android_builds COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/android_builds/check.sh ${phones})
endif()

# The native half of the test app, with everything of src/core and src/android in it, built as the mod is: for Android 6 and with
# the C++ library in a file of its own.
cmake_minimum_required(VERSION 3.25)
project(gdrtest LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
file(GLOB files CONFIGURE_DEPENDS native/*.cpp ../src/core/*.cpp ../src/android/*.cpp)
add_library(gdrtest SHARED ${files})
target_include_directories(gdrtest PRIVATE native ../src)
target_compile_options(gdrtest PRIVATE -Wall -Wextra -Wshadow -Werror -Werror=unguarded-availability)
target_link_libraries(gdrtest PRIVATE EGL GLESv2 mediandk android log)

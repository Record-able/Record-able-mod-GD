# GD Record-able for one kind of phone. tools/build_mod.sh builds both and joins them into one .geode file.
cmake_minimum_required(VERSION 3.25)
file(READ mod.json mod_json)
string(JSON mod_version GET "${mod_json}" version)
string(REPLACE "v" "" mod_version "${mod_version}")
project(GDRecordable VERSION ${mod_version} LANGUAGES CXX C ASM)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_VISIBILITY_PRESET hidden)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
add_compile_options(-g1)  # enough to turn an address of a crash dump into a function and a line

# Geode adds its own headers and the game's to every file of the mod target, and those rename OpenGL ES 3 functions. So core and
# the Android part are libraries of their own, which know neither. src/core/no_geode.cpp keeps watch over that.
set(gdr_warnings -Wall -Wextra -Wshadow -Werror=unguarded-availability)

file(GLOB core_files CONFIGURE_DEPENDS src/core/*.cpp)
add_library(gdr_core STATIC ${core_files})
target_include_directories(gdr_core PUBLIC src)
target_compile_options(gdr_core PRIVATE ${gdr_warnings})

file(GLOB game_files CONFIGURE_DEPENDS src/game/*.cpp)
add_library(${PROJECT_NAME} SHARED ${game_files})
target_compile_options(${PROJECT_NAME} PRIVATE -Wall -Wextra -Wno-unused-parameter)
# The SDK does not link the shared C++ library itself, and it has to come before the game's own copy.
target_link_libraries(${PROJECT_NAME} PRIVATE c++_shared)

file(GLOB android_files CONFIGURE_DEPENDS src/android/*.cpp)
if(android_files)  # CMake refuses a library without files
    add_library(gdr_android STATIC ${android_files})
    target_link_libraries(gdr_android PUBLIC gdr_core PRIVATE mediandk android)
    target_compile_options(gdr_android PRIVATE ${gdr_warnings})
    target_link_libraries(${PROJECT_NAME} PRIVATE gdr_android)
endif()
target_link_libraries(${PROJECT_NAME} PRIVATE gdr_core)

add_subdirectory($ENV{GEODE_SDK} ${CMAKE_CURRENT_BINARY_DIR}/geode)
target_compile_options(GeodeBindings PRIVATE -w)  # not our code, so every warning that shows up is ours

# setup_geode_mod strips the library after linking. This has to stand before it, to keep a copy that can explain a crash dump.
add_custom_command(TARGET ${PROJECT_NAME} POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy $<TARGET_FILE:${PROJECT_NAME}> ${CMAKE_BINARY_DIR}/${PROJECT_NAME}.unstripped.so)
setup_geode_mod(${PROJECT_NAME} LINK_TYPE PRIVATE)

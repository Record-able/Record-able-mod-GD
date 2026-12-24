# Everything of src/core and src/android as one library for a phone, so that the linker sees every function they need. Nothing is
# hidden as it is in the mod: the linker would leave out what nobody calls here, and what that needs with it.
cmake_minimum_required(VERSION 3.25)
project(gdr_phone LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
file(GLOB files CONFIGURE_DEPENDS ../../src/core/*.cpp ../../src/android/*.cpp)
add_library(gdr_phone SHARED ${files})
target_include_directories(gdr_phone PRIVATE ../../src)
target_compile_options(gdr_phone PRIVATE -Wall -Wextra -Wshadow -Werror -Werror=unguarded-availability)
target_link_libraries(gdr_phone PRIVATE mediandk android)  # as in the mod. Everything else is looked up at run time

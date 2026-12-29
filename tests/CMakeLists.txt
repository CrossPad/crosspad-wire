# Host tests for Wire's engine (no LVGL, no board) and wire_render, which
# writes a score to a WAV. Build and run:
#   cmake -S tests -B tests/build && cmake --build tests/build && ctest --test-dir tests/build
# crosspad-core is used for its headers; by default it is the sibling
# component of a platform checkout, else pass -DCROSSPAD_CORE_DIR=<path>.

cmake_minimum_required(VERSION 3.14)
project(crosspad-wire-tests CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()

set(CROSSPAD_CORE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../crosspad-core" CACHE PATH "crosspad-core checkout (headers)")

include(FetchContent)
FetchContent_Declare(
    Catch2
    GIT_REPOSITORY https://github.com/catchorg/Catch2.git
    GIT_TAG        v3.5.0
)
FetchContent_MakeAvailable(Catch2)

include(CTest)
include(Catch)

add_library(wire_engine STATIC ../src/WireEngine.cpp)
target_include_directories(wire_engine PUBLIC ../src ${CROSSPAD_CORE_DIR}/include)
target_compile_options(wire_engine PRIVATE -Wall -Wextra -O2)

add_executable(wire_render ../tools/render.cpp)
target_link_libraries(wire_render PRIVATE wire_engine)

add_executable(crosspad_wire_tests test_wire_engine.cpp)
target_link_libraries(crosspad_wire_tests PRIVATE wire_engine Catch2::Catch2WithMain)
target_compile_options(crosspad_wire_tests PRIVATE -Wall -Wextra -O2)
catch_discover_tests(crosspad_wire_tests)

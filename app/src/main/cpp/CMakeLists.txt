cmake_minimum_required(VERSION 3.22)
project(tapefour CXX)
set(CMAKE_CXX_STANDARD 17)
find_package(oboe REQUIRED CONFIG)
add_library(tapefour SHARED jni.cpp engine/engine.cpp engine/tape.cpp)
# Audio code is optimised in debug builds too, otherwise it cannot keep up.
target_compile_options(tapefour PRIVATE -O3 -ffp-contract=fast -fno-math-errno -Wall -Wextra)
target_link_libraries(tapefour oboe::oboe android log)
target_compile_definitions(tapefour PRIVATE $<$<CONFIG:Debug>:T4_DEMO_SYNTH>)

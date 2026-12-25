#!/bin/sh
# Builds the app's native library for this PC, so the Kotlin app can be tested without a phone.
set -e
cd "$(dirname "$0")"
J=$(dirname "$(dirname "$(readlink -f "$(command -v javac)")")"); S=../app/src/main/cpp; mkdir -p out
g++ -std=c++20 -O2 -shared -fPIC -pthread -include chrono -DT4_DEMO_SYNTH -Ifake -I"$J/include" -I"$J/include/linux" -I$S $S/jni.cpp $S/engine/engine.cpp $S/engine/tape.cpp -o out/libtapefour.so

#!/bin/sh
# Engine tests on a PC: ./run.sh
set -e
cd "$(dirname "$0")"
S=../app/src/main/cpp/engine; F="-std=c++17 -Wall -Wextra -include functional -include chrono -pthread test.cpp $S/engine.cpp $S/tape.cpp"
g++ -O2 $F -o /tmp/t_rel && /tmp/t_rel
g++ -O1 -g -fsanitize=thread $F -o /tmp/t_tsan && /tmp/t_tsan x
g++ -O1 -g -fsanitize=address,undefined $F -o /tmp/t_asan && /tmp/t_asan x

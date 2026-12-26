#!/bin/sh
# Computer-side tests:
#   test.cpp  the frame decoder (esb.h) and the cabinet test's bookkeeping (cabinet.h)
#   sim.cpp   the whole sketch against a simulated radio, nine cabinet situations
# Needs a C++17 compiler (clang++ or g++); set CXX to choose one. Set
# SIM_LOG_DIR to a folder to keep each simulation's serial output.
set -e
cd "$(dirname "$0")"
CXX="${CXX:-c++}"
OUT="$(mktemp -d)"
trap 'rm -rf "$OUT"' EXIT
FLAGS="-std=c++17 -Wall -Wextra -Wshadow -fsanitize=address,undefined -g"
$CXX $FLAGS test.cpp -o "$OUT/test"
"$OUT/test"
$CXX $FLAGS -O1 -Wno-unused-parameter -Imock sim.cpp -o "$OUT/sim"
"$OUT/sim"

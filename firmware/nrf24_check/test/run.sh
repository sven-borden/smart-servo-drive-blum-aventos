#!/bin/sh
# Builds and runs the computer-side test of esb.h (the sniffer's frame decoder).
# Needs a C++17 compiler (clang++ or g++); set CXX to choose one.
set -e
cd "$(dirname "$0")"
CXX="${CXX:-c++}"
OUT="$(mktemp -d)"
trap 'rm -rf "$OUT"' EXIT
$CXX -std=c++17 -Wall -Wextra -Wshadow -fsanitize=address,undefined -g test.cpp -o "$OUT/test"
"$OUT/test"

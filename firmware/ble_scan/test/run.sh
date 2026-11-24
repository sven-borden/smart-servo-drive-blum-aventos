#!/bin/sh
# Builds and runs the computer-side test of ble_scan.ino.
# Needs a C++20 compiler (clang++ or g++); set CXX to choose one.
set -e
cd "$(dirname "$0")"
CXX="${CXX:-c++}"
OUT="$(mktemp -d)"
trap 'rm -rf "$OUT"' EXIT
FLAGS="-std=c++20 -Wall -Wextra -Wformat=2 -Wshadow -Wno-unused-function -fsanitize=address,undefined -g -I stubs"

status=0
for scenario in desk headless; do
  define=""
  [ "$scenario" = headless ] && define="-DHEADLESS"
  $CXX $FLAGS $define test.cpp -o "$OUT/$scenario"
  if "$OUT/$scenario" > "$OUT/$scenario.out" 2> "$OUT/$scenario.err"; then
    echo "$scenario: passed"
  else
    echo "$scenario: FAILED"
    cat "$OUT/$scenario.err"
    status=1
  fi
done
exit $status

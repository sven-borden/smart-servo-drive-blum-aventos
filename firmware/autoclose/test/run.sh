#!/bin/sh
# Computer-side tests:
#   prototypes.sh  a type the Arduino build would not see in a signature
#   test.cpp       the rules (flap.h) and the radio facts (blum.h)
#   sim.cpp        the whole sketch against simulated flaps, home Wi-Fi and website
# Needs a C++17 compiler (clang++ or g++); set CXX to choose one.
set -e
cd "$(dirname "$0")"
CXX="${CXX:-c++}"
OUT="$(mktemp -d)"
trap 'rm -rf "$OUT"' EXIT
CHECK=../../nrf24_check
cmp ../esb.h $CHECK/esb.h   # one decoder, copied: an Arduino sketch cannot include another folder's
$CHECK/test/prototypes.sh ../autoclose.ino
FLAGS="-std=c++17 -Wall -Wextra -fsanitize=address,undefined -g -O1"
$CXX $FLAGS test.cpp -o "$OUT/test"
"$OUT/test"
$CXX $FLAGS -Wno-unused-parameter -Imock -I$CHECK/test/mock -include board.h sim.cpp -o "$OUT/sim"
"$OUT/sim"

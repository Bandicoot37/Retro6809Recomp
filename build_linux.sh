#!/bin/sh
set -eu
cd "$(dirname "$0")"
g++ -std=c++17 -O2 -Wall -Wextra -Wpedantic -Werror recomp.cpp -o Retro6809Recomp
./Retro6809Recomp --selftest

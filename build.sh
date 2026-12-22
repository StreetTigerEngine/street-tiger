#!/usr/bin/env bash
set -euo pipefail
cd -- "$(dirname -- "${BASH_SOURCE[0]}")"
mkdir -p build
case "${1:-linux-x64}" in
 linux-x64) cxx=${CXX:-g++}; target=(-march=x86-64); out=Street_Tiger_3_0_Linux_x64 ;;
 linux-avx2) cxx=${CXX:-g++}; target=(-march=x86-64-v3); out=Street_Tiger_3_0_Linux_AVX2 ;;
 windows-x64) cxx=${CXX:-x86_64-w64-mingw32-g++-posix}; target=(-march=x86-64); out=Street_Tiger_3_0_x64.exe ;;
 windows-popcnt) cxx=${CXX:-x86_64-w64-mingw32-g++-posix}; target=(-march=x86-64 -mpopcnt); out=Street_Tiger_3_0_POPCNT.exe ;;
 windows-avx2) cxx=${CXX:-x86_64-w64-mingw32-g++-posix}; target=(-march=x86-64-v3); out=Street_Tiger_3_0_AVX2.exe ;;
 *) echo "Unknown build target" >&2; exit 2 ;;
esac
# Default Linux rebuild is dynamic; STATIC=1 reproduces the recorded Linux flags.
link=(); if [[ "$out" == *.exe || ${STATIC:-0} == 1 ]]; then link=(-static); fi
"$cxx" -O3 -std=c++17 -flto -pthread "${target[@]}" "${link[@]}" -o "build/$out" src/street_tiger_3_0.cpp

#!/usr/bin/env bash
# Build helper; no publication or source changes.
set -euo pipefail
cd -- "$(dirname -- "$0")"
sha256sum -c SOURCE-SHA256SUMS.txt
mkdir -p bin logs
CXX=${CXX:-g++}
MINGW_CXX=${MINGW_CXX:-x86_64-w64-mingw32-g++-posix}
flags=(-O3 -std=c++17 -pthread)
case "${1:-all}" in
  all|linux|windows) target=${1:-all} ;;
  *) echo 'Usage: bash build.sh [all|linux|windows]' >&2; exit 2 ;;
esac
if [[ $target != windows ]]; then
  "$CXX" "${flags[@]}" -march=x86-64 src/street_tiger_2_0.cpp -o bin/street_tiger_2_0_linux_x64
  "$CXX" "${flags[@]}" -march=x86-64-v3 src/street_tiger_2_0.cpp -o bin/street_tiger_2_0_linux_avx2
fi
if [[ $target != linux ]]; then
  if ! command -v "$MINGW_CXX" >/dev/null; then
    echo "Missing MinGW-w64 compiler: $MINGW_CXX. Windows executables not built." >&2
    exit 1
  fi
  "$MINGW_CXX" "${flags[@]}" -march=x86-64 -static src/street_tiger_2_0.cpp -o bin/Street_Tiger_2_0_Windows_x64.exe
  "$MINGW_CXX" "${flags[@]}" -march=x86-64 -mpopcnt -static src/street_tiger_2_0.cpp -o bin/Street_Tiger_2_0_Windows_POPCNT.exe
  "$MINGW_CXX" "${flags[@]}" -march=x86-64-v3 -static src/street_tiger_2_0.cpp -o bin/Street_Tiger_2_0_Windows_AVX2.exe
fi
sha256sum -c SOURCE-SHA256SUMS.txt
file bin/*

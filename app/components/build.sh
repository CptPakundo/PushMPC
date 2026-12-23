#!/bin/sh
# Builds the component engine's program for this system (main.cpp): build.sh <out>. CXX and CXXFLAGS as given. It must run on older
# systems than the one that builds it: Linux with its C++ library inside, macOS 11 and newer for both processors.
set -eu
here=$(dirname "$0")
if [ "$(uname -s)" = Darwin ]; then set -- "$1" -mmacosx-version-min=11.0 -arch arm64 -arch x86_64; else set -- "$1" -static-libstdc++ -static-libgcc -pthread -ldl; fi
out=$1; shift
# shellcheck disable=SC2086
"${CXX:-c++}" -std=c++20 -O2 ${CXXFLAGS:-} "$@" -o "$out" "$here/main.cpp"

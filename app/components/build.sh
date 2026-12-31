#!/bin/sh
# Builds the component engine's program for this system (main.cpp): build.sh <out>. CXX and CXXFLAGS as given. It must run on older
# systems than the one that builds it: Linux with its C++ library inside, macOS 11 and newer for both processors
# (PushMPC is for Apple's chips there, but this program also takes an older set-up off an Intel Mac: setup.sh uninstall).
set -eu
here=$(dirname "$0")
if [ "$(uname -s)" = Darwin ]; then set -- "$1" -mmacosx-version-min=11.0 -arch arm64 -arch x86_64; else set -- "$1" -static-libstdc++ -static-libgcc -pthread -ldl; fi
out=$1; shift
# shellcheck disable=SC2086
"${CXX:-c++}" -std=c++20 -O2 ${CXXFLAGS:-} "$@" -o "$out" "$here/main.cpp"
if [ "$(uname -s)" = Darwin ]; then lipo "$out" -verify_arch arm64 x86_64 || { echo "$out: not for both processors ($(lipo -archs "$out"))" >&2; exit 1; }; fi

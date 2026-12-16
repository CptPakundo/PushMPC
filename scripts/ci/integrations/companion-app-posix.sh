# The settings app on Linux (under Xvfb) and macOS, as the packages carry it (release.yml job app) and as integrations.yml tests it:
# built, checked and started hidden (tests/app_host_posix.sh). Runs from the repository root; leaves <RUNNER_TEMP>/app/bin.
# Linux: on Ubuntu 22.04, so that it loads wherever the rest of the archive does (glibc 2.35, WebKitGTK 4.1), with a C++20 library of its own.
set -eu
ver=$(sed -n 's/.*PUSHMPC_VERSION_STR "\([^"]*\)".*/\1/p' routes/dshow/src/version.h)
if [ "$(uname -s)" = Linux ]; then
    sudo add-apt-repository -y ppa:ubuntu-toolchain-r/test >/dev/null
    sudo apt-get update -qq; sudo apt-get install -y -qq g++-13 libgtk-3-dev libwebkit2gtk-4.1-dev xvfb dbus-x11 imagemagick
    sudo locale-gen de_DE.UTF-8
    cmake -S app/host -B "$RUNNER_TEMP/app" -DCMAKE_CXX_COMPILER=g++-13 -DCMAKE_EXE_LINKER_FLAGS='-static-libstdc++ -static-libgcc'
    set -- xvfb-run -a dbus-run-session --
else
    cmake -S app/host -B "$RUNNER_TEMP/app" "-DPM_APP_VERSION=$ver" -DCMAKE_OSX_DEPLOYMENT_TARGET=13.3 '-DCMAKE_OSX_ARCHITECTURES=arm64;x86_64'
    set -- env
fi
cmake --build "$RUNNER_TEMP/app" --parallel
ls -la "$RUNNER_TEMP/app/bin"
for b in "$RUNNER_TEMP/app/bin"/*.app; do if [ -d "$b" ]; then codesign --verify --strict --verbose=2 "$b"; plutil -lint "$b/Contents/Info.plist"; fi; done
env "$@" sh tests/app_host_posix.sh "$RUNNER_TEMP/app/bin"

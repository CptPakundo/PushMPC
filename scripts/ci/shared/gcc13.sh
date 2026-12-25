# gcc13.sh <folder>: prints a C++ compiler of GCC 13 for a job on Ubuntu 22.04, and says everything else on stderr. Ubuntu 22.04 itself ends at 12, and the
# library the app is written with (std::format) begins with 13. First the packages of Ubuntu's toolchain team; when their server gives none or stands still (a 503
# ended the job before a line was compiled), GNU's own source, one fixed file (scripts/toolchain-pin.json gcc13: address, sum), built into <folder>, about 20
# minutes. GCC_FROM_SOURCE=true takes the second way at once (integrations.yml, by hand: that it still works)
set -eu
to=$1 team=ppa:ubuntu-toolchain-r/test apt=$(dirname "$0")/apt.sh
{
    if [ "${GCC_FROM_SOURCE:-}" != true ]; then
        sudo timeout -k 5 90 add-apt-repository -y $team > /dev/null || :   # the install says whether it was needed
        if sh "$apt" --recommends --or-fail g++-13 && command -v g++-13; then cxx=g++-13; else
            echo "::warning title=Compiler::no g++-13 from $team: GCC 13 is built from GNU's source"
            sudo rm -f /etc/apt/sources.list.d/*toolchain-r*
        fi
    fi
    if [ -z "${cxx:-}" ]; then
        pin() { python3 -c "import json, sys; print(json.load(open('scripts/toolchain-pin.json'))['tools']['gcc13']['source'][sys.argv[1]])" "$1"; }
        url=$(pin url) sum=$(pin sha256)
        sh "$apt" libgmp-dev libmpfr-dev libmpc-dev
        mkdir -p "$to/src" "$to/build"
        curl -fsSL --connect-timeout 20 --max-time 300 --retry 4 --retry-delay 15 --retry-connrefused -o "$to/gcc.tar.xz" "$url"
        echo "$sum  $to/gcc.tar.xz" | sha256sum -c -
        tar -xf "$to/gcc.tar.xz" -C "$to/src" --strip-components=1
        # what Ubuntu's compiler gives every program and GNU's does not: position independent (its own static libraries too), the stack protector ...
        (cd "$to/build" && ../src/configure --prefix="$to/gcc" --enable-languages=c++ --enable-default-pie --enable-default-ssp --disable-bootstrap --disable-multilib --disable-libsanitizer --disable-nls CFLAGS=-O2 CXXFLAGS=-O2 &&
            make -j"$(nproc)" && make install) > "$to/build.log" 2>&1 || { tail -n 60 "$to/build.log"; exit 1; }
        # ... and, for which GCC has no switch at its build, checked string and memory calls, the stack in pages, every address bound at the start and read-only then
        cxx=$to/g++ cf=; [ "$(uname -m)" != x86_64 ] || cf=-fcf-protection
        printf '#!/bin/sh\nexec "%s" -D_FORTIFY_SOURCE=2 -fstack-clash-protection %s -Wl,-z,relro,-z,now,--as-needed "$@"\n' "$to/gcc/bin/g++" "$cf" > "$cxx"; chmod +x "$cxx"
        "$cxx" --version
    fi
} >&2
echo "$cxx"

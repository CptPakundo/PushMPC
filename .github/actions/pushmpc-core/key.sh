#!/bin/sh
# key.sh <repository checkout> <nvof: true|false>: the cache key of the core build's output (core-out): a hash of the
# git objects of everything the core build compiles or reads. Tests, tools and other workflows are left out on purpose
# (they do not change core-out). One formula for both places that look the key up (core.yml's core-cache and its
# single-job mode). A new input of the core build goes into this list; a path that
# does not exist yet (line 2: the final folders, filled file by file during the rebuild) adds nothing.
set -eu
r=$1
h=$(git -C "$r" ls-tree -r HEAD -- \
      filter logic base schema platform pushmpc updater patches cmake \
      routes/dshow routes/vapoursynth/src engine engines \
      routes/vapoursynth/CMakeLists.txt routes/vapoursynth/src engines routes/vapoursynth/stub routes/vapoursynth/third_party \
      integrations/mpv/content-helper \
      pmml/CMakeLists.txt pmml/pmml.cmake pmml/include pmml/src pmml/third_party pmml/tools pmml/scripts/fetch_runtime.py \
      scripts/engine-pin.json scripts/engine-tree.ps1 scripts/engine-sdks.ps1 scripts/build-pushmpc.cmd scripts/cmake-configure.cmd scripts/build-env.cmd scripts/ml-runtime-pin.json scripts/dlssg-port-pin.json scripts/runtime-pins.json \
      .github/workflows/core.yml .github/actions/pushmpc-core .github/actions/toolchain scripts/toolchain-pin.json schema/parts.js \
    | sha256sum | cut -c1-40)
echo "pushmpc-core-out-v3-nvof$2-$h"

set -eu
mkdir -p routes/vapoursynth/third_party/vapoursynth
cp /usr/include/vapoursynth/VapourSynth4.h /usr/include/vapoursynth/VSHelper4.h routes/vapoursynth/third_party/vapoursynth/
# the ml backend (pmml): ONNX Runtime's headers by their pin; pmml's graphs for the tarball
python -I pmml/scripts/fetch_runtime.py --pin scripts/ml-runtime-pin.json --platform linux-x64 --out /tmp/pmml-rt --cache /tmp/pmml-dl --flavors core --headers >/dev/null
# Arch's Python is newer than the wheels a release makes them with: python-pins.txt has a line for it (the graphs are plain opset-16 ONNX)
python -m venv /tmp/g && /tmp/g/bin/python -m pip install --disable-pip-version-check -q -c scripts/ci/shared/python-pins.txt onnx numpy
/tmp/g/bin/python -I pmml/scripts/make_graphs.py --out /tmp/pmml-graphs >/dev/null
# ncnn (Vulkan) from its pinned full source, static and PIC, as release.yml builds it: the ml backend's ncnn path
[ -d /tmp/ncnn/lib/cmake/ncnn ] || sh scripts/build-ncnn-static.sh /tmp/ncnn /tmp/ncnn-dl
cmake -S routes/vapoursynth -B build -DCMAKE_BUILD_TYPE=Release -DPMML_ORT_INCLUDE=/tmp/pmml-rt/ort/core/include -DPMML_NCNN_DIR=/tmp/ncnn >/dev/null
cmake --build build --target pushmpc_vs --parallel >/dev/null
# capture mode, as release.yml builds it (the shipped tarball has capture/; release.yml fails without it)
cmake -S routes/vapoursynth -B build-capture -DCMAKE_BUILD_TYPE=Release -DPMVS_FETCH_GPU_DEPS=ON >/dev/null
cmake --build build-capture --target pushmpc_capture --parallel >/dev/null
export PUSHMPC_CAPTURE_BIN=$PWD/build-capture/pushmpc-capture
git config --global --add safe.directory "$PWD"
[ -f /tmp/mpvnative-art/hook/pushmpc_hook.so ] && export PUSHMPC_MPVNATIVE_DIR=/tmp/mpvnative-art/hook && echo "native hook: $(ls /tmp/mpvnative-art/hook | tr '\n' ' ')"
[ -f /tmp/kodi-art/install.sh ] && export PUSHMPC_KODI_DIR=/tmp/kodi-art && echo "Kodi add-on: $(ls /tmp/kodi-art | tr '\n' ' ')"
# Plex (Flathub) as release.yml packs it: the preload and the self-test host next to the hook's builds
if [ -n "${PUSHMPC_MPVNATIVE_DIR:-}" ]; then
  mkdir -p /tmp/plexlin
  cc -shared -fPIC -O2 -Wall routes/mpv/hook/pushmpc_preload.c -o /tmp/plexlin/pushmpc_preload.so -ldl -lpthread
  cc -O2 -Wall routes/mpv/hook/libmpv_host.c -o /tmp/plexlin/pushmpc-plex-selftest -ldl
  export PUSHMPC_PLEX_DIR=/tmp/plexlin
fi
PUSHMPC_PMML_GRAPHS=/tmp/pmml-graphs sh packaging/linux/make-tarball.sh routes/vapoursynth/bin/pushmpc_vs.so dist x86_64 "$(cat packaging/version.txt)"
if [ -n "${PUSHMPC_PLEX_DIR:-}" ]; then tar -tzvf dist/pushmpc-linux-x86_64-*.tar.gz | grep '/plex/'; tar -tzf dist/pushmpc-linux-x86_64-*.tar.gz | grep -q '/plex/pushmpc-plex-linux.sh$'; fi
tar -tzf dist/pushmpc-linux-x86_64-*.tar.gz | grep -E '/setup.sh$|/pmml/' | head
tar -tzf dist/pushmpc-linux-x86_64-*.tar.gz | grep -q '/pmml/graphs/synth-yuv-f32.onnx$'
tar -tzf dist/pushmpc-linux-x86_64-*.tar.gz | grep -q '/capture/pushmpc-capture$'

R=$(cygpath -u "$RUNNER_TEMP")
d=$R/PushMPC-mpv-windows-arm64; rm -rf "$d"; mkdir -p "$d"
cp $R/pm-prefix/bin/mpv.exe $R/pm-prefix/bin/mpv.com $R/pm-prefix/bin/ffmpeg.exe $R/pm-prefix/bin/ffprobe.exe $R/pm-prefix/bin/*.dll "$d/"
# every DLL they import from /clangarm64/bin, recursively (from the PE import tables: no loader run needed)
todo=("$d"/*.exe "$d"/*.dll)
while [ ${#todo[@]} -gt 0 ]; do
  f=${todo[0]}; todo=("${todo[@]:1}")
  for n in $(llvm-objdump -p "$f" 2>/dev/null | awk '/DLL Name:/ {print $3}'); do
    # never a Windows system DLL (MSYS2's Mesa has an opengl32.dll that would replace the system OpenGL; run
    # 45829558170 shipped it with libgallium_wgl / libLLVM); the Vulkan loader is ours either way
    if [ -f "/clangarm64/bin/$n" ] && [ ! -f "$d/$n" ] && { [ ! -f "/c/Windows/System32/$n" ] || [ "$n" = vulkan-1.dll ]; }; then cp "/clangarm64/bin/$n" "$d/"; todo+=("$d/$n"); fi
  done
done
cp build-engine/out/pushmpc_engine.dll "$d/"
# the script that adds the filter and fixes interlaced / telecined input in front of it (pushmpc-native.ps1)
cp routes/mpv/mpv/pushmpc-{native,status}.lua "$d/"
# PushFlow through pmml: pmml_cli (Setup measures this PC's candidates with it) and pmml's graphs; ONNX Runtime and
# the QNN EP come from Setup (pinned, fetched on the user's PC), the PushFlow models from the runtime
cp build-engine/pmml/Release/pmml_cli.exe "$d/"
mkdir -p "$d/pmml-graphs" && cp $R/pmml/graphs/*.onnx "$d/pmml-graphs/"
# O4: the int8 networks that passed their accuracy gate, with their reports (pmml uses one only when "pass": true)
if ls $R/pmml-qdq/pushflow-*-qdq.json >/dev/null 2>&1; then mkdir -p "$d/pmml-qdq" && cp $R/pmml-qdq/pushflow-*-qdq.* $R/pmml-qdq/SHA256SUMS $R/pmml-qdq/NOTICE.txt $R/pmml-qdq/RIFE_LICENSE.txt "$d/pmml-qdq/" && ls -la "$d/pmml-qdq"; else echo "::warning title=O4::no pmml-qdq artifact: the ARM64 mpv has no int8 network (the fp16 NPU path stays)"; fi
cp routes/mpv/ci/SOURCES.txt LICENSE THIRD-PARTY-NOTICES.txt "$d/"
ls "$d" | tr '\n' ' '; echo; du -sh "$d"

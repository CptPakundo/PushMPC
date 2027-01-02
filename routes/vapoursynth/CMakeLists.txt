# pushmpc_vs: the VapourSynth plugin pushmpc.Enhance with its backends, the stub pushcore.dll
# for tests and CI, and the tests:
#   portable_test  every OS: backend selection, the CPU budget, settings.ini and folders, the portable engine on
#                  synthetic frames (no VapourSynth, no GPU);
#   sched_test     Windows: scheduling, rates, reuse, bandwidth, Auto glue;
#   core_test      Windows: the D3D11 host and the pipeline against the stub on WARP.
# Backends: nvidia (pushcore, Windows only), apple (VideoToolbox, macOS; ../../engines/apple) and portable (PushFPS's portable core, third_party/pushfps-portable, GPL-3)
# are compiled in; rife is a script preset in pushmpc.vpy. The plugin needs VapourSynth's SDK headers (VapourSynth4.h,
# VSHelper4.h, LGPL) in third_party/vapoursynth; without them only the stub and the tests are built.
# The same tree builds with MSVC on Windows, gcc / clang on Linux and clang on macOS:
#   cmake -S routes/vapoursynth -B routes/vapoursynth/build -DCMAKE_BUILD_TYPE=Release && cmake --build routes/vapoursynth/build && python3 scripts/run-tests.py --in routes/vapoursynth/build unit
cmake_minimum_required(VERSION 3.21)
# macOS: 13.3 for std::format's floating point (to_chars), like Homebrew's vapoursynth; ignored elsewhere
set(CMAKE_OSX_DEPLOYMENT_TARGET "13.3" CACHE STRING "minimum macOS")
project(PushMpcVsPlugin C CXX)
include("${CMAKE_CURRENT_LIST_DIR}/../../cmake/msvc-loop-guard.cmake")   # MSVC loop optimiser bug guard (/d2NoLUR)
include("${CMAKE_CURRENT_LIST_DIR}/../../cmake/build-stamp.cmake")   # pm_read, the build stamp (Windows: RC)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release)
endif()
set(CMAKE_POSITION_INDEPENDENT_CODE ON)        # the portable library goes into a shared plugin on Linux / macOS

set(PUSHMPC_CORE_INCLUDE "${CMAKE_SOURCE_DIR}/../../engine/include" CACHE PATH "pushcore ABI headers")
set(PUSHMPC_FILTER_SRC "${CMAKE_SOURCE_DIR}/../dshow/src" CACHE PATH "the filter's settings (PushMpcSettings.h, header-only)")
set(VAPOURSYNTH_SDK "${CMAKE_SOURCE_DIR}/third_party/vapoursynth" CACHE PATH "VapourSynth4.h and VSHelper4.h")
set(PMVS_BIN "${CMAKE_SOURCE_DIR}/bin" CACHE PATH "the plugin's and the stub core's output folder")
set(PFP "${CMAKE_SOURCE_DIR}/third_party/pushfps-portable")
find_package(Threads REQUIRED)

if(MSVC)
  set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded")   # /MT like pushcore.dll
  add_compile_definitions(UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
  add_compile_options(/W3 /EHsc /O2 /Z7 /utf-8)
  add_link_options(/DEBUG /OPT:REF /PDBALTPATH:%_PDB%)   # only the PDB file name in the binaries
else()
  add_compile_options(-O2 -Wall -Wextra -Wno-unused-parameter)
endif()

# PushFPS's portable core (motion estimation, interpolation reference), GPL-3, copied unmodified
include("${CMAKE_CURRENT_LIST_DIR}/../../cmake/pm_data_root.cmake")   # pm_data_root.h's Windows bodies, linked by every target here
add_library(pushfps_portable STATIC "${PFP}/src/Motion.cpp" "${PFP}/src/Interpolate.cpp")
target_include_directories(pushfps_portable PUBLIC "${PFP}/include")
target_link_libraries(pushfps_portable PUBLIC Threads::Threads)
# the plugin's portable engine (planar YUV interpolation, scene cuts, the CPU budget's calibration)
add_library(pmvs_portable STATIC ../../engines/portable/portable_engine.cpp)
pm_folder_sources(pmvs_portable engines/portable/*.cpp)
target_include_directories(pmvs_portable PUBLIC ../../engines/portable src)
target_link_libraries(pmvs_portable PUBLIC pushfps_portable ${CMAKE_DL_LIBS})   # platform/display/vrr_active.h dlopens (glibc < 2.34 keeps it in libdl)

# pmml (../../pmml): the image model, PushFlow in the plugin, the HUD harness and capture mode
include("${CMAKE_CURRENT_LIST_DIR}/../../pmml/pmml.cmake")
pm_pmml(TOOLS)
add_executable(portable_test tests/portable_test.cpp ../../tests/unit/portable_grain_test.cpp ../../tests/unit/portable_threads_test.cpp)
set_target_properties(portable_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}" RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_BINARY_DIR}")
target_link_libraries(portable_test PRIVATE pmvs_portable)
pm_no_image_model(portable_test)   # its rows read rates and settings
target_include_directories(portable_test PRIVATE ../../engines/gpu "${PUSHMPC_CORE_INCLUDE}")   # cadence.h (pure C++); content_detect.h (CombMeter)
# vs_content.h (ContentDetect on the VS routes): needs the VapourSynth SDK header and pushmpc/content_detect.h; the test skips it without them
if(EXISTS "${VAPOURSYNTH_SDK}/VapourSynth4.h")
  target_include_directories(portable_test PRIVATE "${VAPOURSYNTH_SDK}" "${PUSHMPC_CORE_INCLUDE}")
endif()
# the artifact meter (pushmpc/artifact_meter.h, header-only): synthetic blocky, banded, ringing, blurred and clean frames
add_executable(artifact_meter_test ../../tests/unit/artifact_meter_test.cpp ../../tests/contract/logic_test.cpp)   # + the one test runner
set_target_properties(artifact_meter_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}" RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_BINARY_DIR}")
target_include_directories(artifact_meter_test PRIVATE "${PUSHMPC_CORE_INCLUDE}")

# ---- the portable GPU engine (../../engines/gpu): Vulkan 1.2 compute, the Vulkan library loaded at run time through volk.
# Needs Vulkan-Headers and volk (PMVS_VULKAN_HEADERS_DIR / PMVS_VOLK_DIR, or -DPMVS_FETCH_GPU_DEPS=ON to fetch the
# commits ../../engines/gpu/gpu-pins.json pins). Shaders: the checked-in SPIR-V (../../engines/gpu/spv), or made anew with
# -DPMVS_GLSLANG=<glslangValidator>. Without the headers the plugin is built with the CPU engine only.
option(PMVS_GPU "build the portable GPU engine (Vulkan) when its headers are available" ON)
option(PMVS_FETCH_GPU_DEPS "download the pinned Vulkan-Headers and volk at configure time" OFF)
set(PMVS_VULKAN_HEADERS_DIR "" CACHE PATH "a Vulkan-Headers checkout (holds include/vulkan/vulkan_core.h)")
set(PMVS_VOLK_DIR "" CACHE PATH "a volk checkout (holds volk.c, volk.h)")
set(PMVS_GLSLANG "" CACHE FILEPATH "glslangValidator: compile the shaders at build time")
set(PMVS_GPU_ON OFF)
if(PMVS_GPU)
  pm_read(_pins "${CMAKE_SOURCE_DIR}/../../engines/gpu/gpu-pins.json")
  if(PMVS_FETCH_GPU_DEPS AND (NOT PMVS_VULKAN_HEADERS_DIR OR NOT PMVS_VOLK_DIR))
    include(FetchContent)
    string(JSON _vh_url GET "${_pins}" vulkanHeaders url)
    string(JSON _volk_url GET "${_pins}" volk url)
    string(JSON _vh_sha GET "${_pins}" vulkanHeaders sha256)
    string(JSON _volk_sha GET "${_pins}" volk sha256)
    FetchContent_Declare(pm_vulkan_headers URL "${_vh_url}" URL_HASH SHA256=${_vh_sha} DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
    FetchContent_Declare(pm_volk URL "${_volk_url}" URL_HASH SHA256=${_volk_sha} DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
    FetchContent_GetProperties(pm_vulkan_headers)
    if(NOT pm_vulkan_headers_POPULATED)
      FetchContent_Populate(pm_vulkan_headers)
    endif()
    FetchContent_GetProperties(pm_volk)
    if(NOT pm_volk_POPULATED)
      FetchContent_Populate(pm_volk)
    endif()
    set(PMVS_VULKAN_HEADERS_DIR "${pm_vulkan_headers_SOURCE_DIR}" CACHE PATH "" FORCE)
    set(PMVS_VOLK_DIR "${pm_volk_SOURCE_DIR}" CACHE PATH "" FORCE)
  endif()
  if(EXISTS "${PMVS_VULKAN_HEADERS_DIR}/include/vulkan/vulkan_core.h" AND EXISTS "${PMVS_VOLK_DIR}/volk.c")
    set(PMVS_GPU_ON ON)
  else()
    message(STATUS "portable GPU engine: Vulkan-Headers / volk not found (PMVS_VULKAN_HEADERS_DIR, PMVS_VOLK_DIR or -DPMVS_FETCH_GPU_DEPS=ON): CPU engine only")
  endif()
endif()
if(PMVS_GPU_ON)
  set(_shaders pyr0 pyrdown dedup me mefinal mad fbcheck interp nis easu rcas pack ofconv blur tap hudupdate hudweight hudcompose)
  set(_spv_dir "${CMAKE_SOURCE_DIR}/../../engines/gpu/spv")
  if(PMVS_GLSLANG)
    set(_spv_dir "${CMAKE_BINARY_DIR}/spv")
    file(MAKE_DIRECTORY "${_spv_dir}")
    configure_file("${CMAKE_SOURCE_DIR}/../../engines/gpu/spv/spv_all.h" "${_spv_dir}/spv_all.h" COPYONLY)
    set(_spv_out)
    foreach(s ${_shaders})
      add_custom_command(OUTPUT "${_spv_dir}/${s}.h"
        COMMAND "${PMVS_GLSLANG}" -V --target-env vulkan1.2 -I${CMAKE_SOURCE_DIR}/third_party/nis -I${CMAKE_SOURCE_DIR}/third_party/fidelityfx-fsr1
                --vn kSpv_${s} -o "${_spv_dir}/${s}.h" "${s}.comp"
        WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}/../../engines/gpu/shaders"
        DEPENDS "${CMAKE_SOURCE_DIR}/../../engines/gpu/shaders/${s}.comp" "${CMAKE_SOURCE_DIR}/../../engines/gpu/shaders/common.glsl"
                "${CMAKE_SOURCE_DIR}/../../engines/gpu/shaders/hud.glsl" "${CMAKE_SOURCE_DIR}/../../logic/picture/area_weight.hlsli"
        COMMENT "glslang: ${s}.comp" VERBATIM)
      list(APPEND _spv_out "${_spv_dir}/${s}.h")
    endforeach()
    # grain removal and the steps over a finished picture: from hlsl, one header
    file(GLOB _hlsl CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/../../engine/shaders/grain_*.hlsl*" "${CMAKE_SOURCE_DIR}/../../engine/shaders/sdr_*.hlsl*"
         "${CMAKE_SOURCE_DIR}/../../engine/shaders/seen_*.hlsl*" "${CMAKE_SOURCE_DIR}/../../engine/shaders/colour_vision.hlsli" "${CMAKE_SOURCE_DIR}/../../engine/shaders/film_yuv.hlsli" "${CMAKE_SOURCE_DIR}/../../engine/shaders/light.hlsli")
    add_custom_command(OUTPUT "${_spv_dir}/hlsl_spv.h"
      COMMAND ${CMAKE_COMMAND} "-DGLSLANG=${PMVS_GLSLANG}" "-DOUT=${_spv_dir}/hlsl_spv.h" -P "${CMAKE_SOURCE_DIR}/../../engines/gpu/hlsl_spv.cmake"
      DEPENDS "${CMAKE_SOURCE_DIR}/../../engines/gpu/hlsl_spv.cmake" "${CMAKE_SOURCE_DIR}/../../logic/picture/grain_shaders.inc" "${CMAKE_SOURCE_DIR}/../../logic/picture/grain_math.h" "${CMAKE_SOURCE_DIR}/../../logic/picture/grain_lay.h" ${_hlsl}
      COMMENT "glslang: hlsl_spv.h" VERBATIM)
    add_custom_target(pmvs_spv DEPENDS ${_spv_out} "${_spv_dir}/hlsl_spv.h")
  endif()
  add_library(pmvs_gpu STATIC ../../engines/gpu/vk_context.cpp ../../engines/gpu/gpu_engine.cpp ../../engines/gpu/subtitle_hold.cpp "${PFP}/src/CrosshairHold.cpp" "${PMVS_VOLK_DIR}/volk.c")
  pm_folder_sources(pmvs_gpu engines/gpu/*.cpp)
  if(TARGET pmvs_spv)
    add_dependencies(pmvs_gpu pmvs_spv)
  endif()
  target_include_directories(pmvs_gpu PUBLIC ../../engines/gpu "${PMVS_VULKAN_HEADERS_DIR}/include" "${PMVS_VOLK_DIR}" third_party/nis PRIVATE "${_spv_dir}")
  target_compile_definitions(pmvs_gpu PUBLIC PMVS_GPU VK_NO_PROTOTYPES)
  target_link_libraries(pmvs_gpu PUBLIC pmvs_portable ${CMAKE_DL_LIBS})

  # gpu_test: the GPU engine against the CPU reference on synthetic clips (skips with exit 0 when there is no Vulkan
  # device, unless --require); gpu_bench: the quality and speed benchmark on Y4M clips (CI and a real GPU)
  add_executable(gpu_test ../../tests/e2e/vs_gpu_test.cpp ../../tests/e2e/vs_gpu_grain_test.cpp ../../tests/e2e/vs_gpu_out_test.cpp ../../tests/contract/logic_test.cpp)   # + the one test runner
  target_include_directories(gpu_test PRIVATE "${CMAKE_SOURCE_DIR}/../../pmml/include" "${PUSHMPC_CORE_INCLUDE}")   # MlBackend on a stand-in (header-only)
  if(WIN32)   # module hdr holds the engine's curve against the core's own stage, on the processor
    include("${CMAKE_SOURCE_DIR}/../../engine/shaders/d3d11.cmake")
    pm_d3d11_shaders(gpu_test sdr_curve)
    target_link_libraries(gpu_test PRIVATE d3d11)
  endif()
  add_executable(gpu_bench tests/gpu_bench.cpp)
  # gpu_hud_harness: HUD Lock's fidelity harness on this engine (pushmpc/hud_scene.h's scenes, tests/hud-lock-score.py)
  add_executable(gpu_hud_harness tests/gpu_hud_harness.cpp)
  foreach(t gpu_test gpu_bench gpu_hud_harness)
    set_target_properties(${t} PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}" RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_BINARY_DIR}")
    target_link_libraries(${t} PRIVATE pmvs_gpu)
    target_include_directories(${t} PRIVATE src)
  endforeach()
endif()

# the VideoToolbox backend (../../engines/apple): its Apple-free parts are tested on every OS; the engine itself is
# Objective-C++ and macOS only (PUSHMPC_APPLE, on by default there)
add_executable(apple_test ../../tests/unit/apple_test.cpp ../../tests/contract/logic_test.cpp)   # + the one test runner
set_target_properties(apple_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}" RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_BINARY_DIR}")
target_include_directories(apple_test PRIVATE ../../engines/apple src)
# ArtCNN float reference on a raw picture (parity against onnxruntime and the generated fragment shaders in CI)
add_executable(artcnn_ref tests/artcnn_ref.cpp)
set_target_properties(artcnn_ref PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}" RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_BINARY_DIR}")
target_include_directories(artcnn_ref PRIVATE ../../engines/apple)
option(PUSHMPC_APPLE "VideoToolbox backend (macOS only)" ${APPLE})
if(APPLE AND PUSHMPC_APPLE)
  enable_language(OBJCXX)
  add_library(pmvs_apple STATIC ../../engines/apple/apple_engine.mm ../../engines/apple/apple_metal.mm ../../engines/apple/apple_buffers.mm)
  target_include_directories(pmvs_apple PUBLIC ../../engines/apple)
  target_compile_options(pmvs_apple PRIVATE -fobjc-arc)
  target_link_libraries(pmvs_apple PUBLIC "-framework Foundation" "-framework CoreFoundation" "-framework CoreVideo" "-framework CoreMedia" "-framework VideoToolbox" "-framework Metal")
  # pushmpc-apple: probe, the editing-grade model download (pushmpc-setup), benchmarks, the Metal parity checks
  # (ArtCNN against the float reference, the 10-bit recovery kernel against apple_nn.h); the bare-metal test pack runs it
  add_executable(pushmpc_apple tools/pushmpc_apple.mm)
  set_target_properties(pushmpc_apple PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}" OUTPUT_NAME pushmpc-apple)
  target_compile_options(pushmpc_apple PRIVATE -fobjc-arc)
  target_link_libraries(pushmpc_apple PRIVATE pmvs_apple)
  # the engine on this Mac: probe report, then synthetic clips through every chain it offers (CI: macos-15, macos-26)
  add_executable(apple_vt_test tests/apple_vt_test.cpp)
  set_target_properties(apple_vt_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
  target_link_libraries(apple_vt_test PRIVATE pmvs_apple)
  # pushmpc-iina.so: the IINA in-process bridge (an mpv C plugin that patches libmpv's libavfilter imports; see
  # src/iina_bridge.mm). Needs FFmpeg's and mpv's headers matching IINA's majors (CI: Homebrew ffmpeg / mpv); links
  # no FFmpeg or mpv itself (their symbols come from the host process).
  option(PUSHMPC_IINA_BRIDGE "IINA in-process bridge (pushmpc-iina.so)" OFF)
  if(PUSHMPC_IINA_BRIDGE)
    set(FFMPEG_INCLUDE "" CACHE PATH "FFmpeg include directory")
    set(MPV_INCLUDE "" CACHE PATH "mpv include directory (mpv/client.h)")
    # The bridge uses FFmpeg's structures, so it runs only in an app whose libavutil major is the one it was built for
    # (its guard says so otherwise). One build per FFmpeg major: pushmpc-iina.so from FFMPEG_INCLUDE (Homebrew's FFmpeg)
    # and, for every include folder in PUSHMPC_IINA_FFMPEG_INCLUDES (e.g. Homebrew's ffmpeg@7 / ffmpeg@8), one more;
    # each is also named by its libavutil major, pushmpc-iina-av<N>.so, which pushmpc-apps-mac.sh picks per app
    # (Stremio 5.1.26 bundles FFmpeg 7 = libavutil 59).
    set(PUSHMPC_IINA_FFMPEG_INCLUDES "" CACHE STRING "more FFmpeg include folders, one bridge each (pushmpc-iina-av<libavutil major>.so)")
    function(pmvs_avutil_major inc out)
      set(m "")
      foreach(h version_major.h version.h)
        if(NOT m AND EXISTS "${inc}/libavutil/${h}")
          file(STRINGS "${inc}/libavutil/${h}" l REGEX "^#define LIBAVUTIL_VERSION_MAJOR[ \t]+[0-9]+")
          if(l)
            string(REGEX REPLACE ".*LIBAVUTIL_VERSION_MAJOR[ \t]+([0-9]+).*" "\\1" m "${l}")
          endif()
        endif()
      endforeach()
      set(${out} "${m}" PARENT_SCOPE)
    endfunction()
    function(pmvs_iina_bridge tgt name inc)
      add_library(${tgt} MODULE src/iina_bridge.mm src/iina_film.cpp)
      set_target_properties(${tgt} PROPERTIES OUTPUT_NAME ${name} PREFIX "" SUFFIX ".so" LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
      target_include_directories(${tgt} PRIVATE ${inc} ${MPV_INCLUDE} ../../engines/apple ../../engines/portable src ${CMAKE_CURRENT_SOURCE_DIR}/../mpv/include
                                 "${PUSHMPC_CORE_INCLUDE}")   # pushmpc/content_detect.h (ContentDetect, with or without the image model)
      target_compile_options(${tgt} PRIVATE -fobjc-arc -fvisibility=hidden)
      pm_image_model(${tgt})   # CoreML / CPU
      target_link_libraries(${tgt} PRIVATE pmvs_apple $<IF:$<TARGET_EXISTS:pmvs_gpu>,pmvs_gpu,pmvs_portable> "-undefined dynamic_lookup")   # Vulkan (MoltenVK): film grain removal in front of the engines
    endfunction()
    pmvs_iina_bridge(pushmpc_iina pushmpc-iina "${FFMPEG_INCLUDE}")
    pmvs_avutil_major("${FFMPEG_INCLUDE}" _iina_main)
    if(_iina_main)   # the default build under its major's name too
      add_custom_command(TARGET pushmpc_iina POST_BUILD COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "$<TARGET_FILE:pushmpc_iina>" "${CMAKE_BINARY_DIR}/pushmpc-iina-av${_iina_main}.so" VERBATIM)
    endif()
    # each extra major is its own target (pushmpc_iina_av<N>), never a dependency of pushmpc_iina: a major that does not
    # build cannot take the default bridge down. pushmpc_iina_extras builds them all (CI: every listed major must build);
    # the formula builds them one by one and skips a failing one. Their majors: iina-bridge-majors.txt in the build folder.
    set(_iina_done "${_iina_main}")
    set(_iina_extra "")
    add_custom_target(pushmpc_iina_extras)
    foreach(inc IN LISTS PUSHMPC_IINA_FFMPEG_INCLUDES)
      pmvs_avutil_major("${inc}" m)
      if(NOT m)
        message(FATAL_ERROR "IINA bridge: no libavutil version in ${inc}")
      endif()
      if(m IN_LIST _iina_done)
        continue()
      endif()
      list(APPEND _iina_done ${m})
      list(APPEND _iina_extra ${m})
      pmvs_iina_bridge(pushmpc_iina_av${m} pushmpc-iina-av${m} "${inc}")
      add_dependencies(pushmpc_iina_extras pushmpc_iina_av${m})
    endforeach()
    string(REPLACE ";" "\n" _iina_lines "${_iina_extra}")
    file(WRITE "${CMAKE_BINARY_DIR}/iina-bridge-majors.txt" "${_iina_lines}\n")
    message(STATUS "IINA bridge: builds for libavutil ${_iina_done} (default ${_iina_main}; targets pushmpc_iina, pushmpc_iina_extras)")
  endif()
endif()
# IINA's film (src/iina_film.cpp) with stand-ins for what is the Mac's, wherever FFmpeg's libraries are at hand
if(NOT APPLE AND FFMPEG_ROOT)
  foreach(_h dlfcn.h CoreVideo/CoreVideo.h)
    file(WRITE "${CMAKE_BINARY_DIR}/apple_stand/${_h}" "#include \"${CMAKE_CURRENT_SOURCE_DIR}/../../tests/support/apple_stand.h\"\n")
  endforeach()
  add_executable(iina_film_test ../../tests/e2e/iina_film_test.cpp src/iina_film.cpp)
  target_include_directories(iina_film_test BEFORE PRIVATE "${CMAKE_BINARY_DIR}/apple_stand")
  target_include_directories(iina_film_test PRIVATE "${FFMPEG_ROOT}/include" ../../engines/apple ../mpv/include "${PUSHMPC_CORE_INCLUDE}")
  find_library(PMVS_FF_AVUTIL avutil PATHS "${FFMPEG_ROOT}/lib" NO_DEFAULT_PATH)
  target_link_libraries(iina_film_test PRIVATE pmvs_portable "${PMVS_FF_AVUTIL}")
  pm_no_image_model(iina_film_test)   # the film's pictures alone
  if(WIN32)
    target_link_libraries(iina_film_test PRIVATE advapi32)
    file(GLOB _ff_avutil "${FFMPEG_ROOT}/bin/avutil*.dll")
    add_custom_command(TARGET iina_film_test POST_BUILD COMMAND "${CMAKE_COMMAND}" -E copy_if_different ${_ff_avutil} "$<TARGET_FILE_DIR:iina_film_test>" VERBATIM)
  endif()
endif()
# the Linux NVIDIA backend and its tests (../../engines/nvidia-linux/nvl.cmake; option PMVS_NVIDIA_LINUX)
include(../../engines/nvidia-linux/nvl.cmake)

if(WIN32)
  # the stub pushcore.dll (same exports as the real one; CPU blend, runs on WARP)
  add_library(pushcore_stub SHARED stub/pushcore_stub.cpp)
  set_target_properties(pushcore_stub PROPERTIES OUTPUT_NAME pushcore RUNTIME_OUTPUT_DIRECTORY "${PMVS_BIN}/stub" RUNTIME_OUTPUT_DIRECTORY_RELEASE "${PMVS_BIN}/stub")
  target_include_directories(pushcore_stub PRIVATE "${PUSHMPC_CORE_INCLUDE}")
  target_link_libraries(pushcore_stub PRIVATE d3d11 dxgi)
  pushmpc_build_stamp(pushcore_stub)

  # unit tests of the scheduling and Auto glue
  add_executable(sched_test ../../tests/unit/vs_sched_test.cpp ../../tests/contract/logic_test.cpp)   # + the one test runner
  set_target_properties(sched_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}" RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_BINARY_DIR}")
  target_include_directories(sched_test PRIVATE src "${PUSHMPC_CORE_INCLUDE}" "${PUSHMPC_FILTER_SRC}")
  target_link_libraries(sched_test PRIVATE user32 advapi32 shell32 ole32)

  # the D3D11 host against the stub
  add_executable(core_test ../../tests/e2e/vs_core_test.cpp ../../tests/contract/logic_test.cpp src/corehost.cpp)   # + the one test runner
  set_target_properties(core_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}" RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_BINARY_DIR}")
  target_include_directories(core_test PRIVATE src "${PUSHMPC_CORE_INCLUDE}")
  target_link_libraries(core_test PRIVATE d3d11 dxgi d3dcompiler user32 advapi32 shell32 ole32)
endif()

if(EXISTS "${VAPOURSYNTH_SDK}/VapourSynth4.h")
  # Windows: pushmpc_vs.dll with both backends; Linux / macOS: pushmpc_vs.so / .dylib with the portable backend
  set(PMVS_SOURCES src/pushmpc_vs.cpp src/portable_vs.cpp src/engine_trial.cpp)
  if(WIN32)
    list(APPEND PMVS_SOURCES src/corehost.cpp)
  endif()
  # pmml (../../pmml): ContentDetect's image model on every VS route (vs_content.h), and the ml backend (PushFlow). Not that one
  # on Windows: there PushFlow is pushcore's
  if(WIN32)
    set(PMVS_ML_DEFAULT OFF)
  else()
    set(PMVS_ML_DEFAULT ON)
  endif()
  option(PMVS_ML "the ml backend: PushFlow through pmml" ${PMVS_ML_DEFAULT})
  if(PMVS_ML)
    list(APPEND PMVS_SOURCES src/ml_vs.cpp)
    set(PMVS_HAVE_PMML 1)
  else()
    set(PMVS_HAVE_PMML 0)
  endif()
  if(APPLE AND PUSHMPC_APPLE)
    list(APPEND PMVS_SOURCES src/apple_vs.cpp)
  endif()
  add_library(pushmpc_vs SHARED ${PMVS_SOURCES})
  pm_folder_sources(pushmpc_vs routes/vapoursynth/src/*.cpp EXCEPT corehost ml_vs apple_vs nvidia_linux_vs iina_film)
  pm_image_model(pushmpc_vs)
  target_compile_definitions(pushmpc_vs PRIVATE PMVS_HAVE_PMML=${PMVS_HAVE_PMML})
  target_include_directories(pushmpc_vs PRIVATE ../../engines/ml)
  set_target_properties(pushmpc_vs PROPERTIES PREFIX "" RUNTIME_OUTPUT_DIRECTORY "${PMVS_BIN}" RUNTIME_OUTPUT_DIRECTORY_RELEASE "${PMVS_BIN}"
                                              LIBRARY_OUTPUT_DIRECTORY "${PMVS_BIN}" LIBRARY_OUTPUT_DIRECTORY_RELEASE "${PMVS_BIN}")
  target_include_directories(pushmpc_vs PRIVATE src "${VAPOURSYNTH_SDK}" "${PUSHMPC_CORE_INCLUDE}")
  target_link_libraries(pushmpc_vs PRIVATE pmvs_portable)
  if(PMVS_NVIDIA_VFX)
    target_sources(pushmpc_vs PRIVATE src/nvidia_linux_vs.cpp)
    target_compile_definitions(pushmpc_vs PRIVATE PMVS_NVIDIA_VFX)
    target_link_libraries(pushmpc_vs PRIVATE pmvs_nvl)
  endif()
  if(PMVS_GPU_ON)
    target_link_libraries(pushmpc_vs PRIVATE pmvs_gpu)
    # macOS: pushmpc-vulkan-probe next to the plugin (../../engines/gpu/mac_vk_probe.h: MoltenVK's first instance in a process
    # of its own; Metal can abort the process inside vkCreateInstance on some GPUs)
    if(APPLE AND NOT TARGET pmvs_vk_probe)
      add_executable(pmvs_vk_probe ../../engines/gpu/mac_vk_probe.c)
      target_include_directories(pmvs_vk_probe PRIVATE "${PMVS_VULKAN_HEADERS_DIR}/include")
      target_link_libraries(pmvs_vk_probe PRIVATE ${CMAKE_DL_LIBS})
      set_target_properties(pmvs_vk_probe PROPERTIES OUTPUT_NAME pushmpc-vulkan-probe
        RUNTIME_OUTPUT_DIRECTORY "${PMVS_BIN}" RUNTIME_OUTPUT_DIRECTORY_RELEASE "${PMVS_BIN}")
      add_dependencies(pushmpc_vs pmvs_vk_probe)
    endif()
  endif()
  if(APPLE AND PUSHMPC_APPLE)
    target_link_libraries(pushmpc_vs PRIVATE pmvs_apple)
    target_compile_definitions(pushmpc_vs PRIVATE PUSHMPC_APPLE=1)
  endif()
  if(WIN32)
    target_include_directories(pushmpc_vs PRIVATE "${PUSHMPC_FILTER_SRC}")
    target_link_libraries(pushmpc_vs PRIVATE d3d11 dxgi d3dcompiler user32 advapi32 shell32 ole32)
  else()
    set_target_properties(pushmpc_vs PROPERTIES CXX_VISIBILITY_PRESET hidden)   # only VapourSynthPluginInit2 (VS_EXTERNAL_API)
  endif()
  # the test's copy of the plug-in (tests/e2e/vs_stands_test.py; nobody gets it): a call of an engine stands where the test says so, and NVIDIA's engine of Linux and Apple's are stand-ins behind their own hosts
  if(NOT APPLE AND NOT PMVS_NVIDIA_VFX)
    add_library(pushmpc_vs_stands SHARED src/pushmpc_vs.cpp src/nvidia_linux_vs.cpp src/apple_vs.cpp ../../tests/support/stands_switch.cpp ../../tests/support/hosts_stand.cpp)
    pm_folder_sources(pushmpc_vs_stands routes/vapoursynth/src/*.cpp EXCEPT corehost ml_vs iina_film)
    target_compile_definitions(pushmpc_vs_stands PRIVATE PMVS_HAVE_PMML=0 PMVS_NVIDIA_VFX PUSHMPC_APPLE=1)
    pm_no_image_model(pushmpc_vs_stands)
    set_target_properties(pushmpc_vs_stands PROPERTIES PREFIX "" RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}" RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_BINARY_DIR}" LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
    target_include_directories(pushmpc_vs_stands PRIVATE src ../../engines/ml ../../engines/apple ../../engines/nvidia-linux "${VAPOURSYNTH_SDK}" "${PUSHMPC_CORE_INCLUDE}" $<$<BOOL:${WIN32}>:${PUSHMPC_FILTER_SRC}>)
    target_link_libraries(pushmpc_vs_stands PRIVATE pmvs_portable $<$<TARGET_EXISTS:pmvs_gpu>:pmvs_gpu> $<$<BOOL:${WIN32}>:d3d11 dxgi d3dcompiler user32 advapi32 shell32 ole32>)
    if(NOT WIN32)
      set_target_properties(pushmpc_vs_stands PROPERTIES CXX_VISIBILITY_PRESET hidden)
    endif()
  endif()
  add_executable(seen_truth ../../tests/support/seen_truth.cpp)   # Colour vision assist against the truth, for a test in another language (tests/e2e/vs_seen_test.py)
  set_target_properties(seen_truth PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}" RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_BINARY_DIR}")
  # the harness that loads the plugin through the VapourSynth API (needs a VapourSynth runtime to run)
  if(WIN32)
    add_executable(vs_harness tests/vs_harness.cpp)
    set_target_properties(vs_harness PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}" RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_BINARY_DIR}")
    target_include_directories(vs_harness PRIVATE "${VAPOURSYNTH_SDK}")
    # VapourSynth itself, as Setup brings it (its pinned wheel), beside the tests: tests/e2e/vs_film_test.py plays a film through the plug-in in it
    option(PMVS_FETCH_VAPOURSYNTH "download the pinned VapourSynth at configure time, for vs_film_test" OFF)
    if(PMVS_FETCH_VAPOURSYNTH)
      pm_read(_vs "${CMAKE_SOURCE_DIR}/../../scripts/vapoursynth-pin.json")
      string(JSON _vs_url GET "${_vs}" vapoursynth runtime url)
      string(JSON _vs_sha GET "${_vs}" vapoursynth runtime sha256)
      include(FetchContent)
      FetchContent_Declare(pm_vapoursynth URL "${_vs_url}" URL_HASH SHA256=${_vs_sha} DOWNLOAD_NAME vapoursynth.zip DOWNLOAD_EXTRACT_TIMESTAMP TRUE SOURCE_DIR "${CMAKE_BINARY_DIR}/vapoursynth" SOURCE_SUBDIR none)
      FetchContent_MakeAvailable(pm_vapoursynth)
    endif()
  endif()
else()
  message(WARNING "VapourSynth SDK headers not found in ${VAPOURSYNTH_SDK}: pushmpc_vs and vs_harness are not built (see third_party/README.md)")
endif()

# HUD Lock on the CPU engines (../../engines/portable/hud_planes.h; the rule: engine/include/pushmpc/hud_lock.h):
#   hud_lock_test  every OS: the rule's golden hash on this compiler, the adapter's forms (planar, NV12, x420), the
#                  portable engine against the rule bit for bit, Auto, the release order (no VapourSynth, no GPU)
#   hud_harness    the fidelity runs (tests/hud-lock-run-engine.sh): the CPU engine; PushFlow (pmml);
#                  VideoToolbox on macOS
add_executable(hud_lock_test ../../tests/e2e/vs_hud_lock_test.cpp ../../tests/contract/logic_test.cpp)   # + the one test runner
set_target_properties(hud_lock_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}" RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_BINARY_DIR}")
target_link_libraries(hud_lock_test PRIVATE pmvs_portable)
target_include_directories(hud_lock_test PRIVATE src ../../engines/ml "${CMAKE_SOURCE_DIR}/../../pmml/include" "${PUSHMPC_CORE_INCLUDE}")   # MlBackend on a stand-in (header-only)
add_executable(hud_harness tools/hud_harness.cpp)
set_target_properties(hud_harness PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}" RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_BINARY_DIR}")
target_link_libraries(hud_harness PRIVATE pmvs_portable)
target_include_directories(hud_harness PRIVATE src "${PUSHMPC_CORE_INCLUDE}")
target_include_directories(hud_harness PRIVATE ../../engines/ml)
target_link_libraries(hud_harness PRIVATE pmml)
if(APPLE AND PUSHMPC_APPLE)
  target_compile_definitions(hud_harness PRIVATE HUD_HARNESS_APPLE=1)
  target_link_libraries(hud_harness PRIVATE pmvs_apple)
endif()

# capture mode for Linux and macOS (pushmpc-capture), capture_test on every OS
include("${CMAKE_SOURCE_DIR}/../capture/capture.cmake")

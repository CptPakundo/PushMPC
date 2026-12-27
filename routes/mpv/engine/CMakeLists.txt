# The PushMPC engine module for FFmpeg's vf_pushmpc (pmeng.h): pushmpc_engine.dll (MSVC, /MT) on Windows,
# libpushmpc_engine.so / .dylib elsewhere. Engines: the portable CPU engine (engines/portable, every OS) and
# pushcore on D3D11 (Windows), the Vulkan engines, and on Linux the NVIDIA and PushFlow sidecars (below). Plus engine_test (CPU paths everywhere; D3D11 against the stub pushcore on WARP).
#   cmake -S routes/mpv/engine -B build-engine -DCMAKE_BUILD_TYPE=Release && cmake --build build-engine --config Release
cmake_minimum_required(VERSION 3.21)
project(PushMpcEngine C CXX)
include("${CMAKE_CURRENT_LIST_DIR}/../../../cmake/msvc-loop-guard.cmake")   # MSVC loop optimiser bug guard (/d2NoLUR)
include("${CMAKE_CURRENT_LIST_DIR}/../../../cmake/build-stamp.cmake")   # pm_read, the build stamp (Windows: RC)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release)
endif()
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
set(ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../..")
set(PFP "${ROOT}/routes/vapoursynth/third_party/pushfps-portable")
find_package(Threads REQUIRED)
if(MSVC)
  set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded")
  add_compile_definitions(UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
  add_compile_options(/W3 /EHsc /O2 /Z7 /utf-8)
  add_link_options(/DEBUG /OPT:REF /PDBALTPATH:%_PDB%)
else()
  add_compile_options(-O2 -Wall -Wextra -Wno-unused-parameter)
endif()

include("${CMAKE_CURRENT_LIST_DIR}/../../../cmake/pm_data_root.cmake")   # pm_data_root.h's Windows bodies, linked by every target here
add_library(pme_pushfps_portable STATIC "${PFP}/src/Motion.cpp" "${PFP}/src/Interpolate.cpp")
target_include_directories(pme_pushfps_portable PUBLIC "${PFP}/include")
target_link_libraries(pme_pushfps_portable PUBLIC Threads::Threads)
add_library(pme_portable STATIC "${ROOT}/engines/portable/portable_engine.cpp")
pm_folder_sources(pme_portable engines/portable/*.cpp)
target_include_directories(pme_portable PUBLIC "${ROOT}/engines/portable" "${ROOT}/routes/vapoursynth/src")
target_link_libraries(pme_portable PUBLIC pme_pushfps_portable)

# ---- the portable GPU engine (engines/gpu) as the Vulkan zero-copy engine: Vulkan-Headers and volk pinned in
# gpu-pins.json (fetched with -DPME_FETCH_GPU_DEPS=ON), the engine's checked-in SPIR-V, and this module's own two shaders
# (import / export of FFmpeg frames) compiled by glslang (-DPME_GLSLANG=<glslangValidator>, else found on PATH).
# Without any of them the module has the CPU and D3D11 engines only, and Vulkan frames take the filter's copy fallback.
option(PME_VULKAN "build the Vulkan zero-copy engine when its dependencies are available" ON)
option(PME_FETCH_GPU_DEPS "download the pinned Vulkan-Headers and volk at configure time" OFF)
set(PME_VULKAN_HEADERS_DIR "" CACHE PATH "a Vulkan-Headers checkout")
set(PME_VOLK_DIR "" CACHE PATH "a volk checkout")
set(PME_GLSLANG "" CACHE FILEPATH "glslangValidator")
set(PME_GPU_ON OFF)      # engines/gpu: the Vulkan engines, and film grain removal in front of the side engines (its shaders are checked in: no glslang)
set(PME_VULKAN_ON OFF)   # the Vulkan engines themselves
if(PME_VULKAN)
  pm_read(_pins "${ROOT}/engines/gpu/gpu-pins.json")
  if(PME_FETCH_GPU_DEPS AND (NOT PME_VULKAN_HEADERS_DIR OR NOT PME_VOLK_DIR))
    include(FetchContent)
    foreach(dep vulkanHeaders volk)
      string(JSON _u GET "${_pins}" ${dep} url)
      string(JSON _s GET "${_pins}" ${dep} sha256)
      FetchContent_Declare(pme_${dep} URL "${_u}" URL_HASH SHA256=${_s} DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
      FetchContent_GetProperties(pme_${dep})
      if(NOT pme_${dep}_POPULATED)
        FetchContent_Populate(pme_${dep})
      endif()
    endforeach()
    set(PME_VULKAN_HEADERS_DIR "${pme_vulkanheaders_SOURCE_DIR}" CACHE PATH "" FORCE)
    set(PME_VOLK_DIR "${pme_volk_SOURCE_DIR}" CACHE PATH "" FORCE)
  endif()
  if(NOT PME_GLSLANG)
    find_program(PME_GLSLANG_FOUND NAMES glslangValidator glslang)
    if(PME_GLSLANG_FOUND)
      set(PME_GLSLANG "${PME_GLSLANG_FOUND}")
    endif()
  endif()
  if(EXISTS "${PME_VULKAN_HEADERS_DIR}/include/vulkan/vulkan_core.h" AND EXISTS "${PME_VOLK_DIR}/volk.c")
    set(PME_GPU_ON ON)
  endif()
  if(PME_GPU_ON AND PME_GLSLANG)
    set(PME_VULKAN_ON ON)
  else()
    message(STATUS "pushmpc_engine: no Vulkan engine (Vulkan-Headers: '${PME_VULKAN_HEADERS_DIR}', volk: '${PME_VOLK_DIR}', glslang: '${PME_GLSLANG}')")
  endif()
endif()

if(NOT PME_GPU_ON)
  message(STATUS "pushmpc_engine: no film grain removal in front of the side engines (no Vulkan-Headers / volk)")
endif()

set(PME_SOURCES pmeng_module.cpp grain_backend.cpp cpu_backend.cpp "${ROOT}/routes/vapoursynth/src/engine_trial.cpp")   # the module's entry of the runner that measures a PC without a film
if(WIN32)
  list(APPEND PME_SOURCES d3d11_backend.cpp)
endif()
if(PME_GPU_ON)
  set(_g "${ROOT}/engines/gpu")
  add_library(pme_gpu STATIC "${_g}/vk_context.cpp" "${_g}/gpu_engine.cpp" "${_g}/subtitle_hold.cpp" "${PFP}/src/CrosshairHold.cpp" "${PME_VOLK_DIR}/volk.c")
  pm_folder_sources(pme_gpu engines/gpu/*.cpp)
  target_include_directories(pme_gpu PUBLIC "${_g}" "${_g}/spv" "${PME_VULKAN_HEADERS_DIR}/include" "${PME_VOLK_DIR}" "${ROOT}/routes/vapoursynth/third_party/nis")
  target_compile_definitions(pme_gpu PUBLIC PMVS_GPU VK_NO_PROTOTYPES)
  target_link_libraries(pme_gpu PUBLIC pme_portable ${CMAKE_DL_LIBS})
  # hidden: the engine and each side engine have one of their own in one process, and volk's function pointers are one device's
  set_target_properties(pme_gpu PROPERTIES C_VISIBILITY_PRESET hidden CXX_VISIBILITY_PRESET hidden)
endif()
if(PME_VULKAN_ON)
  set(_spv "${CMAKE_BINARY_DIR}/pme_spv")
  file(MAKE_DIRECTORY "${_spv}")
  set(_spv_out)
  foreach(_f shaders/import.comp shaders/export.comp shaders/thumb.comp "${_g}/shaders/tap.comp")   # tap: ContentDetect's, the GPU engine's file
    get_filename_component(s "${_f}" NAME_WE)
    get_filename_component(_f "${_f}" ABSOLUTE)
    add_custom_command(OUTPUT "${_spv}/pme_${s}.h"
      COMMAND "${PME_GLSLANG}" -V --target-env vulkan1.2 --vn kSpv_pme_${s} -o "${_spv}/pme_${s}.h" "${_f}"
      DEPENDS "${_f}" COMMENT "glslang: ${s}.comp" VERBATIM)
    list(APPEND _spv_out "${_spv}/pme_${s}.h")
  endforeach()
  add_custom_target(pme_spv DEPENDS ${_spv_out})
  list(APPEND PME_SOURCES vulkan_backend.cpp vulkan_host_backend.cpp)
endif()
# ---- Windows on Arm (NVIDIA RTX Spark / N1X): the CUDA / Video Effects engine of engines/nvidia-linux for
# frames in host memory (pushcore has no ARM64 build). Its kernels come prebuilt (PME_NVL_FATBIN, the fatbin the Linux
# nvcc job makes; the CUDA 13 driver JIT-compiles its PTX for SM 12.1), the GPU cut guard's two fatbins optionally
# (PME_NVL_GUARD_DIR; else the CPU guard). CUDA and the runtime load at run time: nothing NVIDIA's is linked or shipped.
set(PME_NVL_DEFAULT OFF)
if(WIN32 AND (CMAKE_SYSTEM_PROCESSOR MATCHES "ARM64|aarch64" OR CMAKE_GENERATOR_PLATFORM MATCHES "ARM64"))
  set(PME_NVL_DEFAULT ON)
endif()
option(PME_NVL "the NVIDIA engine (CUDA / Video Effects) on Windows on Arm" ${PME_NVL_DEFAULT})
set(PME_NVL_FATBIN "" CACHE FILEPATH "a prebuilt nvl_kernels.fatbin")
set(PME_NVL_GUARD_DIR "" CACHE PATH "prebuilt nvl_guard_sc.fatbin")
set(PME_NVL_HUD_FATBIN "" CACHE FILEPATH "a prebuilt nvl_hudlock.fatbin (HUD Lock's exact kernels; default: beside PME_NVL_FATBIN)")
set(PME_NVL_ON OFF)
if(PME_NVL AND PME_NVL_FATBIN AND EXISTS "${PME_NVL_FATBIN}")
  set(PME_NVL_ON ON)
  set(_n "${ROOT}/engines/nvidia-linux")
  set(_nvl_gen "${CMAKE_BINARY_DIR}/nvl_kernels_fatbin.cpp")
  add_custom_command(OUTPUT "${_nvl_gen}" COMMAND "${CMAKE_COMMAND}" -DIN=${PME_NVL_FATBIN} -DOUT=${_nvl_gen} -P "${_n}/bin2cpp.cmake"
    DEPENDS "${PME_NVL_FATBIN}" "${_n}/bin2cpp.cmake" VERBATIM)
  set(_nvl_src "${_n}/nvl_loader.cpp" "${_n}/nvl_engine.cpp" "${_n}/nvl_ampere.cpp" "${_n}/nvl_selftest.cpp" "${_n}/nvl_gpuguard.cpp" "${_n}/nvl_nvof.cpp" "${_nvl_gen}")
  set(_nvl_guard OFF)
  if(PME_NVL_GUARD_DIR AND EXISTS "${PME_NVL_GUARD_DIR}/nvl_guard_sc.fatbin")
    set(_nvl_guard ON)
    add_custom_command(OUTPUT "${CMAKE_BINARY_DIR}/nvl_guard_sc_fatbin.cpp"
      COMMAND "${CMAKE_COMMAND}" -DIN=${PME_NVL_GUARD_DIR}/nvl_guard_sc.fatbin -DOUT=${CMAKE_BINARY_DIR}/nvl_guard_sc_fatbin.cpp -DNAME=nvl_guard_sc_fatbin -P "${_n}/bin2cpp.cmake"
      DEPENDS "${PME_NVL_GUARD_DIR}/nvl_guard_sc.fatbin" VERBATIM)
    list(APPEND _nvl_src "${CMAKE_BINARY_DIR}/nvl_guard_sc_fatbin.cpp")
  endif()
  # HUD Lock's exact kernels (nvl_hudlock.fatbin, --fmad=false): PME_NVL_HUD_FATBIN, else beside PME_NVL_FATBIN
  set(_nvl_hud "${PME_NVL_HUD_FATBIN}")
  if(NOT _nvl_hud)
    get_filename_component(_nvl_fbdir "${PME_NVL_FATBIN}" DIRECTORY)
    set(_nvl_hud "${_nvl_fbdir}/nvl_hudlock.fatbin")
  endif()
  set(_nvl_hud_on OFF)
  if(EXISTS "${_nvl_hud}")
    set(_nvl_hud_on ON)
    add_custom_command(OUTPUT "${CMAKE_BINARY_DIR}/nvl_hudlock_fatbin.cpp"
      COMMAND "${CMAKE_COMMAND}" -DIN=${_nvl_hud} -DOUT=${CMAKE_BINARY_DIR}/nvl_hudlock_fatbin.cpp -DNAME=nvl_hudlock_fatbin -P "${_n}/bin2cpp.cmake"
      DEPENDS "${_nvl_hud}" "${_n}/bin2cpp.cmake" VERBATIM)
    list(APPEND _nvl_src "${CMAKE_BINARY_DIR}/nvl_hudlock_fatbin.cpp")
  endif()
  add_library(pme_nvl STATIC ${_nvl_src})
  target_include_directories(pme_nvl PUBLIC "${_n}" "${ROOT}/routes/vapoursynth/src")
  target_include_directories(pme_nvl PRIVATE "${ROOT}/engine/include")   # the HUD Lock self-test's golden sequence
  if(_nvl_guard)
    target_compile_definitions(pme_nvl PRIVATE PMVS_NVL_GPU_GUARD)
  endif()
  if(_nvl_hud_on)
    target_compile_definitions(pme_nvl PRIVATE PMVS_NVL_HUD_EXACT)
  endif()
  target_link_libraries(pme_nvl PUBLIC Threads::Threads)
  list(APPEND PME_SOURCES nvl_pme_backend.cpp)
  message(STATUS "pushmpc_engine: the NVIDIA engine (Windows on Arm), GPU cut guard ${_nvl_guard}, HUD Lock exact kernels ${_nvl_hud_on}")
elseif(PME_NVL)
  message(STATUS "pushmpc_engine: no NVIDIA engine (PME_NVL_FATBIN not set)")
endif()

# ---- PushFlow through pmml (G15: Windows on Arm, the QNN EP on Snapdragon's Hexagon NPU / Adreno GPU): pmml (../../../pmml)
# with ONNX Runtime's C API headers (-DPMML_ORT_INCLUDE=..., pmml/scripts/fetch_runtime.py --headers); ONNX Runtime and
# its EPs load at run time from the pmml runtime folder Setup installs (nothing of them is linked or shipped here).
# pmml_cli (built alongside) is what Setup runs for VFG-EMA's correctness gate (pmml-autobench.json), without which that never runs.
set(PMML_ORT_INCLUDE "" CACHE STRING "ONNX Runtime C API headers for pmml (the ml engine)")
set(PME_ML_ON OFF)
if(PMML_ORT_INCLUDE)
  add_subdirectory("${ROOT}/pmml" pmml)
  set(PME_ML_ON ON)
  list(APPEND PME_SOURCES ml_pme_backend.cpp)
  message(STATUS "pushmpc_engine: the ml engine (PushFlow through pmml)")
endif()

# ---- ContentDetect's image model (engine/include/pushmpc/content_model.h: CLIP's image encoder through pmml, ONNX
# Runtime loaded at run time from the pmml runtime Setup installs; nothing of it linked or shipped here): with
# -DPME_CONTENT_ORT_INCLUDE=<ONNX Runtime C API headers> (or PMML_ORT_INCLUDE). Without it the hand-built cues decide.
set(PME_CONTENT_ORT_INCLUDE "" CACHE STRING "ONNX Runtime C API headers for ContentDetect's image model (pmml)")
set(PME_CONTENT_MODEL_ON OFF)
if(PME_CONTENT_ORT_INCLUDE OR PMML_ORT_INCLUDE)
  if(NOT TARGET pmml)
    if(NOT PMML_ORT_INCLUDE)
      set(PMML_ORT_INCLUDE "${PME_CONTENT_ORT_INCLUDE}")   # for pmml only (a normal variable, unset again: no ml engine)
      set(CMAKE_POLICY_DEFAULT_CMP0126 NEW)   # pmml's cache entry must not hide this normal variable
      add_subdirectory("${ROOT}/pmml" pmml)
      unset(PMML_ORT_INCLUDE)
    else()
      add_subdirectory("${ROOT}/pmml" pmml)
    endif()
  endif()
  set(PME_CONTENT_MODEL_ON ON)
endif()

add_library(pushmpc_engine SHARED ${PME_SOURCES})
if(PME_CONTENT_MODEL_ON)
  target_compile_definitions(pushmpc_engine PRIVATE PUSHMPC_CONTENT_MODEL=1)
  target_link_libraries(pushmpc_engine PRIVATE pmml)
  message(STATUS "pushmpc_engine: ContentDetect with the image model (pmml)")
endif()
if(PME_ML_ON)
  target_compile_definitions(pushmpc_engine PRIVATE PME_ML)
  target_include_directories(pushmpc_engine PRIVATE "${ROOT}/engines/ml")
  target_link_libraries(pushmpc_engine PRIVATE pmml)
endif()
if(PME_NVL_ON)
  target_compile_definitions(pushmpc_engine PRIVATE PME_NVL)
  target_link_libraries(pushmpc_engine PRIVATE pme_nvl)
endif()
target_include_directories(pushmpc_engine PRIVATE "${ROOT}/routes/mpv/include" "${ROOT}/engine/include" "${ROOT}/routes/vapoursynth/src")
target_link_libraries(pushmpc_engine PRIVATE pme_portable)
if(PME_VULKAN_ON)
  add_dependencies(pushmpc_engine pme_spv)
  target_include_directories(pushmpc_engine PRIVATE "${_spv}")
  target_compile_definitions(pushmpc_engine PRIVATE PME_VULKAN)
endif()
if(PME_GPU_ON)
  target_link_libraries(pushmpc_engine PRIVATE pme_gpu)
endif()
set_target_properties(pushmpc_engine PROPERTIES CXX_VISIBILITY_PRESET hidden
  RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/out" RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_BINARY_DIR}/out"
  LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/out" LIBRARY_OUTPUT_DIRECTORY_RELEASE "${CMAKE_BINARY_DIR}/out")
# macOS: pushmpc-vulkan-probe next to the engine (engines/gpu/mac_vk_probe.h): MoltenVK's first instance in
# a process of its own (Metal can abort the process inside vkCreateInstance on some GPUs)
if(APPLE AND PME_VULKAN_ON)
  add_executable(pme_vk_probe "${_g}/mac_vk_probe.c")
  target_include_directories(pme_vk_probe PRIVATE "${PME_VULKAN_HEADERS_DIR}/include")
  target_link_libraries(pme_vk_probe PRIVATE ${CMAKE_DL_LIBS})
  set_target_properties(pme_vk_probe PROPERTIES OUTPUT_NAME pushmpc-vulkan-probe
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/out" RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_BINARY_DIR}/out")
  add_dependencies(pushmpc_engine pme_vk_probe)
endif()
if(WIN32)
  pushmpc_build_stamp(pushmpc_engine)
  target_include_directories(pushmpc_engine PRIVATE "${ROOT}/routes/dshow/src")
  target_link_libraries(pushmpc_engine PRIVATE d3d11 dxgi d3dcompiler user32 advapi32 shell32 ole32 setupapi)
  # the stub pushcore.dll for the tests (CPU blend, runs on WARP)
  add_library(pme_pushcore_stub SHARED "${ROOT}/routes/vapoursynth/stub/pushcore_stub.cpp")
  set_target_properties(pme_pushcore_stub PROPERTIES OUTPUT_NAME pushcore
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/stub" RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_BINARY_DIR}/stub")
  target_include_directories(pme_pushcore_stub PRIVATE "${ROOT}/engine/include")
  target_link_libraries(pme_pushcore_stub PRIVATE d3d11 dxgi)
endif()

set(PME_SIDECAR_SOURCES pmeng_module.cpp grain_backend.cpp side_trial.cpp)
set(PME_SIDECAR_LIBS)
if(PME_GPU_ON)
  set(PME_SIDECAR_LIBS pme_gpu)
endif()
set(PME_SIDECAR_DIRS "${CMAKE_CURRENT_SOURCE_DIR}" "${ROOT}/routes/mpv/include" "${ROOT}/routes/vapoursynth/src" "${ROOT}/engine/include")   # pushmpc/content_detect.h: the interlace meter in pmeng_module.cpp
# ---- macOS: the apple engine (engines/apple: VideoToolbox VTFrameProcessor, Metal) as an engine module of its own,
# libpushmpc_engine_apple.dylib, next to the engine: it needs macOS 13.3 to load while the engine keeps the deployment
# target of the player (Plex: 11.0); the engine dlopen()s it and Auto tries it first for software frames.
option(PME_APPLE "build libpushmpc_engine_apple.dylib (macOS)" ON)
if(APPLE AND PME_APPLE)
  enable_language(OBJCXX)
  set(CMAKE_OBJCXX_STANDARD 20)
  set(_a "${ROOT}/engines/apple")
  add_library(pushmpc_engine_apple MODULE ${PME_SIDECAR_SOURCES} apple_backend.mm "${_a}/apple_engine.mm" "${_a}/apple_metal.mm")
  target_compile_definitions(pushmpc_engine_apple PRIVATE PME_SIDECAR)
  target_include_directories(pushmpc_engine_apple PRIVATE "${_a}" ${PME_SIDECAR_DIRS})
  target_compile_options(pushmpc_engine_apple PRIVATE $<$<COMPILE_LANGUAGE:OBJCXX>:-fobjc-arc> -mmacosx-version-min=13.3)
  target_link_options(pushmpc_engine_apple PRIVATE -mmacosx-version-min=13.3)
  target_link_libraries(pushmpc_engine_apple PRIVATE ${PME_SIDECAR_LIBS} "-framework Foundation" "-framework CoreFoundation" "-framework CoreVideo"
    "-framework CoreMedia" "-framework VideoToolbox" "-framework Metal")
  set_target_properties(pushmpc_engine_apple PROPERTIES PREFIX "lib" SUFFIX ".dylib" CXX_VISIBILITY_PRESET hidden OBJCXX_VISIBILITY_PRESET hidden
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/out" LIBRARY_OUTPUT_DIRECTORY_RELEASE "${CMAKE_BINARY_DIR}/out")
endif()

# ---- Linux: the sidecar engines, each a pmeng module of its own next to libpushmpc_engine.so, which loads them on use
#   libpushmpc_engine_nvl.so   NVIDIA's RTX VSR, RTX Video HDR and VFG through CUDA (engines/nvidia-linux);
#                              needs the kernels' prebuilt fatbin (-DPME_NVL_FATBIN=..., the release job builds it with
#                              nvcc; -DPME_NVL_GUARD_DIR=... adds the GPU cut guard's two fatbins) + pushmpc-nvvfx-selftest
#   libpushmpc_engine_ml.so    PushFlow through pmml (-DPMML_ORT_INCLUDE=..., -DPMML_NCNN_DIR=... for ncnn) + pmml_cli
# Neither links CUDA, NVIDIA's runtime or ONNX Runtime: all are loaded at run time.
set(PME_NVL_FATBIN "" CACHE FILEPATH "nvl_kernels.fatbin for libpushmpc_engine_nvl.so")
set(PME_NVL_GUARD_DIR "" CACHE PATH "nvl_guard_sc.fatbin (the GPU cut guard)")
set(PME_NVL_HUD_FATBIN "" CACHE FILEPATH "nvl_hudlock.fatbin (HUD Lock's exact kernels; default: beside PME_NVL_FATBIN)")
if(UNIX AND NOT APPLE AND PME_NVL_FATBIN)
  set(_n "${ROOT}/engines/nvidia-linux")
  set(_nsrc "${_n}/nvl_loader.cpp" "${_n}/nvl_engine.cpp" "${_n}/nvl_ampere.cpp" "${_n}/nvl_selftest.cpp" "${_n}/nvl_gpuguard.cpp" "${_n}/nvl_nvof.cpp"
            "${CMAKE_BINARY_DIR}/pme_nvl_kernels.cpp")
  add_custom_command(OUTPUT "${CMAKE_BINARY_DIR}/pme_nvl_kernels.cpp"
    COMMAND "${CMAKE_COMMAND}" -DIN=${PME_NVL_FATBIN} -DOUT=${CMAKE_BINARY_DIR}/pme_nvl_kernels.cpp -P "${_n}/bin2cpp.cmake"
    DEPENDS "${PME_NVL_FATBIN}" "${_n}/bin2cpp.cmake" VERBATIM)
  set(_nguard OFF)
  if(PME_NVL_GUARD_DIR AND EXISTS "${PME_NVL_GUARD_DIR}/nvl_guard_sc.fatbin")
    set(_nguard ON)
    add_custom_command(OUTPUT "${CMAKE_BINARY_DIR}/pme_nvl_guard_sc.cpp"
      COMMAND "${CMAKE_COMMAND}" -DIN=${PME_NVL_GUARD_DIR}/nvl_guard_sc.fatbin -DOUT=${CMAKE_BINARY_DIR}/pme_nvl_guard_sc.cpp -DNAME=nvl_guard_sc_fatbin -P "${_n}/bin2cpp.cmake"
      DEPENDS "${PME_NVL_GUARD_DIR}/nvl_guard_sc.fatbin" VERBATIM)
    list(APPEND _nsrc "${CMAKE_BINARY_DIR}/pme_nvl_guard_sc.cpp")
  endif()
  # HUD Lock's exact kernels (nvl_hudlock.fatbin, --fmad=false): PME_NVL_HUD_FATBIN, else beside PME_NVL_FATBIN
  set(_nhud "${PME_NVL_HUD_FATBIN}")
  if(NOT _nhud)
    get_filename_component(_nfbdir "${PME_NVL_FATBIN}" DIRECTORY)
    set(_nhud "${_nfbdir}/nvl_hudlock.fatbin")
  endif()
  set(_nhud_on OFF)
  if(EXISTS "${_nhud}")
    set(_nhud_on ON)
    add_custom_command(OUTPUT "${CMAKE_BINARY_DIR}/pme_nvl_hudlock.cpp"
      COMMAND "${CMAKE_COMMAND}" -DIN=${_nhud} -DOUT=${CMAKE_BINARY_DIR}/pme_nvl_hudlock.cpp -DNAME=nvl_hudlock_fatbin -P "${_n}/bin2cpp.cmake"
      DEPENDS "${_nhud}" "${_n}/bin2cpp.cmake" VERBATIM)
    list(APPEND _nsrc "${CMAKE_BINARY_DIR}/pme_nvl_hudlock.cpp")
  endif()
  add_library(pme_nvl STATIC ${_nsrc})
  target_include_directories(pme_nvl PUBLIC "${_n}" "${ROOT}/routes/vapoursynth/src")
  target_include_directories(pme_nvl PRIVATE "${ROOT}/engine/include")   # the HUD Lock self-test's golden sequence
  target_link_libraries(pme_nvl PUBLIC ${CMAKE_DL_LIBS} Threads::Threads)
  if(_nguard)
    target_compile_definitions(pme_nvl PRIVATE PMVS_NVL_GPU_GUARD)
  endif()
  if(_nhud_on)
    target_compile_definitions(pme_nvl PRIVATE PMVS_NVL_HUD_EXACT)
  endif()
  set_target_properties(pme_nvl PROPERTIES CXX_VISIBILITY_PRESET hidden)
  add_library(pushmpc_engine_nvl MODULE ${PME_SIDECAR_SOURCES} nvl_backend.cpp)
  target_compile_definitions(pushmpc_engine_nvl PRIVATE PME_SIDECAR)
  target_include_directories(pushmpc_engine_nvl PRIVATE ${PME_SIDECAR_DIRS})
  target_link_libraries(pushmpc_engine_nvl PRIVATE pme_nvl ${PME_SIDECAR_LIBS})
  set_target_properties(pushmpc_engine_nvl PROPERTIES PREFIX "lib" CXX_VISIBILITY_PRESET hidden
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/out" LIBRARY_OUTPUT_DIRECTORY_RELEASE "${CMAKE_BINARY_DIR}/out")
  # the RTX 30 VFG gate runs in its own process next to the module (nvl_selftest.h SelfTestExe)
  add_executable(pme_nvvfx_selftest "${_n}/nvl_selftest_main.cpp")
  target_link_libraries(pme_nvvfx_selftest PRIVATE pme_nvl)
  set_target_properties(pme_nvvfx_selftest PROPERTIES OUTPUT_NAME pushmpc-nvvfx-selftest RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/out")
  message(STATUS "pushmpc_engine: NVIDIA sidecar (libpushmpc_engine_nvl.so), GPU cut guard ${_nguard}, HUD Lock exact kernels ${_nhud_on}")
elseif(UNIX AND NOT APPLE)
  message(STATUS "pushmpc_engine: no NVIDIA sidecar (PME_NVL_FATBIN not given)")
endif()
if(UNIX AND NOT APPLE AND PMML_ORT_INCLUDE)
  if(NOT TARGET pmml)
    add_subdirectory("${ROOT}/pmml" pmml)
  endif()
  add_library(pushmpc_engine_ml MODULE ${PME_SIDECAR_SOURCES} ml_backend.cpp)
  target_compile_definitions(pushmpc_engine_ml PRIVATE PME_SIDECAR)
  target_include_directories(pushmpc_engine_ml PRIVATE ${PME_SIDECAR_DIRS})
  target_link_libraries(pushmpc_engine_ml PRIVATE pmml ${PME_SIDECAR_LIBS} ${CMAKE_DL_LIBS})
  set_target_properties(pushmpc_engine_ml PROPERTIES PREFIX "lib" CXX_VISIBILITY_PRESET hidden
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/out" LIBRARY_OUTPUT_DIRECTORY_RELEASE "${CMAKE_BINARY_DIR}/out")
  set_target_properties(pmml_cli PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/out")
  message(STATUS "pushmpc_engine: PushFlow sidecar (libpushmpc_engine_ml.so; ncnn: PMML_NCNN_DIR=${PMML_NCNN_DIR})")
elseif(UNIX AND NOT APPLE)
  message(STATUS "pushmpc_engine: no PushFlow sidecar (PMML_ORT_INCLUDE not given)")
endif()

add_executable(engine_test "${ROOT}/tests/e2e/mpv_engine_test.cpp" "${ROOT}/tests/contract/logic_test.cpp")   # + the one test runner   # the mpv route's row set of the engine output contract (tests/e2e)
target_include_directories(engine_test PRIVATE "${ROOT}/routes/mpv/include")
target_link_libraries(engine_test PRIVATE pushmpc_engine)
set_target_properties(engine_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/out" RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_BINARY_DIR}/out")
if(WIN32)
  target_link_libraries(engine_test PRIVATE d3d11 dxgi)
  add_dependencies(engine_test pme_pushcore_stub)
  set_target_properties(engine_test PROPERTIES LINK_DEPENDS "$<TARGET_FILE:pushmpc_engine>")   # linked again with the DLL: the stamp check refuses an older one
  target_compile_definitions(engine_test PRIVATE PME_STUB_DIR="${CMAKE_BINARY_DIR}/stub")
endif()
if(PME_VULKAN_ON)
  # the zero-copy case (Vulkan frames on a device the test makes, as FFmpeg's would be): Vulkan-Headers only, the loader at run time
  target_include_directories(engine_test PRIVATE "${PME_VULKAN_HEADERS_DIR}/include")
  target_compile_definitions(engine_test PRIVATE PME_TEST_VULKAN_ZC=1)
  target_link_libraries(engine_test PRIVATE ${CMAKE_DL_LIBS})
endif()
if(WIN32)
  # ContentDetect's D3D11 GPU tap against the CPU reference on WARP
  add_executable(content_gpu_test "${ROOT}/tests/e2e/content_gpu_test.cpp" "${ROOT}/tests/contract/logic_test.cpp")   # + the one test runner
  target_include_directories(content_gpu_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}" "${ROOT}/routes/mpv/include" "${ROOT}/engine/include")
  target_link_libraries(content_gpu_test PRIVATE d3d11 d3dcompiler Threads::Threads)
  set_target_properties(content_gpu_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/out" RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_BINARY_DIR}/out")
endif()

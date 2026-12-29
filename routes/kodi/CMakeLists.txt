# PushMPC for Kodi: inputstream.pushmpc, one binary add-on that is both a Kodi inputstream (it claims local video files
# by extension and demuxes them with FFmpeg) and a Kodi videocodec (Kodi hands it the video packets of those files; it
# decodes them, runs PushMPC's engine and returns k pictures per source frame with their own timestamps).
#
#   -DKODI_DEVKIT=<xbmc>/xbmc/addons/kodi-dev-kit/include     the dev kit of the Kodi major to build for (21 Omega,
#                                                             22 Piers); one build per major, the API versions differ
#   -DFFMPEG_ROOT=<dir with include/ and lib/>                FFmpeg (static on Linux/macOS/Android, shared on Windows)
#
# Output: <build>/addon/inputstream.pushmpc/ (addon.xml, library, resources), ready to zip.
cmake_minimum_required(VERSION 3.20)
project(inputstream_pushmpc C CXX)
include("${CMAKE_CURRENT_LIST_DIR}/../../cmake/msvc-loop-guard.cmake")   # MSVC loop optimiser bug guard (/d2NoLUR)
include("${CMAKE_CURRENT_LIST_DIR}/../../cmake/build-stamp.cmake")   # pm_read, the build stamp (Windows: RC)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
set(CMAKE_CXX_VISIBILITY_PRESET hidden)
set(CMAKE_C_VISIBILITY_PRESET hidden)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

set(KODI_DEVKIT "" CACHE PATH "kodi-dev-kit/include of the target Kodi")
set(FFMPEG_ROOT "" CACHE PATH "FFmpeg prefix (include/, lib/)")
# the add-on version: the release it is built for (packaging/version.txt), so Kodi sees a newer zip as an update
file(STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/../../packaging/version.txt" _pmver)
set(ADDON_VERSION "${_pmver}" CACHE STRING "add-on version")
option(PM_BUILD_ADDON "build the add-on (needs KODI_DEVKIT and FFMPEG_ROOT)" ON)

set(VS "${CMAKE_CURRENT_SOURCE_DIR}/../vapoursynth")
find_package(Threads REQUIRED)

# ---- the engines (kodi_engine.h): the portable GPU engine (engines/gpu, Vulkan 1.2 compute, the Vulkan
# library loaded at run time through volk) first, PushFPS's portable core on the CPU (engines/portable behind
# pm_engine.h) as the fallback. The GPU engine needs the Vulkan-Headers and volk that engines/gpu/gpu-pins.json
# pins (fetched at configure time with their SHA-256, or given as PMVS_VULKAN_HEADERS_DIR / PMVS_VOLK_DIR).
option(PM_GPU "build the portable GPU engine" ON)
set(PMVS_VULKAN_HEADERS_DIR "" CACHE PATH "a Vulkan-Headers checkout")
set(PMVS_VOLK_DIR "" CACHE PATH "a volk checkout")
if(MSVC)
  set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded")
  add_compile_definitions(NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
  add_compile_options(/EHsc /utf-8)
endif()
set(PFP "${VS}/third_party/pushfps-portable")
include("${CMAKE_CURRENT_LIST_DIR}/../../cmake/pm_data_root.cmake")   # pm_data_root.h's Windows bodies, linked by every target here
add_library(pm_pushfps_portable STATIC "${PFP}/src/Motion.cpp" "${PFP}/src/Interpolate.cpp")
target_include_directories(pm_pushfps_portable PUBLIC "${PFP}/include")
target_link_libraries(pm_pushfps_portable PUBLIC Threads::Threads)
add_library(pm_portable STATIC "${VS}/../../engines/portable/portable_engine.cpp")
pm_folder_sources(pm_portable engines/portable/*.cpp)
target_include_directories(pm_portable PUBLIC "${VS}/../../engines/portable" "${VS}/src")
target_link_libraries(pm_portable PUBLIC pm_pushfps_portable)
add_library(pm_engine_portable STATIC src/engine/engine_portable.cpp)
target_include_directories(pm_engine_portable PUBLIC src/engine)
target_link_libraries(pm_engine_portable PUBLIC pm_portable)

set(PM_GPU_ON OFF)
if(PM_GPU)
  if(NOT PMVS_VULKAN_HEADERS_DIR OR NOT PMVS_VOLK_DIR)
    pm_read(_pins "${VS}/../../engines/gpu/gpu-pins.json")
    include(FetchContent)
    string(JSON _vh_url GET "${_pins}" vulkanHeaders url)
    string(JSON _vh_sha GET "${_pins}" vulkanHeaders sha256)
    string(JSON _volk_url GET "${_pins}" volk url)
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
    set(PMVS_VULKAN_HEADERS_DIR "${pm_vulkan_headers_SOURCE_DIR}")
    set(PMVS_VOLK_DIR "${pm_volk_SOURCE_DIR}")
  endif()
  if(EXISTS "${PMVS_VULKAN_HEADERS_DIR}/include/vulkan/vulkan_core.h" AND EXISTS "${PMVS_VOLK_DIR}/volk.c")
    set(PM_GPU_ON ON)
  endif()
endif()
set(PM_ENGINE_SRC src/engine/kodi_engine.cpp src/engine/kodi_nvl.cpp)
add_library(pm_kodi_engine STATIC ${PM_ENGINE_SRC})
target_include_directories(pm_kodi_engine PUBLIC src/engine "${VS}/src")
target_link_libraries(pm_kodi_engine PUBLIC pm_engine_portable)
# the anime upscalers (src/engine/anime_sr_engine.h) and the image model: pmml, where ONNX Runtime comes to (not Android)
include("${CMAKE_CURRENT_LIST_DIR}/../../pmml/pmml.cmake")
target_include_directories(pm_kodi_engine PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/../../engine/include")
if(ANDROID)
  pm_no_image_model(pm_kodi_engine PUBLIC)
else()
  pm_image_model(pm_kodi_engine PUBLIC)
  target_compile_definitions(pm_kodi_engine PUBLIC PMK_PMML)
  message(STATUS "engines: + the anime upscalers and the image model (pmml)")
endif()
if(PM_GPU_ON)
  add_library(pm_gpu STATIC "${VS}/../../engines/gpu/vk_context.cpp" "${VS}/../../engines/gpu/gpu_engine.cpp" "${VS}/../../engines/gpu/subtitle_hold.cpp"
              "${PFP}/src/CrosshairHold.cpp" "${PMVS_VOLK_DIR}/volk.c")
  pm_folder_sources(pm_gpu engines/gpu/*.cpp)
  target_include_directories(pm_gpu PUBLIC "${VS}/../../engines/gpu" "${PMVS_VULKAN_HEADERS_DIR}/include" "${PMVS_VOLK_DIR}" "${VS}/third_party/nis"
                             PRIVATE "${VS}/../../engines/gpu/spv")
  target_compile_definitions(pm_gpu PUBLIC PMVS_GPU VK_NO_PROTOTYPES)
  if(ANDROID)
    target_compile_definitions(pm_gpu PUBLIC VK_USE_PLATFORM_ANDROID_KHR)   # hardware-buffer import (decoder frames)
  endif()
  target_link_libraries(pm_gpu PUBLIC pm_portable ${CMAKE_DL_LIBS})
  target_link_libraries(pm_kodi_engine PUBLIC pm_gpu)
  message(STATUS "engines: GPU (Vulkan) + CPU")
else()
  message(STATUS "engines: CPU only (no Vulkan-Headers / volk)")
endif()

# ---- Linux x86_64 with NVIDIA: the nvl engine (engines/nvidia-linux: VFG, NVIDIA optical flow, RTX VSR, the
# cut guard) through CUDA and NVIDIA's Video Effects runtime, both loaded at run time; nvcc is needed at build time only
# (the kernels' fatbin; the GPU cut guard's fatbins from slangc when present, else the CPU guard). Without nvcc the
# add-on is built without it and the portable GPU engine runs on NVIDIA too.
set(PM_NVL_DEFAULT OFF)
if(UNIX AND NOT APPLE AND NOT ANDROID AND CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64")
  set(PM_NVL_DEFAULT ON)
endif()
option(PM_NVL "the NVIDIA engine on Linux (needs nvcc at build time)" ${PM_NVL_DEFAULT})
if(PM_NVL)
  find_program(PM_NVCC nvcc HINTS "$ENV{CUDA_PATH}/bin" /usr/local/cuda/bin)
  if(NOT PM_NVCC)
    message(WARNING "nvl: no nvcc: the add-on is built without the NVIDIA engine")
    set(PM_NVL OFF)
  endif()
endif()
if(PM_NVL)
  set(NVL "${VS}/../../engines/nvidia-linux")
  set(_gencode "-gencode;arch=compute_75,code=sm_75;-gencode;arch=compute_86,code=sm_86;-gencode;arch=compute_89,code=sm_89;-gencode;arch=compute_120,code=sm_120;-gencode;arch=compute_75,code=compute_75;-gencode;arch=compute_120,code=compute_120")
  set(_fb "${CMAKE_BINARY_DIR}/nvl_kernels.fatbin")
  set(_nvl_deps "${NVL}/nvl_colour.h" "${NVL}/../../logic/picture/out_yuv.h" "${NVL}/nvl_hudlock.h" "${NVL}/nvl_hudlock_kernels.cuh" "${CMAKE_CURRENT_SOURCE_DIR}/../../engine/include/pushmpc/hud_lock.h")
  add_custom_command(OUTPUT "${_fb}"
    COMMAND "${PM_NVCC}" -fatbin -O3 -std=c++17 -I "${NVL}" ${_gencode} -o "${_fb}" "${NVL}/nvl_kernels.cu"
    DEPENDS "${NVL}/nvl_kernels.cu" ${_nvl_deps} VERBATIM COMMAND_EXPAND_LISTS)
  add_custom_command(OUTPUT "${CMAKE_BINARY_DIR}/nvl_kernels_fatbin.cpp"
    COMMAND "${CMAKE_COMMAND}" -DIN=${_fb} -DOUT=${CMAKE_BINARY_DIR}/nvl_kernels_fatbin.cpp -P "${NVL}/bin2cpp.cmake"
    DEPENDS "${_fb}" "${NVL}/bin2cpp.cmake" VERBATIM)
  # HUD Lock's exact kernels (engines/nvidia-linux/nvl.cmake's rule): nvl_hudlock.cu with --fmad=false, no multiply-add contraction
  set(_hfb "${CMAKE_BINARY_DIR}/nvl_hudlock.fatbin")
  add_custom_command(OUTPUT "${_hfb}"
    COMMAND "${PM_NVCC}" -fatbin -O3 -std=c++17 --fmad=false -I "${NVL}" ${_gencode} -o "${_hfb}" "${NVL}/nvl_hudlock.cu"
    DEPENDS "${NVL}/nvl_hudlock.cu" ${_nvl_deps} VERBATIM COMMAND_EXPAND_LISTS)
  add_custom_command(OUTPUT "${CMAKE_BINARY_DIR}/nvl_hudlock_fatbin.cpp"
    COMMAND "${CMAKE_COMMAND}" -DIN=${_hfb} -DOUT=${CMAKE_BINARY_DIR}/nvl_hudlock_fatbin.cpp -DNAME=nvl_hudlock_fatbin -P "${NVL}/bin2cpp.cmake"
    DEPENDS "${_hfb}" "${NVL}/bin2cpp.cmake" VERBATIM)
  message(STATUS "nvl: HUD Lock exact kernels ON (nvl_hudlock.fatbin, --fmad=false)")
  # the GPU cut guard: Slang's CUDA output of the guard's shader, compiled by nvcc. slangc runs here when it can; a
  # pinned slangc built for a newer glibc than the build container's (manylinux_2_28: 2.28) cannot, so the CUDA sources
  # may come pre-generated (PM_NVL_GUARD_CU_DIR: nvl_guard_sc.cu, made by the same pinned slangc on
  # the host; PM_SLANG_INCLUDE: its include folder for the CUDA prelude). Neither: the CPU guard (said loudly, and an
  # error with PM_NVL_REQUIRE_GUARD so CI never ships without it unnoticed)
  set(_guard "")
  set(PM_NVL_GUARD_CU_DIR "" CACHE PATH "pre-generated nvl_guard_sc.cu (slangc -target cuda)")
  set(PM_SLANG_INCLUDE "" CACHE PATH "Slang's include folder (slang-cuda-prelude.h) for the guard's nvcc step")
  option(PM_NVL_REQUIRE_GUARD "fail the configure when the GPU cut guard cannot be built" OFF)
  set(_guard_how "")
  if(PM_NVL_GUARD_CU_DIR AND EXISTS "${PM_NVL_GUARD_CU_DIR}/nvl_guard_sc.cu")
    set(_guard_how "pre-generated CUDA sources in ${PM_NVL_GUARD_CU_DIR}")
  else()
    find_program(PM_SLANGC slangc HINTS "$ENV{SLANG_DIR}/bin")
    if(PM_SLANGC)
      # a probe: the guard's shader compiled now (slangc's own exit code for -v is not one to rely on)
      execute_process(COMMAND "${PM_SLANGC}" -lang slang "${NVL}/shaders/VfgShotChange.hlsl" -entry main -stage compute -target cuda
                              -o "${CMAKE_BINARY_DIR}/slangc-probe.cu"
                      RESULT_VARIABLE _src_rc OUTPUT_VARIABLE _src_out ERROR_VARIABLE _src_err
                      OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_STRIP_TRAILING_WHITESPACE)
      if(_src_rc EQUAL 0 AND EXISTS "${CMAKE_BINARY_DIR}/slangc-probe.cu")
        set(_guard_how "slangc ${PM_SLANGC}")
        if(NOT PM_SLANG_INCLUDE)
          get_filename_component(_sroot "${PM_SLANGC}" DIRECTORY)
          set(PM_SLANG_INCLUDE "${_sroot}/../include")
        endif()
      else()
        message(WARNING "nvl: ${PM_SLANGC} does not run here (${_src_rc}: ${_src_err}) and there is no PM_NVL_GUARD_CU_DIR")
      endif()
    endif()
  endif()
  if(NOT PM_SLANG_INCLUDE AND DEFINED ENV{SLANG_DIR})
    set(PM_SLANG_INCLUDE "$ENV{SLANG_DIR}/include")
  endif()
  if(_guard_how)
    set(src "${NVL}/shaders/VfgShotChange.hlsl")
    set(gfb "${CMAKE_BINARY_DIR}/nvl_guard_sc.fatbin")
    if(PM_NVL_GUARD_CU_DIR AND EXISTS "${PM_NVL_GUARD_CU_DIR}/nvl_guard_sc.cu")
      set(gcu "${PM_NVL_GUARD_CU_DIR}/nvl_guard_sc.cu")
    else()
      set(gcu "${CMAKE_BINARY_DIR}/nvl_guard_sc.cu")
      add_custom_command(OUTPUT "${gcu}"
        COMMAND "${PM_SLANGC}" -lang slang "${src}" -entry main -stage compute -target cuda -o "${gcu}" DEPENDS "${src}" VERBATIM)
    endif()
    add_custom_command(OUTPUT "${gfb}"
      COMMAND "${PM_NVCC}" -fatbin -O3 -std=c++17 -include cuda_fp16.h -I "${PM_SLANG_INCLUDE}" ${_gencode} -o "${gfb}" "${gcu}"
      DEPENDS "${gcu}" VERBATIM COMMAND_EXPAND_LISTS)
    add_custom_command(OUTPUT "${CMAKE_BINARY_DIR}/nvl_guard_sc_fatbin.cpp"
      COMMAND "${CMAKE_COMMAND}" -DIN=${gfb} -DOUT=${CMAKE_BINARY_DIR}/nvl_guard_sc_fatbin.cpp -DNAME=nvl_guard_sc_fatbin -P "${NVL}/bin2cpp.cmake"
      DEPENDS "${gfb}" "${NVL}/bin2cpp.cmake" VERBATIM)
    list(APPEND _guard "${CMAKE_BINARY_DIR}/nvl_guard_sc_fatbin.cpp")
    message(STATUS "nvl: GPU cut guard ON (${_guard_how})")
  elseif(PM_NVL_REQUIRE_GUARD)
    message(FATAL_ERROR "nvl: the GPU cut guard cannot be built (no runnable slangc, no PM_NVL_GUARD_CU_DIR)")
  else()
    message(WARNING "nvl: GPU cut guard OFF: the NVIDIA engine uses the CPU cut guard")
  endif()
  add_library(pm_nvl STATIC "${NVL}/nvl_loader.cpp" "${NVL}/nvl_engine.cpp" "${NVL}/nvl_ampere.cpp" "${NVL}/nvl_selftest.cpp"
              "${NVL}/nvl_gpuguard.cpp" "${NVL}/nvl_nvof.cpp" "${CMAKE_BINARY_DIR}/nvl_kernels_fatbin.cpp" "${CMAKE_BINARY_DIR}/nvl_hudlock_fatbin.cpp" ${_guard})
  if(_guard)
    target_compile_definitions(pm_nvl PRIVATE PMVS_NVL_GPU_GUARD)
  endif()
  target_include_directories(pm_nvl PUBLIC "${NVL}" "${VS}/src")
  target_compile_definitions(pm_nvl PRIVATE PMVS_NVL_HUD_EXACT)
  target_include_directories(pm_nvl PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../../engine/include")   # the HUD Lock self-test's golden sequence
  target_link_libraries(pm_nvl PUBLIC ${CMAKE_DL_LIBS} Threads::Threads)
  target_compile_definitions(pm_kodi_engine PUBLIC PM_NVL)
  target_link_libraries(pm_kodi_engine PUBLIC pm_nvl)
  # the RTX 30 VFG gate (a child process; nvl_selftest.cpp finds it next to the add-on library)
  add_executable(pushmpc-nvvfx-selftest "${NVL}/nvl_selftest_main.cpp")
  target_link_libraries(pushmpc-nvvfx-selftest PRIVATE pm_nvl)
  target_link_options(pushmpc-nvvfx-selftest PRIVATE -static-libstdc++ -static-libgcc)
  message(STATUS "engines: + NVIDIA (nvl, Linux)")
endif()

# ---- unit tests with no Kodi and no FFmpeg: the cadence (which pictures, which timestamps) and the engine glue
add_executable(cadence_test ../../tests/e2e/kodi_cadence_test.cpp)   # the engine output contract's kodi rows (tests/e2e)
target_include_directories(cadence_test PRIVATE src)
target_link_libraries(cadence_test PRIVATE pm_kodi_engine ${CMAKE_DL_LIBS})
if(WIN32)
  pushmpc_build_stamp(cadence_test)   # the local kodi component's stamp carrier (scripts/build-pushmpc.cmd)
endif()
# Auto's anime upscaler: the keep-up traces, the Windows plan, the pushcore gate (pure logic; tests/e2e like the cadence test)
add_executable(win_anime_route_test ../../tests/e2e/kodi_route_test.cpp)   # + the kodi rows of tests/data/route_output.txt
target_include_directories(win_anime_route_test PRIVATE src/engine)
include("${CMAKE_CURRENT_LIST_DIR}/../../cmake/test_data.cmake")
pm_test_data(cadence_test win_anime_route_test TABLES route_output.txt)   # one folder: one copy step
if(NOT ANDROID)
  add_executable(anime_sr_test tests/anime_sr_test.cpp)   # the anime upscaler in front of the engines (CPU; skips without a runtime)
  target_link_libraries(anime_sr_test PRIVATE pm_kodi_engine ${CMAKE_DL_LIBS})
endif()
# pushcore (PushMPC's Windows engine) through the VLC module's bridge: its one pm_pushcore.dll target and tests
# (routes/vlc/pushcore_bridge); the route on WARP with the stub core, pushcore_route_test <stub folder>, needs no Kodi dev kit
option(PM_PUSHCORE "the pushcore route (pm_pushcore.dll in the add-on folder)" ON)
if(WIN32 AND MSVC AND PM_PUSHCORE)
  set(ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../..")
  add_subdirectory("${ROOT}/routes/vlc/pushcore_bridge" pushcore_bridge)
  find_library(FF_avutil NAMES avutil libavutil PATHS "${FFMPEG_ROOT}/lib" NO_DEFAULT_PATH NO_CMAKE_FIND_ROOT_PATH)
  if(NOT FF_avutil)
    message(FATAL_ERROR "the pushcore route needs FFmpeg's avutil: pass -DFFMPEG_ROOT=<prefix> (or -DPM_PUSHCORE=OFF)")
  endif()
  add_executable(pushcore_route_test ../../tests/e2e/kodi_pushcore_route_test.cpp src/engine/pushcore_route.cpp)
  target_include_directories(pushcore_route_test PRIVATE src/engine "${ROOT}/routes/vlc/pushcore_bridge" "${FFMPEG_ROOT}/include"
                             "${ROOT}/routes/mpv/include" "${ROOT}/engine/include")
  target_link_libraries(pushcore_route_test PRIVATE pm_kodi_engine "${FF_avutil}" d3d11 dxgi d3dcompiler)   # the engines' library as the add-on has it, pmml with it
  # its own folder with pm_pushcore.dll and FFmpeg's DLLs (the route loads them from there, as from the add-on's): a build
  # edge of its own, so a relinked pm_pushcore.dll is copied again
  set(_pct "${CMAKE_BINARY_DIR}/pctest")
  set_target_properties(pushcore_route_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${_pct}" RUNTIME_OUTPUT_DIRECTORY_RELEASE "${_pct}")
  file(GLOB _ff_dlls "${FFMPEG_ROOT}/bin/*.dll")
  file(MAKE_DIRECTORY "${_pct}")
  add_custom_command(OUTPUT "${_pct}/pm_pushcore.dll" DEPENDS pm_pushcore ${_ff_dlls}
    COMMAND "${CMAKE_COMMAND}" -E copy "$<TARGET_FILE:pm_pushcore>" ${_ff_dlls} "${_pct}" VERBATIM)
  target_sources(pushcore_route_test PRIVATE "${_pct}/pm_pushcore.dll")
  pm_test_data(pushcore_route_test TABLES route_output.txt kodi_drain_h264.mkv kodi_drain_hevc.mkv kodi_jump_up.ts kodi_jump_down.ts kodi_pause.mkv kodi_song.mp4)   # its rows (kodi-pushcore/) in pctest/data, and kodi_film_test's films
  # the add-on's own sources on a stand-in of Kodi's API (tests/kodistub), so a picture's whole way through them is tested without a dev kit: compiled once for the
  # tests beside the route test, whose folder holds the bridge and FFmpeg's DLLs. pushcore_path_test: PushMPC's core; kodi_film_test: the Vulkan engine
  add_library(pm_kodi_on_stand OBJECT src/engine/pushcore_route.cpp "${ROOT}/platform/display/display_hz.cpp")
  pm_folder_sources(pm_kodi_on_stand routes/kodi/src/*.cpp)
  target_include_directories(pm_kodi_on_stand PUBLIC "${ROOT}/tests/kodistub" src src/engine "${ROOT}/routes/vlc/pushcore_bridge" "${FFMPEG_ROOT}/include"
                             "${ROOT}/routes/mpv/include" "${ROOT}/engine/include")
  target_compile_definitions(pm_kodi_on_stand PUBLIC PM_KODI22=1 TARGET_WINDOWS)
  foreach(l avformat avcodec swscale)
    find_library(FF_${l} NAMES ${l} lib${l} PATHS "${FFMPEG_ROOT}/lib" NO_DEFAULT_PATH NO_CMAKE_FIND_ROOT_PATH)
    target_link_libraries(pm_kodi_on_stand PUBLIC "${FF_${l}}")
  endforeach()
  target_link_libraries(pm_kodi_on_stand PUBLIC pm_kodi_engine "${FF_avutil}" d3d11 dxgi d3dcompiler user32 bcrypt ws2_32 secur32 ole32)
  set(_on_stand pushcore_path_test)
  add_executable(pushcore_path_test ../../tests/e2e/kodi_path_test.cpp)
  if(PM_GPU_ON)
    list(APPEND _on_stand kodi_film_test)
    add_executable(kodi_film_test ../../tests/e2e/kodi_film_test.cpp)
  endif()
  foreach(t IN LISTS _on_stand)
    target_link_libraries(${t} PRIVATE pm_kodi_on_stand)
    set_target_properties(${t} PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${_pct}" RUNTIME_OUTPUT_DIRECTORY_RELEASE "${_pct}")
    add_dependencies(${t} pushcore_route_test)   # it puts the DLLs there
  endforeach()
endif()

if(NOT PM_BUILD_ADDON)
  return()
endif()
if(NOT EXISTS "${KODI_DEVKIT}/kodi/versions.h")
  message(FATAL_ERROR "KODI_DEVKIT must point at kodi-dev-kit/include (kodi/versions.h)")
endif()

# ---- addon.xml: the API versions come from this dev kit's versions.h, as Kodi's own AddonHelpers.cmake does it
file(STRINGS "${KODI_DEVKIT}/kodi/versions.h" _ver REGEX "^#define ADDON_(GLOBAL|INSTANCE)_VERSION_[A-Z]+(_MIN|_XML_ID)? ")
foreach(l ${_ver})
  string(REGEX MATCH "^#define (ADDON_[A-Z_]+) +\"([^\"]+)\"" _m "${l}")
  if(_m)
    set(${CMAKE_MATCH_1} "${CMAKE_MATCH_2}")
  endif()
endforeach()
set(ADDON_DEPENDS "")
set(_parts GLOBAL_VERSION_MAIN GLOBAL_VERSION_GENERAL GLOBAL_VERSION_FILESYSTEM GLOBAL_VERSION_TOOLS INSTANCE_VERSION_INPUTSTREAM INSTANCE_VERSION_VIDEOCODEC)
if(WIN32)
  list(APPEND _parts GLOBAL_VERSION_GUI)   # kodi::gui::GetHWContext (Kodi's D3D11 device, logged by the pushcore route)
endif()
foreach(part ${_parts})
  if(NOT DEFINED ADDON_${part}_XML_ID)
    message(FATAL_ERROR "versions.h has no ADDON_${part}")
  endif()
  string(APPEND ADDON_DEPENDS "\n    <import addon=\"${ADDON_${part}_XML_ID}\" minversion=\"${ADDON_${part}_MIN}\" version=\"${ADDON_${part}}\"/>")
endforeach()
string(REGEX MATCH "^[0-9]+" KODI_API_MAJOR "${ADDON_INSTANCE_VERSION_INPUTSTREAM}")
if(ADDON_INSTANCE_VERSION_VIDEOCODEC VERSION_GREATER_EQUAL 2.2.0)
  set(PM_KODI22 1)
else()
  set(PM_KODI22 0)
endif()
message(STATUS "Kodi dev kit: inputstream API ${ADDON_INSTANCE_VERSION_INPUTSTREAM}, videocodec API ${ADDON_INSTANCE_VERSION_VIDEOCODEC}")

if(WIN32)
  set(ADDON_PLATFORM windx)
  set(ADDON_LIBRARY "inputstream.pushmpc.dll")
elseif(ANDROID)
  set(ADDON_PLATFORM android)
  set(ADDON_LIBRARY "libinputstream.pushmpc.so")
elseif(APPLE)
  set(ADDON_PLATFORM osx)
  set(ADDON_LIBRARY "inputstream.pushmpc.dylib")
else()
  set(ADDON_PLATFORM linux)
  set(ADDON_LIBRARY "inputstream.pushmpc.so.${ADDON_VERSION}")
endif()

set(OUT "${CMAKE_BINARY_DIR}/addon/inputstream.pushmpc")
include("${CMAKE_CURRENT_LIST_DIR}/../../cmake/pm_names.cmake")   # the names table (PM_<id>) for the configure_file templates
configure_file(inputstream.pushmpc/addon.xml.in "${OUT}/addon.xml" @ONLY)
if(TARGET pushmpc-nvvfx-selftest)
  set_target_properties(pushmpc-nvvfx-selftest PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${OUT}")
endif()
file(COPY inputstream.pushmpc/resources inputstream.pushmpc/service.py DESTINATION "${OUT}")
file(COPY "${CMAKE_CURRENT_SOURCE_DIR}/../../LICENSE" DESTINATION "${OUT}")

# ---- FFmpeg
set(_ff_libs avformat avcodec swscale avutil)
set(FF_LINK "")
foreach(l ${_ff_libs})
  find_library(FF_${l} NAMES ${l} lib${l} PATHS "${FFMPEG_ROOT}/lib" NO_DEFAULT_PATH NO_CMAKE_FIND_ROOT_PATH)
  if(NOT FF_${l})
    message(FATAL_ERROR "FFmpeg library ${l} not found in ${FFMPEG_ROOT}/lib")
  endif()
  list(APPEND FF_LINK "${FF_${l}}")
endforeach()

add_library(inputstream.pushmpc SHARED ../../platform/display/display_hz.cpp)
pm_folder_sources(inputstream.pushmpc routes/kodi/src/*.cpp)
# Android: MediaCodec into AImageReader hardware buffers, imported into the GPU engine (src/android); the conversion
# shader is compiled by glslang at build time (-DPM_GLSLANG=<glslangValidator>); without it the zero-copy path is left
# out and FFmpeg's MediaCodec decoders (NDK mode) remain
set(PM_GLSLANG "" CACHE FILEPATH "glslangValidator for the Android conversion shader")
if(ANDROID)
  target_link_libraries(inputstream.pushmpc PRIVATE mediandk android log)
  if(PM_GLSLANG AND PM_GPU_ON)
    set(_aspv "${CMAKE_BINARY_DIR}/android_spv")
    file(MAKE_DIRECTORY "${_aspv}")
    add_custom_command(OUTPUT "${_aspv}/ahb2yuv_spv.h"
      COMMAND "${PM_GLSLANG}" -V --target-env vulkan1.2 --vn kSpv_ahb2yuv -o "${_aspv}/ahb2yuv_spv.h" "${CMAKE_CURRENT_SOURCE_DIR}/src/android/ahb2yuv.comp"
      DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/android/ahb2yuv.comp" COMMENT "glslang: ahb2yuv.comp" VERBATIM)
    target_sources(inputstream.pushmpc PRIVATE src/android/ahb_path.cpp "${_aspv}/ahb2yuv_spv.h")
    target_include_directories(inputstream.pushmpc PRIVATE "${_aspv}")
    target_compile_definitions(inputstream.pushmpc PRIVATE PM_AHB)
    # Android 8 APIs (AImageReader with usage, AImage hardware buffers): weak symbols, checked at run time
    set_source_files_properties(src/android/ahb_path.cpp PROPERTIES COMPILE_DEFINITIONS __ANDROID_UNAVAILABLE_SYMBOLS_ARE_WEAK__
                                COMPILE_OPTIONS "-Wno-unguarded-availability;-Wno-error=unguarded-availability")
    message(STATUS "Android: zero-copy MediaCodec path (hardware buffers into the GPU engine)")
  endif()
endif()
target_include_directories(inputstream.pushmpc PRIVATE "${KODI_DEVKIT}" "${FFMPEG_ROOT}/include" src src/engine)
target_compile_definitions(inputstream.pushmpc PRIVATE PM_ADDON_VERSION="${ADDON_VERSION}" PM_KODI_API_MAJOR=${KODI_API_MAJOR} PM_KODI22=${PM_KODI22})
target_link_libraries(inputstream.pushmpc PRIVATE pm_kodi_engine ${FF_LINK})
# the platform macros Kodi's own add-on build (AddonHelpers / KodiConfig) defines
if(WIN32)
  target_compile_definitions(inputstream.pushmpc PRIVATE TARGET_WINDOWS NOMINMAX _CRT_SECURE_NO_WARNINGS WIN32_LEAN_AND_MEAN)
elseif(APPLE)
  target_compile_definitions(inputstream.pushmpc PRIVATE TARGET_POSIX TARGET_DARWIN TARGET_DARWIN_OSX)
elseif(ANDROID)
  target_compile_definitions(inputstream.pushmpc PRIVATE TARGET_POSIX TARGET_LINUX TARGET_ANDROID)
else()
  target_compile_definitions(inputstream.pushmpc PRIVATE TARGET_POSIX TARGET_LINUX)
endif()
set_target_properties(inputstream.pushmpc PROPERTIES PREFIX "" OUTPUT_NAME "inputstream.pushmpc"
                      LIBRARY_OUTPUT_DIRECTORY "${OUT}" RUNTIME_OUTPUT_DIRECTORY "${OUT}")
foreach(cfg Release Debug RelWithDebInfo)
  string(TOUPPER ${cfg} CFG)
  set_target_properties(inputstream.pushmpc PROPERTIES LIBRARY_OUTPUT_DIRECTORY_${CFG} "${OUT}" RUNTIME_OUTPUT_DIRECTORY_${CFG} "${OUT}")
endforeach()
# macOS: pushmpc-vulkan-probe in the add-on folder, next to the library (engines/gpu/mac_vk_probe.h: MoltenVK's
# first instance in a process of its own; Metal can abort the process inside vkCreateInstance on some GPUs)
if(APPLE AND PM_GPU_ON)
  add_executable(pm_vk_probe "${VS}/../../engines/gpu/mac_vk_probe.c")
  target_include_directories(pm_vk_probe PRIVATE "${PMVS_VULKAN_HEADERS_DIR}/include")
  target_link_libraries(pm_vk_probe PRIVATE ${CMAKE_DL_LIBS})
  set_target_properties(pm_vk_probe PROPERTIES OUTPUT_NAME pushmpc-vulkan-probe RUNTIME_OUTPUT_DIRECTORY "${OUT}" RUNTIME_OUTPUT_DIRECTORY_RELEASE "${OUT}")
  add_dependencies(inputstream.pushmpc pm_vk_probe)
endif()
if(WIN32)
  target_link_libraries(inputstream.pushmpc PRIVATE user32 bcrypt ws2_32 secur32 ole32)
  # the pushcore route (src/engine/pushcore_route.*) with the bridge's pm_pushcore.dll (above) in the add-on folder;
  # pushcore.dll itself comes from the PushMPC install
  if(TARGET pm_pushcore)
    # a copy, as in pctest: the bridge's own tests find theirs beside them, where the bridge builds it (tests/suites.json {dir})
    add_custom_command(OUTPUT "${OUT}/pm_pushcore.dll" DEPENDS pm_pushcore COMMAND "${CMAKE_COMMAND}" -E copy "$<TARGET_FILE:pm_pushcore>" "${OUT}" VERBATIM)
    target_sources(inputstream.pushmpc PRIVATE src/engine/pushcore_route.cpp "${OUT}/pm_pushcore.dll")
    # ContentDetect on the decoder's textures there (pushcore_route.cpp): the engine module's GPU tap
    # (routes/mpv/engine/d3d11_content.h)
    target_include_directories(inputstream.pushmpc PRIVATE "${ROOT}/routes/vlc/pushcore_bridge" "${ROOT}/routes/mpv/include" "${ROOT}/engine/include")
    target_link_libraries(inputstream.pushmpc PRIVATE d3d11 dxgi d3dcompiler)
    add_dependencies(inputstream.pushmpc pm_pushcore)
    message(STATUS "pushcore route: pm_pushcore.dll in the add-on folder")
  endif()
  # FFmpeg's DLLs go next to the add-on library (Kodi loads add-ons with the add-on folder on the DLL search path)
  file(GLOB _ff_dlls "${FFMPEG_ROOT}/bin/*.dll")
  foreach(d ${_ff_dlls})
    file(COPY "${d}" DESTINATION "${OUT}")
  endforeach()
elseif(APPLE)
  target_link_libraries(inputstream.pushmpc PRIVATE "-framework CoreGraphics" "-framework CoreFoundation" "-framework CoreVideo" "-framework VideoToolbox" "-framework CoreMedia" "-framework Security" z bz2 iconv)
else()
  # FFmpeg is linked statically and kept private: Kodi itself has FFmpeg loaded, so our copy must neither export nor
  # bind to its symbols (-Bsymbolic, --exclude-libs). The C++ runtime is static too, so the library only needs libc.
  if(ANDROID)
    set_target_properties(inputstream.pushmpc PROPERTIES PREFIX "lib")   # libinputstream.pushmpc.so (Kodi's Android naming)
    target_link_options(inputstream.pushmpc PRIVATE -Wl,-Bsymbolic -Wl,--exclude-libs,ALL -Wl,--no-undefined)
  else()
    set_target_properties(inputstream.pushmpc PROPERTIES SUFFIX ".so.${ADDON_VERSION}")
    target_link_options(inputstream.pushmpc PRIVATE -static-libstdc++ -static-libgcc -Wl,-Bsymbolic -Wl,--exclude-libs,ALL -Wl,--no-undefined)
  endif()
  target_link_libraries(inputstream.pushmpc PRIVATE ${CMAKE_DL_LIBS} m)
endif()

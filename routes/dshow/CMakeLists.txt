# PushMpcFilter.ax: the PushMPC DirectShow filter (LAV Video -> PushMpcFilter (pushcore, GPU in / GPU out) -> stock MPC-VR),
# PushMpcExit.dll (fast process exit with the warm NGX core).
cmake_minimum_required(VERSION 3.24)
project(PushMpcFilter CXX RC)
include("${CMAKE_CURRENT_LIST_DIR}/../../cmake/msvc-loop-guard.cmake")   # MSVC loop optimiser bug guard (/d2NoLUR)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded")   # /MT like pushcore.dll and MPC-VR

# pushcore headers relative to this folder; the MPC Video Renderer source is the folder pinned in scripts/engine-pin.json, which
# scripts/build-pushmpc.cmd filter fetches and checks (scripts/engine-sdks.ps1) and passes as PUSHMPC_MPCVR_DIR.
set(PUSHMPC_CORE_INCLUDE "${CMAKE_SOURCE_DIR}/../../engine/include" CACHE PATH "pushcore ABI headers")
set(PUSHMPC_MPCVR_DIR "" CACHE PATH "MPC Video Renderer source at the pinned commit (BaseClasses, ID3DVideoMemoryConfiguration.h, IMediaSideData.h)")
if(NOT EXISTS "${PUSHMPC_MPCVR_DIR}/external/BaseClasses")
    message(FATAL_ERROR "PUSHMPC_MPCVR_DIR ('${PUSHMPC_MPCVR_DIR}') has no external/BaseClasses: build with scripts/build-pushmpc.cmd filter, which passes the pinned MPC Video Renderer folder")
endif()
set(BASECLASSES_DIR "${PUSHMPC_MPCVR_DIR}/external/BaseClasses")
file(GLOB BASECLASSES_SRC "${BASECLASSES_DIR}/*.cpp")
list(FILTER BASECLASSES_SRC EXCLUDE REGEX "stdafx\\.cpp$")
include("${CMAKE_CURRENT_LIST_DIR}/../../cmake/pm_data_root.cmake")   # pm_data_root.h's Windows bodies, linked by every target here
add_library(baseclasses STATIC ${BASECLASSES_SRC})
target_include_directories(baseclasses PUBLIC "${BASECLASSES_DIR}")
target_compile_definitions(baseclasses PUBLIC UNICODE _UNICODE NOMINMAX WIN64 _WIN64 _CRT_SECURE_NO_WARNINGS)
target_compile_options(baseclasses PRIVATE /W0 /wd4996)

add_library(PushMpcFilter SHARED src/PushMpcFilter.def src/PushMpcFilter.rc)
pm_folder_sources(PushMpcFilter routes/dshow/src/*.cpp)
# the .ax and PushMpcExit.dll go to <build tree>/bin (one build tree per branch tip, scripts/build-pushmpc.cmd filter); the
# build stamp (scripts/build-stamp.ps1) is the version resource's VALUE "BuildStamp" through build_stamp.h
set(PUSHMPC_FILTER_BIN_DIR "${CMAKE_BINARY_DIR}/bin")
include("${CMAKE_SOURCE_DIR}/../../cmake/build-stamp.cmake")
set_target_properties(PushMpcFilter PROPERTIES SUFFIX ".ax" RUNTIME_OUTPUT_DIRECTORY "${PUSHMPC_FILTER_BIN_DIR}"
    RUNTIME_OUTPUT_DIRECTORY_RELEASE "${PUSHMPC_FILTER_BIN_DIR}")
target_include_directories(PushMpcFilter PRIVATE "${PUSHMPC_CORE_INCLUDE}" "${PUSHMPC_MPCVR_DIR}/Include" "${PUSHMPC_MPCVR_DIR}/Source" "${CMAKE_BINARY_DIR}")
# /Z7: debug info in the objects (the linker still writes the PDB), so the compiler cache can store them
target_compile_options(PushMpcFilter PRIVATE /W3 /EHsc /O2 /Z7 /utf-8)
include("${CMAKE_SOURCE_DIR}/../../engine/shaders/d3d11.cmake")
pm_d3d11_shaders(PushMpcFilter filter_output)
target_link_options(PushMpcFilter PRIVATE /DEBUG /OPT:REF /PDBALTPATH:%_PDB%)  # only the PDB file name in the binary, no build path
target_link_libraries(PushMpcFilter PRIVATE baseclasses strmiids winmm avrt version d3d11 dxgi dxguid advapi32 ole32 oleaut32 user32 shell32 uuid comctl32 bcrypt gdi32)

# LAV Video's settings interface (scripts/lav-pin.json): the double-rate deinterlacer for files measured interlaced. The
# pinned header is fetched (its SHA-256 must match), unless -DPUSHMPC_LAV_INCLUDE=<dir> names a folder that has it. A filter
# without it does not come about: it would leave interlaced files alone and say so to nobody.
set(PUSHMPC_LAV_INCLUDE "" CACHE PATH "a folder with LAVVideoSettings.h")
if(NOT PUSHMPC_LAV_INCLUDE)
  pm_read(_lav "${CMAKE_SOURCE_DIR}/../../scripts/lav-pin.json")
  string(JSON _lav_repo GET "${_lav}" repository)
  string(JSON _lav_tag GET "${_lav}" tag)
  string(JSON _lav_path GET "${_lav}" path)
  string(JSON _lav_sha GET "${_lav}" sha256)
  set(_lav_dir "${CMAKE_BINARY_DIR}/lav-include")
  file(DOWNLOAD "https://raw.githubusercontent.com/${_lav_repo}/${_lav_tag}/${_lav_path}" "${_lav_dir}/LAVVideoSettings.h" STATUS _lav_st)
  list(GET _lav_st 0 _lav_rc)
  if(NOT _lav_rc EQUAL 0)
    message(FATAL_ERROR "LAVVideoSettings.h (${_lav_repo} ${_lav_tag}): download failed: ${_lav_st}")
  endif()
  file(SHA256 "${_lav_dir}/LAVVideoSettings.h" _lav_got)
  if(NOT _lav_got STREQUAL _lav_sha)
    message(FATAL_ERROR "LAVVideoSettings.h (${_lav_repo} ${_lav_tag}): SHA-256 ${_lav_got}, scripts/lav-pin.json pins ${_lav_sha}")
  else()
    message(STATUS "PushMpcFilter: LAVVideoSettings.h fetched (${_lav_repo} ${_lav_tag}), SHA-256 ${_lav_got} matches scripts/lav-pin.json")
    set(PUSHMPC_LAV_INCLUDE "${_lav_dir}")
  endif()
endif()
if(NOT EXISTS "${PUSHMPC_LAV_INCLUDE}/LAVVideoSettings.h")
  message(FATAL_ERROR "PushMpcFilter: no LAVVideoSettings.h in ${PUSHMPC_LAV_INCLUDE}")
endif()
target_include_directories(PushMpcFilter PRIVATE "${PUSHMPC_LAV_INCLUDE}")
message(STATUS "PushMpcFilter: LAV Video's settings interface from ${PUSHMPC_LAV_INCLUDE}")

# The image model behind ContentDetect (pushmpc/content_model.h): pmml (../../pmml)
include("${CMAKE_SOURCE_DIR}/../../pmml/pmml.cmake")
pm_pmml(TOOLS)
pm_image_model(PushMpcFilter)

# PushMpcExit.dll: skips the DLL detach handlers of an exiting process (platform/os/exit_first.h); deployed next to the .ax, where every module finds it
include("${CMAKE_CURRENT_LIST_DIR}/../../cmake/exit_first.cmake")
pm_exit_first()
set_target_properties(PushMpcExit PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${PUSHMPC_FILTER_BIN_DIR}" RUNTIME_OUTPUT_DIRECTORY_RELEASE "${PUSHMPC_FILTER_BIN_DIR}")

# The on-screen status box as PNGs (P814b): the painter, the filter's layer and its shaders, offscreen (no window)
add_executable(osd_picture tools/osd_picture.cpp)
set_target_properties(osd_picture PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}" RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_BINARY_DIR}")
target_compile_definitions(osd_picture PRIVATE UNICODE _UNICODE NOMINMAX PM_ENGINE_PIN="${CMAKE_CURRENT_SOURCE_DIR}/../../scripts/engine-pin.json")   # OSD-M2: the versions' one home
target_compile_options(osd_picture PRIVATE /W3 /EHsc /O2 /utf-8)
target_link_libraries(osd_picture PRIVATE user32 gdi32 ole32 windowscodecs dxgi version d3d11)
pm_d3d11_shaders(osd_picture VS PS_RGB CS_RGB2Y416)

# A property page as a PNG off screen (VRR-W7): the page template from the built filter (resources only), a fixture, WM_PRINT;
# hidden parent, never shown. Layout checks (text that does not fit, overlaps) and the pictures for rebuild row b07
add_executable(page_picture tools/page_picture.cpp)
set_target_properties(page_picture PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}" RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_BINARY_DIR}")
target_compile_definitions(page_picture PRIVATE UNICODE _UNICODE NOMINMAX)
target_compile_options(page_picture PRIVATE /W3 /EHsc /O2 /utf-8)
target_link_libraries(page_picture PRIVATE user32 gdi32 ole32 comctl32 windowscodecs)

# NVIDIA G-SYNC windowed writer test host (NvGsyncApply / State / Restore, driver profile dump/export; headless). Built
# with every filter target (CI too) as a test target: never packaged (output stays in the build tree, not its bin
# folder; packaging copies PushMpcFilter.ax and PushMpcExit.dll by name)
add_executable(nv_gsync_test tools/nv_gsync_test.cpp)
set_target_properties(nv_gsync_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}" RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_BINARY_DIR}")
target_compile_definitions(nv_gsync_test PRIVATE UNICODE _UNICODE NOMINMAX)
target_compile_options(nv_gsync_test PRIVATE /W3 /EHsc /O2 /utf-8)
target_link_libraries(nv_gsync_test PRIVATE user32 advapi32 shell32)

# ContentDetect (pushmpc/content_detect.h): what the picture is, interlacing and the frame interval, measured in the
# picture and the timestamps (synthetic clips, replay of measured feature traces; CPU only)
add_executable(content_test tools/content_test.cpp)
set_target_properties(content_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}" RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_BINARY_DIR}")
target_include_directories(content_test PRIVATE "${PUSHMPC_CORE_INCLUDE}")
target_compile_options(content_test PRIVATE /W3 /EHsc /O2 /utf-8)

# Held-frame re-timing on the pushcore route (logic/picture/HeldFrames.h, PushCoreHeld.h): the rules, the GPU test pass on
# WARP with a synthetic animation clip on twos and threes, and the output spacing (no GPU needed)
add_executable(held_test tools/held_test.cpp)
set_target_properties(held_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}" RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_BINARY_DIR}")
target_include_directories(held_test PRIVATE "${CMAKE_SOURCE_DIR}/../../engine/src" "${CMAKE_SOURCE_DIR}/../.." "${PUSHMPC_CORE_INCLUDE}")
target_compile_definitions(held_test PRIVATE UNICODE _UNICODE NOMINMAX)
target_compile_options(held_test PRIVATE /W3 /EHsc /O2 /utf-8)
pm_d3d11_shaders(held_test held_test hold)
target_link_libraries(held_test PRIVATE d3d11 dxgi)

# pushcore's CPU fence waits (engine/src/FenceWait.h, P71): a stale wake of the shared event never lets an allocator be
# reset before its fence value; a removed device ends the wait within slices (fake fence + a real D3D12 fence on WARP)
add_executable(fence_wait_test tools/fence_wait_test.cpp)
set_target_properties(fence_wait_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}" RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_BINARY_DIR}")
target_include_directories(fence_wait_test PRIVATE "${CMAKE_SOURCE_DIR}/../../engine/src")
target_compile_definitions(fence_wait_test PRIVATE UNICODE _UNICODE NOMINMAX)
target_compile_options(fence_wait_test PRIVATE /W3 /EHsc /O2 /utf-8)
target_link_libraries(fence_wait_test PRIVATE d3d12 dxgi)

# The settings reload (src/PushMpcReload.h, CPushMpcFilter::DoReload) against a stub pushcore API whose reload / close
# are slow, blocked or hang beside each other (F-T1): frames keep flowing, Stop returns in bound (CPU only)
add_executable(reload_test tools/reload_test.cpp "${PM_REPO_ROOT}/routes/dshow/src/config.cpp")   # config.cpp: the settings read (UserSettings)
set_target_properties(reload_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}" RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_BINARY_DIR}")
target_include_directories(reload_test PRIVATE "${PUSHMPC_CORE_INCLUDE}" "${CMAKE_SOURCE_DIR}/src")
target_compile_definitions(reload_test PRIVATE UNICODE _UNICODE NOMINMAX)
target_compile_options(reload_test PRIVATE /W3 /EHsc /O2 /utf-8)
target_link_libraries(reload_test PRIVATE pm_data_root)   # config.cpp reads the registry

# The log rotation (src/PushMpcLogs.h): per-process engine logs kept with their sessions, count / size bounds (CPU only)
add_executable(logs_test tools/logs_test.cpp)
set_target_properties(logs_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}" RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_BINARY_DIR}")
target_include_directories(logs_test PRIVATE "${CMAKE_SOURCE_DIR}/src")
target_compile_definitions(logs_test PRIVATE UNICODE _UNICODE NOMINMAX)
target_compile_options(logs_test PRIVATE /W3 /EHsc /O2 /utf-8)

# Live check of the late reload take-over (needs the GPU and an installed MPC Video Renderer; run only through
# tools/late_reload_live.ps1, holding the GPU lock): loads bin\PushMpcFilter.ax directly, no registration
add_executable(late_reload_host tools/late_reload_host.cpp)
set_target_properties(late_reload_host PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}" RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_BINARY_DIR}")
target_compile_definitions(late_reload_host PRIVATE UNICODE _UNICODE NOMINMAX)
target_compile_options(late_reload_host PRIVATE /W3 /EHsc /O2 /utf-8)
target_link_libraries(late_reload_host PRIVATE strmiids ole32 user32 advapi32 shell32)

# Offscreen host for test runs on real files (tools/sink_host.cpp): the build's filter (no registration) into a sink
# renderer of its own that draws nothing and opens no window; with a side trace file it records the filter's side data.
# Run it only through tools/sink_host_run.ps1 (backs up and puts back the registry key and the filter's logs folder).
add_executable(sink_host tools/sink_host.cpp)
set_target_properties(sink_host PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}" RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_BINARY_DIR}")
target_include_directories(sink_host PRIVATE "${PUSHMPC_MPCVR_DIR}/Include")
target_compile_options(sink_host PRIVATE /W3 /EHsc /O2 /utf-8)
target_link_libraries(sink_host PRIVATE baseclasses strmiids winmm ole32 oleaut32 user32 advapi32 shell32 uuid)

# The filter in a graph of its own on the stub core: a call that does not come back, a device that goes, the film's end (tests/e2e/filter_film_test.cpp); no window
add_executable(filter_film_test "${PM_REPO_ROOT}/tests/e2e/filter_film_test.cpp")
set_target_properties(filter_film_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}" RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_BINARY_DIR}")
target_include_directories(filter_film_test PRIVATE "${PUSHMPC_MPCVR_DIR}/Include")
target_compile_options(filter_film_test PRIVATE /W3 /EHsc /O2 /utf-8)
target_link_libraries(filter_film_test PRIVATE baseclasses strmiids winmm ole32 oleaut32 user32 advapi32 shell32 uuid d3d11 d3d12 dxgi)
include("${PM_REPO_ROOT}/cmake/test_data.cmake")
pm_test_data(filter_film_test TABLES streams.txt)

# The pass-through's CPU conversions (src/PushMpcPassConvert.h: YUY2, RGB32 for renderers that refuse NV12 / P010)
add_executable(pass_convert_test tools/pass_convert_test.cpp)
set_target_properties(pass_convert_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}" RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_BINARY_DIR}")
target_include_directories(pass_convert_test PRIVATE "${CMAKE_SOURCE_DIR}/src" "${PUSHMPC_CORE_INCLUDE}" "${PUSHMPC_MPCVR_DIR}/Include")   # + PushMpcHdrOut.h
target_compile_options(pass_convert_test PRIVATE /W3 /EHsc /O2 /utf-8)

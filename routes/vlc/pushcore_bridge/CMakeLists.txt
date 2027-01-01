# pm_pushcore.dll (MSVC, Windows x64): pushcore for the VLC module. Next to libpushmpc_plugin.dll; the module loads it
# at run time and falls back to the portable engine when it or pushcore.dll is missing.
cmake_minimum_required(VERSION 3.20)
project(pm_pushcore CXX)
include("${CMAKE_CURRENT_LIST_DIR}/../../../cmake/msvc-loop-guard.cmake")   # MSVC loop optimiser bug guard (/d2NoLUR)
if(NOT MSVC)
  message(FATAL_ERROR "pm_pushcore is built with MSVC (pushcore host uses structured exception handling)")
endif()
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded")   # static CRT: one self-contained DLL
set(ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../..")
include("${CMAKE_CURRENT_LIST_DIR}/../../../cmake/pm_data_root.cmake")   # pm_data_root.h's Windows bodies, linked by every target here
add_library(pm_pushcore SHARED pm_pushcore.cpp "${ROOT}/routes/vapoursynth/src/corehost.cpp")
pm_folder_sources(pm_pushcore routes/vlc/pushcore_bridge/*.cpp EXCEPT pm_pc_zc_test pm_pc_abi_test pm_pcsr_test)
target_include_directories(pm_pushcore PRIVATE . "${ROOT}/routes/vapoursynth/src" "${ROOT}/routes/dshow/src" "${ROOT}/engine/include" "${ROOT}/routes/mpv/include")
target_compile_definitions(pm_pushcore PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
target_compile_options(pm_pushcore PRIVATE /W3 /EHsc /O2 /utf-8)
target_link_libraries(pm_pushcore PRIVATE d3d11 dxgi d3dcompiler user32 advapi32 shell32 ole32)
# ContentDetect's image model on the player's textures (../../mpv/engine/content_tap.h), through pmml as on every route. pmml's DirectML
# is not asked for here: a player that opens a film gets no d3d12.dll from it. ONNX Runtime comes with the first picture that is measured
include("${ROOT}/pmml/pmml.cmake")
pm_image_model(pm_pushcore LATE)
include("${ROOT}/engine/shaders/d3d11.cmake")
pm_d3d11_shaders(pm_pushcore sdr_curve colour_vision)   # the picture that stands in (pm_stand_pass.h)
include("${ROOT}/cmake/build-stamp.cmake")
pushmpc_build_stamp(pm_pushcore)

# the zero-copy path on WARP with the stub core (CI): pm_pc_zc_test <pm_pushcore.dll> <stub folder>
add_executable(pm_pc_zc_test pm_pc_zc_test.cpp)
target_compile_definitions(pm_pc_zc_test PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
target_compile_options(pm_pc_zc_test PRIVATE /W3 /EHsc /O2 /utf-8)
target_link_libraries(pm_pc_zc_test PRIVATE d3d11)

# the configuration ABI (ABI 2 callers, ABI 3 sizes, upscaler, updates) on WARP with the stub core (PUSHCORE_STUB_SR):
# pm_pc_abi_test <pm_pushcore.dll> <stub folder> <scratch folder>
add_executable(pm_pc_abi_test pm_pc_abi_test.cpp)
target_compile_definitions(pm_pc_abi_test PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
target_compile_options(pm_pc_abi_test PRIVATE /W3 /EHsc /O2 /utf-8)
target_include_directories(pm_pc_abi_test PRIVATE "${ROOT}/engine/include")
target_link_libraries(pm_pc_abi_test PRIVATE d3d11)

# the Direct3D 11 output's pushcore upscaler (pm_pcsr_core.h) sharing the core with the filter, Auto's switch and the draw,
# on WARP with the stub core: pm_pcsr_test <pm_pushcore.dll> <stub folder> <scratch folder>
add_executable(pm_pcsr_test pm_pcsr_test.cpp)
target_compile_definitions(pm_pcsr_test PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
target_compile_options(pm_pcsr_test PRIVATE /W3 /EHsc /O2 /utf-8)
target_include_directories(pm_pcsr_test PRIVATE . "${ROOT}/engine/include" "${ROOT}/routes/kodi/src/engine")
target_link_libraries(pm_pcsr_test PRIVATE d3d11)

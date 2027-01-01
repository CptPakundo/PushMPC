# PushMPC: PushFPS's enhancement graph as a library for an MPC-HC filter.
# Built inside PushFPS's CMake tree (it needs veyra_engine): configure PushFPS with
#   -DPUSHMPC_SOURCE_DIR=<this folder>
include("${CMAKE_CURRENT_LIST_DIR}/../cmake/pm_data_root.cmake")   # pm_data_root.h's Windows bodies, linked by every target here
add_library(pushcore STATIC src/PushCore.cpp include/pushmpc/PushCore.h)
target_compile_features(pushcore PUBLIC cxx_std_20)
target_compile_options(pushcore PRIVATE /utf-8)
target_include_directories(pushcore PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include PRIVATE ${FFMPEG_INCLUDE_DIRS})
target_link_libraries(pushcore PUBLIC veyra_engine)

# Veyra's two folder defines are read by its tools and tests alone, but its libraries hand them to all that link them. Each names this checkout, so the compiler
# cache had to run the preprocessor to see that they change nothing: a library has them no more, a program that sets them itself keeps them
get_property(_all DIRECTORY "${CMAKE_SOURCE_DIR}" PROPERTY BUILDSYSTEM_TARGETS)
foreach(_t ${_all})
  get_target_property(_type ${_t} TYPE)
  if(_type STREQUAL "STATIC_LIBRARY")
    foreach(_p COMPILE_DEFINITIONS INTERFACE_COMPILE_DEFINITIONS)
      get_target_property(_d ${_t} ${_p})
      if(_d MATCHES "VEYRA_(PROJECT_ROOT|SHADER_DIR)=")
        list(FILTER _d EXCLUDE REGEX "^VEYRA_(PROJECT_ROOT|SHADER_DIR)=")
        set_target_properties(${_t} PROPERTIES ${_p} "${_d}")
      endif()
    endforeach()
  endif()
endforeach()

# the engine's parts (modules/): their DLLs in modules/<id> beside pushcore.dll, their base side in every binary with the pipeline
include("${CMAKE_CURRENT_LIST_DIR}/../cmake/build-stamp.cmake")   # PUSHMPC_STAMP_H, pushmpc_build_stamp, pm_read
set(PM_PARTS_DIR "${CMAKE_CURRENT_BINARY_DIR}/modules")
add_subdirectory(modules "${CMAKE_BINARY_DIR}/pm_parts")
target_link_libraries(veyra_pipeline PUBLIC pm_methods)

add_executable(pushcore_harness tools/pushcore_harness.cpp)
target_compile_features(pushcore_harness PRIVATE cxx_std_20)
target_compile_options(pushcore_harness PRIVATE /utf-8)
target_include_directories(pushcore_harness PRIVATE ${FFMPEG_INCLUDE_DIRS})
target_link_libraries(pushcore_harness PRIVATE pushcore ${FFMPEG_LIBRARIES})
target_link_options(pushcore_harness PRIVATE /STACK:8388608)

# pushcore.dll: GPU-in, GPU-out core behind the C ABI (include/pushmpc/pushcore_abi.h).
# Static CRT (/MT) like the rest of the tree; loaded by full path from the PushFPS folder.
# The engine version this core is built against (Veyra x.y.z, from the engine tree's display version) goes into the DLL's
# version resource: "EngineVersion" and "EngineName" ("Veyra x.y.z with PushMPC changes"). The staging step names the core
# "<PushMPC version>+veyra<x.y.z>" from it. "PushFPSVersion" keeps the same number for older readers.
string(REGEX MATCH "^[0-9]+\\.[0-9]+\\.[0-9]+" PUSHMPC_ENGINE_VERSION "${VEYRA_DISPLAY_VERSION}")
if(NOT PUSHMPC_ENGINE_VERSION)
  set(PUSHMPC_ENGINE_VERSION "0.0.0")
endif()
set(PUSHMPC_ENGINE_NAME "Veyra ${PUSHMPC_ENGINE_VERSION} with PushMPC changes")
string(REPLACE "." "," PUSHMPC_VER_COMMA "${PUSHMPC_ENGINE_VERSION},0")
set(PUSHMPC_ABI 3)
# what this core is built with (version resource "PushCoreFeatures"): "nvof" when the NVIDIA Optical Flow SDK headers were
# found (the same test as PushFPS's veyra_nvof target), else "no-nvof" (NVIDIA VFG cannot start; release.yml refuses it)
if(VEYRA_NVOF_SDK_ROOT AND EXISTS "${VEYRA_NVOF_SDK_ROOT}/NvOFInterface/nvOpticalFlowCommon.h")
  set(PUSHMPC_FEATURES "nvof")
else()
  set(PUSHMPC_FEATURES "no-nvof")
endif()
execute_process(COMMAND git -C ${CMAKE_SOURCE_DIR} rev-parse --short=7 HEAD OUTPUT_VARIABLE PUSHMPC_PUSHFPS_COMMIT
                OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
configure_file(res/pushcore.rc.in ${CMAKE_CURRENT_BINARY_DIR}/pushcore.rc @ONLY)
add_library(pushcore_dll SHARED src/PushCoreGpu.cpp src/PushCoreDlssgPort.cpp src/PushCoreDlssgPort.h src/PushCoreDeband.h src/PushCoreAnimeSr.h include/pushmpc/pushcore_abi.h ${CMAKE_CURRENT_BINARY_DIR}/pushcore.rc
            src/PushCoreZludaVsr.cpp src/PushCoreZludaVsr.h src/ZludaVsrClient.h include/pushmpc/zluda_vsr.h include/pushmpc/worker_life.h)
pm_folder_sources(pushcore_dll engine/src/*.cpp engine/src/stages/*.cpp EXCEPT PushCore pm_data_root method_host installed_parts PushCoreXefg PushCoreXessSr PushCoreXessStub)
set_target_properties(pushcore_dll PROPERTIES OUTPUT_NAME pushcore ARCHIVE_OUTPUT_NAME pushcore_import)
include(shaders/d3d11.cmake)
pm_d3d11_shaders(pushcore_dll deband held_test hold source_repair grain_merge grain_align grain_seed grain_back sdr_curve colour_vision)
target_compile_features(pushcore_dll PRIVATE cxx_std_20)
target_compile_options(pushcore_dll PRIVATE /utf-8)
target_include_directories(pushcore_dll PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include ${CMAKE_CURRENT_BINARY_DIR} ${FFMPEG_INCLUDE_DIRS})
target_link_libraries(pushcore_dll PRIVATE veyra_engine ${FFMPEG_LIBRARIES} d3d11 d3d12 dxgi)
# Vendor self-tests (pushcore_selfTest; PushCoreSelfTest.h: each method registers its own test and feature bits) and their
# test tool (CI on WARP, testers on hardware: tests/intel-selftest-manual.ps1)
target_sources(pushcore_dll PRIVATE src/PushCoreSelfTest.cpp src/PushCoreSelfTest.h)
add_executable(pushcore_selftest tools/pushcore_selftest.cpp)
target_compile_features(pushcore_selftest PRIVATE cxx_std_20)
target_compile_options(pushcore_selftest PRIVATE /utf-8)
target_include_directories(pushcore_selftest PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
# the anime upscalers' TensorRT-RTX zero copy: the CUDA driver API types (nvcuda.dll is loaded at run time)
if(VEYRA_CUDA_DRIVER_INCLUDE_DIR)
  target_include_directories(pushcore_dll PRIVATE "${VEYRA_CUDA_DRIVER_INCLUDE_DIR}")
endif()
# anime upscalers (src/PushCoreAnimeSr.h): pmml, which the engine patch adds to the tree
target_link_libraries(pushcore_dll PRIVATE pmml)

# GPU harness: loads pushcore.dll by path, decodes with D3D11VA on its own D3D11 device (as LAV does),
# feeds the textures in and "presents" the outputs in D3D11. FFmpeg is delay-loaded so the
# exe can run from anywhere: it resolves to the PushFPS folder's DLLs that pushcore.dll pulled in.
add_executable(pushcore_gpu_harness tools/pushcore_gpu_harness.cpp)
target_compile_features(pushcore_gpu_harness PRIVATE cxx_std_20)
target_compile_options(pushcore_gpu_harness PRIVATE /utf-8)
target_include_directories(pushcore_gpu_harness PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include ${CMAKE_CURRENT_SOURCE_DIR}/.. ${FFMPEG_INCLUDE_DIRS})
target_link_libraries(pushcore_gpu_harness PRIVATE ${FFMPEG_LIBRARIES} d3d11 d3d12 dxgi windowscodecs ole32 delayimp)
target_link_options(pushcore_gpu_harness PRIVATE /DELAYLOAD:avformat-63.dll /DELAYLOAD:avcodec-63.dll
  /DELAYLOAD:avutil-61.dll /DELAYLOAD:avfilter-12.dll /DELAYLOAD:swscale-10.dll /DELAYLOAD:swresample-7.dll)
# The runtime files each GPU test program needs, placed in its run folder (its exe's folder) from the deps this build uses,
# so a GPU run needs no copied stage folder and no PATH: one row per file set, <program> <folder below its exe> <target of
# this build, or [[${<source variable>}<glob below it>]]: a source variable that is empty or not found stages nothing>. The harness (run folder beside pushcore.dll, its --pushfps default): FFmpeg from VEYRA_FFMPEG_ROOT,
# the libdovi runtime the engine's configure found (VEYRA_LIBDOVI_RUNTIME), the FidelityFX DLLs in PUSHMPC_FFX_RUNTIME_DIR
# (runtime-pins.json FidelityFX). The AMD NR graph test (run in its folder): the FFmpeg DLLs it imports and the build's two
# fake lmxxf runtimes in runtime\amd-nr, where its graph looks (runtime\nvidia\..\amd-nr); never a real runtime; its RIFE
# cut-guard rows: runtime\rife (ONNX Runtime, DirectML, the RIFE models) from the runtime pin the caller names
# (PUSHMPC_ENGINE_RUNTIME = <pin>\runtime; unset: the rows skip with their reason).
set(_pm_test_runtime
  pushcore_gpu_harness     .                            [[${VEYRA_FFMPEG_ROOT}/bin/av*.dll]]
  pushcore_gpu_harness     .                            [[${VEYRA_FFMPEG_ROOT}/bin/sw*.dll]]
  pushcore_gpu_harness     .                            [[${VEYRA_LIBDOVI_RUNTIME}]]
  pushcore_gpu_harness     runtime_local/amd/fidelityfx [[${PUSHMPC_FFX_RUNTIME_DIR}/amd_fidelityfx_*_dx12.dll]]
  veyra_amd_nr_graph_tests .                            [[${VEYRA_FFMPEG_ROOT}/bin/avutil-*.dll]]
  veyra_amd_nr_graph_tests .                            [[${VEYRA_FFMPEG_ROOT}/bin/swscale-*.dll]]
  veyra_amd_nr_graph_tests runtime_local/amd/fidelityfx [[${PUSHMPC_FFX_RUNTIME_DIR}/amd_fidelityfx_*_dx12.dll]]
  veyra_amd_nr_graph_tests runtime/amd-nr               veyra_lmxxf_fake_runtime
  veyra_amd_nr_graph_tests runtime/amd-nr               veyra_lmxxf_fake_original_runtime
  veyra_amd_nr_graph_tests runtime/rife                 [[${PUSHMPC_ENGINE_RUNTIME}/rife/*]])
set(_pm_programs)
while(_pm_test_runtime)
  list(POP_FRONT _pm_test_runtime _t _sub _f)
  if(NOT TARGET ${_t})
    continue()
  endif()
  set(_files)
  if(TARGET ${_f})
    set(_files "$<TARGET_FILE:${_f}>")
    list(APPEND _pm_deps_${_t} ${_f})
  else()
    string(REGEX MATCH "^\\$\\{([A-Za-z0-9_]+)\\}" _v "${_f}")   # the row's source variable
    set(_v "${${CMAKE_MATCH_1}}")
    if(NOT _v)   # its truth: empty or <VAR>-NOTFOUND (a find_file result) stages nothing
      message(STATUS "Runtime files: ${_t} ${_sub} stages nothing, ${CMAKE_MATCH_1} is not set")
      continue()
    endif()
    string(CONFIGURE "${_f}" _f)
    file(GLOB _files "${_f}")
  endif()
  if(_files)
    list(APPEND _pm_programs ${_t})
    list(APPEND _pm_cp_${_t} COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:${_t}>/${_sub}"
      COMMAND ${CMAKE_COMMAND} -E copy_if_different ${_files} "$<TARGET_FILE_DIR:${_t}>/${_sub}")
  endif()
endwhile()
list(REMOVE_DUPLICATES _pm_programs)
foreach(_t IN LISTS _pm_programs)
  add_custom_target(${_t}_runtime ${_pm_cp_${_t}})
  add_dependencies(${_t} ${_t}_runtime)
  if(_pm_deps_${_t})
    add_dependencies(${_t}_runtime ${_pm_deps_${_t}})
  endif()
endforeach()
# the engine's own GPU test programs lie one folder above pushcore.dll: they get every part beside them, copied once for all of them
add_custom_target(pm_parts_for_tests ${CMAKE_COMMAND} -E copy_directory "${PM_PARTS_DIR}" "${CMAKE_BINARY_DIR}/modules")
add_dependencies(pm_parts_for_tests pm_parts)
foreach(_t veyra_vfg_gpu_tests veyra_pushmpc_dmlvfg_gpu_tests veyra_vfg_amd_dml_tests veyra_amd_nr_graph_tests veyra_lmxxf_nr_tests)
  if(TARGET ${_t})
    add_dependencies(${_t} pm_parts_for_tests)
  endif()
endforeach()

# G10: Intel XeSS frame generation (headless swap chain) and XeSS SR need the XeSS SDK headers (PushFPS's VEYRA_XESS_ROOT,
# fetched by release.yml); without them pushcore builds and reports both as "built without the Intel XeSS SDK"
# (PushCoreXessStub.cpp).
if(VEYRA_XESS_ROOT AND EXISTS "${VEYRA_XESS_ROOT}/inc/xess_fg/xefg_swapchain_d3d12.h" AND EXISTS "${VEYRA_XESS_ROOT}/inc/xess/xess_d3d12.h")
  target_sources(pushcore_dll PRIVATE src/PushCoreXefg.cpp src/PushCoreXessSr.cpp)
  target_include_directories(pushcore_dll PRIVATE "${VEYRA_XESS_ROOT}/inc")
else()
  target_sources(pushcore_dll PRIVATE src/PushCoreXessStub.cpp)
  message(STATUS "pushcore: XeSS SDK headers not found (VEYRA_XESS_ROOT): XeFG and XeSS SR are built as unavailable")
endif()
target_sources(pushcore_dll PRIVATE src/PushCoreXess.h src/PushCoreXessCaps.cpp)
target_link_libraries(pushcore_dll PRIVATE bcrypt wintrust crypt32 version)

# Test tool: edits a COPY of a PushFPS chain session (multiplier, SR/FG switches) the way PushFPS saves it,
# for the renderer's live-reload test. Never point it at the user's own data folder.
add_executable(pushcore_session_edit tools/pushcore_session_edit.cpp)
target_compile_features(pushcore_session_edit PRIVATE cxx_std_20)
target_compile_options(pushcore_session_edit PRIVATE /utf-8)
target_include_directories(pushcore_session_edit PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include ${FFMPEG_INCLUDE_DIRS})
target_link_libraries(pushcore_session_edit PRIVATE veyra_engine ${FFMPEG_LIBRARIES})

# Test tool: PushFlow end to end on a D3D12 device (WARP on CI) with the network on DirectML or on pmml
# (VEYRA_PUSHFLOW_PMML), the generated frame read back for a pixel comparison (.github/workflows/release.yml).
add_executable(pushflow_pmml_check tools/pushflow_pmml_check.cpp)
target_compile_features(pushflow_pmml_check PRIVATE cxx_std_20)
target_compile_options(pushflow_pmml_check PRIVATE /utf-8)
target_include_directories(pushflow_pmml_check PRIVATE ${FFMPEG_INCLUDE_DIRS})
target_link_libraries(pushflow_pmml_check PRIVATE veyra_engine ${FFMPEG_LIBRARIES} d3d12 dxgi)

# Test tool: the engine's HUD Lock passes on WARP against the plain C++ rule (pushmpc/hud_lock.h) (intel-video.yml).
add_executable(hud_lock_pass_test ../tests/e2e/hud_lock_pass_test.cpp ../tests/contract/logic_test.cpp)   # + the one test runner
target_compile_features(hud_lock_pass_test PRIVATE cxx_std_20)
target_compile_options(hud_lock_pass_test PRIVATE /utf-8)
target_include_directories(hud_lock_pass_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include ${FFMPEG_INCLUDE_DIRS})
target_link_libraries(hud_lock_pass_test PRIVATE veyra_engine ${FFMPEG_LIBRARIES} d3d12 dxgi)
add_dependencies(hud_lock_pass_test veyra_shader_push_hud_lock_update veyra_shader_push_hud_lock_compose veyra_shader_pushmpc_hud_count)

# Test tool: the egress's boundary contract (engine/src/stages/egress.h) on a fake graph view, no device.
add_executable(egress_contract_test ../tests/e2e/egress_contract_test.cpp ../tests/e2e/method_host_test.cpp ../tests/e2e/ngx_file_test.cpp ../tests/e2e/graph_turn_test.cpp ../tests/e2e/amd_part_test.cpp ../tests/e2e/amd_nr_part_test.cpp ../tests/e2e/installed_parts_test.cpp ../tests/e2e/grain_exec_test.cpp ../tests/e2e/cut_guard_test.cpp ../tests/e2e/film_range_test.cpp ../tests/contract/logic_test.cpp ${CMAKE_CURRENT_SOURCE_DIR}/../engine/src/stages/egress.cpp ${CMAKE_CURRENT_SOURCE_DIR}/../engine/src/stages/grain_exec.cpp
  ${CMAKE_CURRENT_SOURCE_DIR}/../engine/src/stages/outflow.cpp)   # Intel VPL through Outflow::Vpl (a fake here), no shaders
target_compile_features(egress_contract_test PRIVATE cxx_std_20)
target_compile_options(egress_contract_test PRIVATE /utf-8)
target_include_directories(egress_contract_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include ${CMAKE_CURRENT_SOURCE_DIR}/.. ${CMAKE_CURRENT_BINARY_DIR} ${FFMPEG_INCLUDE_DIRS})
target_link_libraries(egress_contract_test PRIVATE veyra_engine pmml ${FFMPEG_LIBRARIES} d3d11 d3d12 dxgi)   # pmml: the core's state as the core has it
pm_d3d11_shaders(egress_contract_test sdr_curve VS PS_RGB PS_YUV CS_RGB2Y410 CS_P0102Y410 CS_ItmStats source_repair grain_merge grain_align grain_seed grain_back colour_vision)   # the picture compare: the core's stage against the filter's own conversion; the grain removal's plan
add_library(part_standin SHARED ../tests/e2e/stubs/part_standin.cpp modules/common/services.cpp)   # the module method_host's part: its folder's name is its role
target_compile_features(part_standin PRIVATE cxx_std_20)
target_compile_options(part_standin PRIVATE /utf-8)
target_compile_definitions(part_standin PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_include_directories(part_standin PRIVATE ${CMAKE_SOURCE_DIR}/include ${CMAKE_CURRENT_SOURCE_DIR}/include)
# pushmpc_release builds the parts it loads and the core that the modules ngx_file and graph_turn open, a build of one part that one (--part <id>); the module amd_nr_part: its part's try-out program, the stand-in runtime
add_dependencies(egress_contract_test part_standin pushcore_hip_preflight veyra_lmxxf_fake_runtime)

# The AMD HIP self-test child (PushFPS's AmdHipPreflight; PushFPS.exe --amd-hip-preflight): shipped in core\ next to
# pushcore.dll, which names it to the part core-amd-nr (RX 9000 NR, lmxxf). Parent and child are one source, built into each.
add_executable(pushcore_hip_preflight tools/pushcore_hip_preflight.cpp ${CMAKE_SOURCE_DIR}/src/pipeline/AmdHipPreflight.cpp)
target_compile_features(pushcore_hip_preflight PRIVATE cxx_std_20)
target_compile_options(pushcore_hip_preflight PRIVATE /utf-8)
target_include_directories(pushcore_hip_preflight PRIVATE ${CMAKE_SOURCE_DIR}/include)
target_compile_definitions(pushcore_hip_preflight PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_link_libraries(pushcore_hip_preflight PRIVATE veyra_base d3d12 dxgi shell32)

# pushmpc_release: everything a release takes from this tree (every PushFPS shader target, pushcore.dll, the HIP
# preflight child, the GPU harness), one target for "scripts\build-pushmpc.cmd release". The shader targets are
# collected once PushFPS's own CMakeLists.txt is done (a deferred call), so the list follows PushFPS without a patch hunk.
function(pushmpc_collect_shader_targets dir out)
  get_property(_t DIRECTORY "${dir}" PROPERTY BUILDSYSTEM_TARGETS)
  list(FILTER _t INCLUDE REGEX "^veyra_shader_[A-Za-z0-9_]+$")
  get_property(_subs DIRECTORY "${dir}" PROPERTY SUBDIRECTORIES)
  foreach(_s IN LISTS _subs)
    pushmpc_collect_shader_targets("${_s}" _st)
    list(APPEND _t ${_st})
  endforeach()
  set(${out} ${_t} PARENT_SCOPE)
endfunction()
function(pushmpc_add_release_target)
  pushmpc_collect_shader_targets("${CMAKE_SOURCE_DIR}" _shaders)
  # OSD-F1: the compiled shaders beside pushcore.dll (core\shaders, the installed layout), so the build's pushmpc\ folder is a
  # runnable core folder (CoreFolder) like the harness's runtime files above, with no hand-staged copy
  # pushmpc_core: the part "core" alone, without the engine's other parts (schema/ci.json: what a part was made from)
  add_custom_target(pushmpc_core COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_BINARY_DIR}/shaders" "$<TARGET_FILE_DIR:pushcore_dll>/shaders")
  add_dependencies(pushmpc_core ${_shaders} pushcore_dll pushcore_hip_preflight pushcore_zluda_vsr_worker pmml_winml_ep)
  add_custom_target(pushmpc_release)
  add_dependencies(pushmpc_release pushmpc_core pm_parts pushcore_gpu_harness)
endfunction()
cmake_language(DEFER DIRECTORY "${CMAKE_SOURCE_DIR}" CALL pushmpc_add_release_target)

# G10 Intel video: the D3D11 bridge device beside the graph, Intel VSR (driver video processor) before it, Intel VPL frame
# interpolation after it (PushCoreIntel.h)
target_sources(pushcore_dll PRIVATE src/PushCoreD3D11Bridge.cpp src/PushCoreD3D11Bridge.h src/PushCoreIntelVsr.cpp src/PushCoreIntelVsr.h
  src/PushCoreVplFi.cpp src/PushCoreVplFi.h src/PushCoreIntel.cpp src/PushCoreIntel.h)
# Intel VPL (Intel Video Processing Library): its MIT dispatcher, static with the static CRT, linked into pushcore.dll for
# PUSHCORE_FG_VPL (AI frame interpolation; the runtime itself comes with Intel's graphics driver). PUSHMPC_VPL_ROOT = a
# libvpl install (.github/workflows/intel-video.yml and release.yml build it from the pinned tag). Without it pushcore
# builds and reports VPL as "built without Intel VPL".
set(PUSHMPC_VPL_ROOT "" CACHE PATH "libvpl install (include/vpl, lib/vpl.lib) for Intel VPL frame interpolation")
if(PUSHMPC_VPL_ROOT AND EXISTS "${PUSHMPC_VPL_ROOT}/include/vpl/mfx.h" AND EXISTS "${PUSHMPC_VPL_ROOT}/lib/vpl.lib")
  message(STATUS "pushcore: Intel VPL dispatcher from ${PUSHMPC_VPL_ROOT}")
  target_include_directories(pushcore_dll PRIVATE "${PUSHMPC_VPL_ROOT}/include")
  target_compile_definitions(pushcore_dll PRIVATE PUSHMPC_HAVE_VPL ONEVPL_EXPERIMENTAL)
  target_link_libraries(pushcore_dll PRIVATE "${PUSHMPC_VPL_ROOT}/lib/vpl.lib" ole32 uuid advapi32)
else()
  message(STATUS "pushcore: no Intel VPL dispatcher (PUSHMPC_VPL_ROOT): VPL frame interpolation not built")
endif()

# G11: RTX VSR on AMD RX 7000 / 9000 through ZLUDA. pushcore starts this worker (shipped in core\ next to pushcore.dll);
# it loads ZLUDA (runtime\amd-nr-rdna3\zluda) and nvngx_vsr.dll in its own process. Needs only the NGX SDK headers
# (VEYRA_DLSS_SDK_ROOT/include) and NVIDIA's cuda.h (VEYRA_CUDA_DRIVER_INCLUDE_DIR); everything else is loaded at run time.
# zluda_vsr_test (CPU + WARP, the stub worker built with PUSHMPC_ZLUDA_VSR_STUB) checks the protocol and the refusals.
add_executable(pushcore_zluda_vsr_worker tools/zluda_vsr_worker.cpp)
target_compile_features(pushcore_zluda_vsr_worker PRIVATE cxx_std_20)
target_compile_options(pushcore_zluda_vsr_worker PRIVATE /utf-8)
target_compile_definitions(pushcore_zluda_vsr_worker PRIVATE UNICODE _UNICODE)
target_include_directories(pushcore_zluda_vsr_worker PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include ${VEYRA_DLSS_SDK_ROOT}/include ${VEYRA_CUDA_DRIVER_INCLUDE_DIR})
target_link_libraries(pushcore_zluda_vsr_worker PRIVATE d3d12 dxgi advapi32 user32)
add_executable(zluda_vsr_stub_worker tools/zluda_vsr_worker.cpp)
target_compile_features(zluda_vsr_stub_worker PRIVATE cxx_std_20)
target_compile_options(zluda_vsr_stub_worker PRIVATE /utf-8)
target_compile_definitions(zluda_vsr_stub_worker PRIVATE UNICODE _UNICODE PUSHMPC_ZLUDA_VSR_STUB=1)
target_include_directories(zluda_vsr_stub_worker PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(zluda_vsr_stub_worker PRIVATE d3d12 dxgi advapi32 user32)
add_executable(zluda_vsr_test ../tests/e2e/zluda_vsr_test.cpp ../tests/contract/logic_test.cpp)   # + the one test runner
target_compile_features(zluda_vsr_test PRIVATE cxx_std_20)
target_compile_options(zluda_vsr_test PRIVATE /utf-8)
target_compile_definitions(zluda_vsr_test PRIVATE UNICODE _UNICODE)
target_include_directories(zluda_vsr_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(zluda_vsr_test PRIVATE d3d12 dxgi advapi32 user32)
add_dependencies(zluda_vsr_test zluda_vsr_stub_worker pushcore_zluda_vsr_worker)   # it runs both (--stub, --real)

# G11: AMD's GPU EP for PushFlow (pmml): asks Windows ML's EP catalog for AMDGPUExecutionProvider and writes
# eps\amdgpu\ep.json (Setup runs it; shipped in core\). No build dependency: the catalog's C API is loaded at run time.
add_executable(pmml_winml_ep ${CMAKE_CURRENT_SOURCE_DIR}/../pmml/tools/pmml_winml_ep.cpp)
target_compile_features(pmml_winml_ep PRIVATE cxx_std_17)
target_compile_options(pmml_winml_ep PRIVATE /utf-8)
target_compile_definitions(pmml_winml_ep PRIVATE UNICODE _UNICODE)

# P18: the deband pass's determinism check (same frames twice, same frame after another history: byte-identical). Needs a D3D11 GPU.
add_executable(deband_test ../tests/e2e/deband_test.cpp ../tests/contract/logic_test.cpp)   # + the one test runner
target_compile_features(deband_test PRIVATE cxx_std_20)
target_compile_options(deband_test PRIVATE /utf-8)
pm_d3d11_shaders(deband_test deband)
target_link_libraries(deband_test PRIVATE d3d11)

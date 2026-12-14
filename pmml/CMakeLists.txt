# pmml: PushMPC's ML runtime layer (see include/pmml/pmml.h). A static library for pushcore and the vsplugin, the
# pmml_cli tool (list devices, run a clip, probe/benchmark, Auto) and the unit tests.
#   -DPMML_ORT_INCLUDE=<dirs>  ONNX Runtime C API headers, first (a ;-list: more folders after it) (onnxruntime_c_api.h; dml_provider_factory.h + DirectML.h for
#                              DirectML on Windows). ONNX Runtime itself is loaded at run time (no import library).
#   -DPMML_NCNN_DIR=<dir>      an ncnn release package (lib/cmake/ncnn) for the ncnn-Vulkan backend (optional)
cmake_minimum_required(VERSION 3.20)
project(pmml CXX)
include("${CMAKE_CURRENT_LIST_DIR}/../cmake/msvc-loop-guard.cmake")   # MSVC loop optimiser bug guard (/d2NoLUR)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
# MSVC runtime: the parent's choice (the vsplugin builds /MT). ncnn's Windows release package is /MD, so the ncnn
# backend links only into a /MD build (pmml_cli on its own); the vsplugin on Windows uses ONNX Runtime only.

set(PMML_ORT_INCLUDE "" CACHE STRING "ONNX Runtime C API headers (;-list)")
set(PMML_NCNN_DIR "" CACHE PATH "ncnn release package")
set(_pmml_ort_first "")
if(PMML_ORT_INCLUDE)
  list(GET PMML_ORT_INCLUDE 0 _pmml_ort_first)
endif()
if(NOT _pmml_ort_first OR NOT EXISTS "${_pmml_ort_first}/onnxruntime_c_api.h")
  message(FATAL_ERROR "pmml: set PMML_ORT_INCLUDE to a folder with onnxruntime_c_api.h (pmml/scripts/fetch_runtime.py --headers)")
endif()

# The plugin EPs (TensorRT-RTX on RTX, QNN, OpenVINO, WebGPU: eps/<id>, ONNX Runtime 1.22+ / API 22+) are compiled
# only against headers of API 22 or newer: older headers make a pmml whose TensorRT-RTX never starts (it then asks the
# core library for a built-in "NvTensorRtRtx", which ort/core does not have). Said at configure; an error with
# PMML_REQUIRE_PLUGIN_EPS (CI's release builds set it)
option(PMML_REQUIRE_PLUGIN_EPS "fail the configure when the ONNX Runtime headers are older than API 22 (no plugin EPs)" OFF)
file(STRINGS "${_pmml_ort_first}/onnxruntime_c_api.h" _pmml_api_line REGEX "^#define ORT_API_VERSION [0-9]+")
string(REGEX MATCH "[0-9]+$" PMML_ORT_API "${_pmml_api_line}")
if(NOT PMML_ORT_API)
  message(WARNING "pmml: ORT_API_VERSION not found in ${_pmml_ort_first}/onnxruntime_c_api.h")
elseif(PMML_ORT_API LESS 22)
  if(PMML_REQUIRE_PLUGIN_EPS)
    message(FATAL_ERROR "pmml: the ONNX Runtime headers in ${_pmml_ort_first} are API ${PMML_ORT_API}: the plugin EPs (TensorRT-RTX, QNN, OpenVINO, WebGPU) need API 22+ (scripts/ml-runtime-pin.json ort/core headers)")
  endif()
  message(WARNING "pmml: the ONNX Runtime headers in ${_pmml_ort_first} are API ${PMML_ORT_API}: this pmml has NO plugin EPs "
                  "(TensorRT-RTX, QNN, OpenVINO, WebGPU never start; DirectML and CPU only). Use the pinned ort/core headers (API 22+).")
else()
  message(STATUS "pmml: ONNX Runtime headers API ${PMML_ORT_API} (plugin EPs built in)")
endif()

include("${CMAKE_CURRENT_LIST_DIR}/../cmake/pm_data_root.cmake")   # pm_data_root.h's Windows bodies, linked by every target here
add_library(pmml STATIC src/common.cpp src/platform.cpp src/cpu.cpp src/ort.cpp src/ort_ep.cpp src/runtime.cpp src/autobench.cpp src/upscale.cpp
            src/vfg_ema.cpp third_party/vfg-ema32/VfgEma32OnnxBuilder.cpp)
# the vendored VFG-EMA builder keeps Veyra's namespace (veyra::pipeline::amd_vfg_detail); the engine library linked into
# pushcore has its own copy of the same functions, so pmml's copy is renamed (one-definition rule, LNK2005 otherwise)
target_compile_definitions(pmml PRIVATE amd_vfg_detail=pmml_vfg_ema_detail)
target_include_directories(pmml PUBLIC include PRIVATE src third_party/vfg-ema32 ${PMML_ORT_INCLUDE} "${CMAKE_CURRENT_LIST_DIR}/../engine/include")
# VFG-EMA (third_party/vfg-ema32): the FP16 weights become graph constants bit for bit on every OS; no FMA contraction
# in the builder (its float tables, e.g. the warp grid, must match across compilers)
if(NOT MSVC)
  set_source_files_properties(third_party/vfg-ema32/VfgEma32OnnxBuilder.cpp PROPERTIES COMPILE_OPTIONS "-ffp-contract=off")
endif()
find_package(Threads REQUIRED)
target_link_libraries(pmml PUBLIC Threads::Threads ${CMAKE_DL_LIBS})
if(WIN32)
  target_compile_definitions(pmml PRIVATE UNICODE _UNICODE _CRT_SECURE_NO_WARNINGS)
  target_link_libraries(pmml PUBLIC d3d12 dxgi)
endif()
if(MSVC)
  target_compile_options(pmml PRIVATE /W3 /utf-8)
else()
  target_compile_options(pmml PRIVATE -Wall -Wextra -Wno-unused-parameter)
endif()

set(PMML_WITH_NCNN 0)
if(PMML_NCNN_DIR)
  find_package(ncnn CONFIG PATHS "${PMML_NCNN_DIR}" "${PMML_NCNN_DIR}/lib/cmake/ncnn" NO_DEFAULT_PATH)
  if(ncnn_FOUND)
    set(PMML_WITH_NCNN 1)
    target_sources(pmml PRIVATE src/ncnn_backend.cpp src/ncnn_warp.cpp src/ncnn_rebuild.cpp)
    target_link_libraries(pmml PUBLIC ncnn)
  else()
    message(WARNING "pmml: no ncnn package in ${PMML_NCNN_DIR}: the ncnn backend is left out")
  endif()
endif()
target_compile_definitions(pmml PUBLIC PMML_WITH_NCNN=${PMML_WITH_NCNN})

add_executable(pmml_cli tools/pmml_cli.cpp tools/y4m.h)
target_link_libraries(pmml_cli PRIVATE pmml)
add_executable(pmml_unit tests/pmml_unit.cpp)
target_link_libraries(pmml_unit PRIVATE pmml)
target_compile_definitions(pmml_unit PRIVATE amd_vfg_detail=pmml_vfg_ema_detail)   # as pmml (above)
target_include_directories(pmml_unit PRIVATE src third_party/vfg-ema32 "${CMAKE_CURRENT_LIST_DIR}/../engine/include")
# C++20 for the test alone: it includes routes/vapoursynth/src/backend.h (VFG-EMA Auto policy rows), which pulls the filter's headers on MSVC
set_target_properties(pmml_unit PROPERTIES CXX_STANDARD 20)
target_compile_definitions(pmml_unit PRIVATE "PMML_PIN_FILE=\"${CMAKE_CURRENT_SOURCE_DIR}/../scripts/anime-models-pin.json\"")
# registered only where it is built: a parent that adds pmml with EXCLUDE_FROM_ALL (the Kodi add-on, the mpv content
# helper) builds the library alone, and a registered but unbuilt pmml_unit would fail its ctest
get_property(_pmml_excluded DIRECTORY PROPERTY EXCLUDE_FROM_ALL)
if(NOT _pmml_excluded)
  enable_testing()
  add_test(NAME pmml_unit COMMAND pmml_unit)
endif()

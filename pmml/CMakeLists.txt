# pmml: PushMPC's ML runtime layer (see include/pmml/pmml.h). A static library for pushcore and the vsplugin, the
# pmml_cli tool (list devices, run a clip, probe/benchmark, Auto) and the unit tests.
# ONNX Runtime's C headers are third_party/onnxruntime's, DirectML's with them: every build has them. ONNX Runtime itself
# is loaded at run time (no import library).
#   -DPMML_NCNN_DIR=<dir>      an ncnn release package (lib/cmake/ncnn) for the ncnn-Vulkan backend (optional)
cmake_minimum_required(VERSION 3.20)
project(pmml CXX)
include("${CMAKE_CURRENT_LIST_DIR}/../cmake/msvc-loop-guard.cmake")   # MSVC loop optimiser bug guard (/d2NoLUR)
set(CMAKE_CXX_STANDARD 20)   # the one plan's headers (logic/auto/candidates.h: Auto's pick of the measured candidates) need C++20
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
# MSVC runtime: the parent's choice (the vsplugin builds /MT). ncnn's Windows release package is /MD, so the ncnn
# backend links only into a /MD build (pmml_cli on its own); the vsplugin on Windows uses ONNX Runtime only.

set(PMML_NCNN_DIR "" CACHE PATH "ncnn release package")

include("${CMAKE_CURRENT_LIST_DIR}/../cmake/pm_data_root.cmake")   # pm_data_root.h's Windows bodies, linked by every target here
add_library(pmml STATIC src/common.cpp src/platform.cpp src/cpu.cpp src/ort.cpp src/ort_ep.cpp src/runtime.cpp src/autobench.cpp src/upscale.cpp
            src/vfg_ema.cpp third_party/vfg-ema32/VfgEma32OnnxBuilder.cpp)
# the vendored VFG-EMA builder keeps Veyra's namespace (veyra::pipeline::amd_vfg_detail); the engine library linked into
# pushcore has its own copy of the same functions, so pmml's copy is renamed (one-definition rule, LNK2005 otherwise)
target_compile_definitions(pmml PRIVATE amd_vfg_detail=pmml_vfg_ema_detail)
target_include_directories(pmml PUBLIC include PRIVATE src third_party/vfg-ema32 third_party/onnxruntime "${CMAKE_CURRENT_LIST_DIR}/../engine/include")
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
add_executable(pmml_unit ../tests/unit/pmml_unit.cpp ../tests/unit/image_model_unit.cpp ../tests/contract/logic_test.cpp)   # + the one test runner
target_link_libraries(pmml_unit PRIVATE pmml)
target_compile_definitions(pmml_unit PRIVATE amd_vfg_detail=pmml_vfg_ema_detail)   # as pmml (above)
target_include_directories(pmml_unit PRIVATE src third_party/onnxruntime third_party/vfg-ema32 "${CMAKE_CURRENT_LIST_DIR}/../engine/include")
target_compile_definitions(pmml_unit PRIVATE "PMML_PIN_FILE=\"${CMAKE_CURRENT_SOURCE_DIR}/../scripts/anime-models-pin.json\"")
if(WIN32)
  add_library(pmml_copy MODULE ../tests/unit/pmml_copy.cpp)   # a second module with pmml in it, loaded from beside pmml_unit
  target_link_libraries(pmml_copy PRIVATE pmml)
  target_include_directories(pmml_copy PRIVATE src third_party/onnxruntime)
  add_dependencies(pmml_unit pmml_copy)
  include("${CMAKE_CURRENT_LIST_DIR}/../cmake/exit_first.cmake")
  pm_exit_first(pmml_unit)
endif()

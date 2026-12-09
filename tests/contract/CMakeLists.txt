# logic_test: the contract checks of the logic/ and platform/ modules in one program (logic_test --module <name>).
# Pure code, plus registry I/O only on a private redirected test key: no module check loads the filter, needs a GPU or opens a window (the on-demand
# --tool load_selftest starts a short synthetic GPU/CPU load child; see load.cpp). Every .cpp in this folder is a module
# or the runner; a new module is a new file (picked up by the glob on the next build).
cmake_minimum_required(VERSION 3.24)
project(logic_test CXX)
include("${CMAKE_CURRENT_LIST_DIR}/../../cmake/msvc-loop-guard.cmake")   # MSVC loop optimiser bug guard (/d2NoLUR)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded")   # /MT: no runtime DLL next to the exe
file(GLOB LOGIC_TEST_SRC CONFIGURE_DEPENDS "${CMAKE_CURRENT_LIST_DIR}/*.cpp")
include("${CMAKE_CURRENT_LIST_DIR}/../../cmake/pm_data_root.cmake")   # pm_data_root.h's Windows bodies, linked by every target here
add_executable(logic_test ${LOGIC_TEST_SRC})
target_include_directories(logic_test PRIVATE "${CMAKE_CURRENT_LIST_DIR}" "${CMAKE_CURRENT_LIST_DIR}/../..")
# hdr_curve.cpp reads the engine's std-only headers when the build has an engine tree (tip builds); without one it says it skipped
set(PUSHMPC_ENGINE_INCLUDE "$ENV{PUSHMPC_PUSHFPS_SRC}/include" CACHE PATH "engine include dir (veyra/engine/HdrOutputTuning.h)")
if(EXISTS "${PUSHMPC_ENGINE_INCLUDE}/veyra/engine/HdrOutputTuning.h")
  target_include_directories(logic_test PRIVATE "${PUSHMPC_ENGINE_INCLUDE}")
endif()
if(MSVC)
  target_compile_options(logic_test PRIVATE /W3 /EHsc /utf-8)
  target_compile_definitions(logic_test PRIVATE UNICODE _UNICODE NOMINMAX)
  include("${CMAKE_CURRENT_LIST_DIR}/../../cmake/build-stamp.cmake")
  pushmpc_build_stamp(logic_test)
endif()

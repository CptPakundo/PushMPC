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
add_executable(logic_test ${LOGIC_TEST_SRC})
target_include_directories(logic_test PRIVATE "${CMAKE_CURRENT_LIST_DIR}" "${CMAKE_CURRENT_LIST_DIR}/../..")
if(MSVC)
  target_compile_options(logic_test PRIVATE /W3 /EHsc /utf-8)
  target_compile_definitions(logic_test PRIVATE UNICODE _UNICODE NOMINMAX)
  # the build stamp (scripts/build-stamp.ps1, set by scripts/build-pushmpc.cmd contract) as the version resource's "BuildStamp"
  enable_language(RC)
  file(CONFIGURE OUTPUT "${CMAKE_BINARY_DIR}/build_stamp.rc" CONTENT "1 VERSIONINFO\nBEGIN\n BLOCK \"StringFileInfo\"\n BEGIN\n  BLOCK \"040904b0\"\n  BEGIN\n   VALUE \"BuildStamp\", \"${PUSHMPC_BUILD_STAMP}\"\n  END\n END\nEND\n")
  target_sources(logic_test PRIVATE "${CMAKE_BINARY_DIR}/build_stamp.rc")
endif()

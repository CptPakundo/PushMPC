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
pm_folder_sources(logic_test engines/portable/portable_grain.cpp engines/portable/portable_vision.cpp)   # grain_front.cpp, grain_stage.cpp: removal on the processor, and Colour vision assist behind it
# the golden references beside the exe, where Golden() reads them (logic_test.h); a changed one re-runs CMake, which copies it
file(GLOB LOGIC_TEST_REF CONFIGURE_DEPENDS "${CMAKE_CURRENT_LIST_DIR}/*.ref.txt")
foreach(r ${LOGIC_TEST_REF})
  configure_file("${r}" "${CMAKE_CURRENT_BINARY_DIR}" COPYONLY)
endforeach()
include("${CMAKE_CURRENT_LIST_DIR}/../../cmake/test_data.cmake")
file(GLOB LOGIC_TEST_PINS RELATIVE "${CMAKE_CURRENT_LIST_DIR}/../data" CONFIGURE_DEPENDS "${CMAKE_CURRENT_LIST_DIR}/../../scripts/*pin*.json")   # discover.cpp reads the product's own entries
file(GLOB LOGIC_TEST_ROWS CONFIGURE_DEPENDS "${CMAKE_CURRENT_LIST_DIR}/*.json")   # plan_grid.cpp's; app_bridge.cpp holds the host against the page's own fixture
pm_test_data(logic_test TABLES held.txt content_trace.txt upstream.json shell_record.json ${LOGIC_TEST_PINS} ${LOGIC_TEST_ROWS}
    "${CMAKE_CURRENT_LIST_DIR}/../../app/ui/dev/host-state.json")   # the modules' tables beside the exe
target_include_directories(logic_test PRIVATE "${CMAKE_CURRENT_LIST_DIR}" "${CMAKE_CURRENT_LIST_DIR}/../.." "${CMAKE_CURRENT_LIST_DIR}/../../engine/include" "${CMAKE_CURRENT_LIST_DIR}/../../pmml/include"
    "${CMAKE_CURRENT_LIST_DIR}/../../routes/vapoursynth/src" "${CMAKE_CURRENT_LIST_DIR}/../../routes/mpv/include")   # platform.h, which nvl_settings.h names without a path; pmeng.h
# ml_choice.cpp: pmml's ways to run and their names (pure: no ONNX Runtime, no GPU)
set(_pmml "${CMAKE_CURRENT_LIST_DIR}/../../pmml/src")
target_sources(logic_test PRIVATE "${_pmml}/autobench.cpp" "${_pmml}/common.cpp")
set_source_files_properties("${_pmml}/autobench.cpp" "${_pmml}/common.cpp" PROPERTIES INCLUDE_DIRECTORIES "${_pmml}" COMPILE_DEFINITIONS _CRT_SECURE_NO_WARNINGS)
# hdr_curve.cpp reads the engine's std-only headers: the engine tree is required (build-pushmpc.cmd contract makes it first)
set(PUSHMPC_ENGINE_INCLUDE "" CACHE PATH "engine include dir (veyra/engine/HdrOutputTuning.h)")
if(NOT EXISTS "${PUSHMPC_ENGINE_INCLUDE}/veyra/engine/HdrOutputTuning.h")
  message(FATAL_ERROR "logic_test: no engine tree: '${PUSHMPC_ENGINE_INCLUDE}/veyra/engine/HdrOutputTuning.h' is missing")
endif()
target_include_directories(logic_test PRIVATE "${PUSHMPC_ENGINE_INCLUDE}")
# components.cpp's knows check reads which files' hashes stand in the sources: looked up anew at every build
add_custom_target(built_in_hashes COMMAND "${CMAKE_COMMAND}" "-DENGINE=${PUSHMPC_ENGINE_INCLUDE}/.." "-DOUT=$<TARGET_FILE_DIR:logic_test>/data/built_in_hashes.txt" -P "${CMAKE_CURRENT_LIST_DIR}/built_in_hashes.cmake" VERBATIM)
add_dependencies(logic_test built_in_hashes)
include("${CMAKE_CURRENT_LIST_DIR}/../../cmake/end_module.cmake")
pm_end_module(logic_test)   # calls.cpp
if(WIN32)   # leaves.cpp: the helper of a program's end, and a library whose own end stands
  include("${CMAKE_CURRENT_LIST_DIR}/../../cmake/exit_first.cmake")
  pm_exit_first()
  set_target_properties(PushMpcExit PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/install/filter")
  add_library(end_waits MODULE "${CMAKE_CURRENT_LIST_DIR}/../support/end_waits.cpp")
  add_library(older_exit MODULE "${CMAKE_CURRENT_LIST_DIR}/../support/end_waits.cpp")   # one from before the page
  set_target_properties(older_exit PROPERTIES OUTPUT_NAME PushMpcExit LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/older" PDB_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/older")
  foreach(t end_waits older_exit)
    target_include_directories(${t} PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../..")
    add_dependencies(logic_test ${t})
  endforeach()
  add_dependencies(logic_test PushMpcExit)
endif()
# the Linux / macOS host of the component engine, built here for Windows too: integrations/linux/tests run it under Git's sh
add_executable(pushmpc-components "${CMAKE_CURRENT_LIST_DIR}/../../app/components/main.cpp")
if(MSVC)
  target_compile_options(pushmpc-components PRIVATE /W4 /EHsc /utf-8)
  target_compile_definitions(pushmpc-components PRIVATE NOMINMAX)
  target_compile_options(logic_test PRIVATE /W3 /EHsc /utf-8)
  target_compile_definitions(logic_test PRIVATE UNICODE _UNICODE NOMINMAX PM_ROWS_AS_WRITTEN)
  include("${CMAKE_CURRENT_LIST_DIR}/../../cmake/build-stamp.cmake")
  pushmpc_build_stamp(logic_test)
endif()

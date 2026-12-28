# PushMPC-Setup.exe: the single-file installer (see src/setup.cpp). Shares the updater's helpers (../updater/src/common).
# Built by scripts/build-pushmpc.cmd installer into <build tree>/bin; the build stamp is the version resource's BuildStamp.
#   -DPUSHMPC_PAYLOAD=<setup-payload.bin>   the release's parts, written by "pushmpc-install.ps1 package"; -DPUSHMPC_RELEASE=<its number>
#                                           (without it: a developer build that can only repair, update or uninstall)
cmake_minimum_required(VERSION 3.24)
project(PushMpcSetup CXX RC)
include("${CMAKE_CURRENT_LIST_DIR}/../../cmake/msvc-loop-guard.cmake")   # MSVC loop optimiser bug guard (/d2NoLUR)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded")
set(PUSHMPC_PAYLOAD "" CACHE FILEPATH "setup payload")
set(PUSHMPC_RELEASE "0.0.0" CACHE STRING "the release the payload is of")
string(REGEX REPLACE "^([0-9]+)[.]([0-9]+)[.]([0-9]+).*" "\\1,\\2,\\3,0" PUSHMPC_RELEASE_COMMA "${PUSHMPC_RELEASE}")
set(PUSHMPC_SETUP_SRC "${CMAKE_CURRENT_SOURCE_DIR}")
set(UPD "${CMAKE_CURRENT_SOURCE_DIR}/../updater/src")
if(PUSHMPC_PAYLOAD)
  string(REPLACE "\\" "/" P "${PUSHMPC_PAYLOAD}")
  set(PUSHMPC_PAYLOAD_LINE "PAYLOAD RCDATA \"${P}\"")
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${PUSHMPC_PAYLOAD}")
else()
  set(PUSHMPC_PAYLOAD_LINE "")
endif()
include("${CMAKE_CURRENT_LIST_DIR}/../../cmake/pm_names.cmake")   # the names table (PM_<id>) for the configure_file templates
include("${CMAKE_CURRENT_LIST_DIR}/../../cmake/build-stamp.cmake")   # PUSHMPC_STAMP_H for the .rc template
configure_file(res/setup.manifest.in ${CMAKE_CURRENT_BINARY_DIR}/setup.manifest @ONLY)
configure_file(res/setup.rc.in ${CMAKE_CURRENT_BINARY_DIR}/setup.rc @ONLY)
include("${CMAKE_CURRENT_LIST_DIR}/../../cmake/pm_data_root.cmake")   # pm_data_root.h's Windows bodies, linked by every target here
add_executable(PushMpcSetup WIN32 src/setup.cpp ${UPD}/common/pm_common.cpp ${UPD}/common/pm_net.cpp ${UPD}/common/pm_release.cpp ${CMAKE_CURRENT_BINARY_DIR}/setup.rc)
if(PUSHMPC_PAYLOAD)
  set_source_files_properties(${CMAKE_CURRENT_BINARY_DIR}/setup.rc PROPERTIES OBJECT_DEPENDS "${PUSHMPC_PAYLOAD}")
endif()
target_compile_definitions(PushMpcSetup PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN _WIN32_WINNT=0x0A00)
target_compile_options(PushMpcSetup PRIVATE /W3 /EHsc /O2 /utf-8 /Z7)
target_include_directories(PushMpcSetup PRIVATE ${UPD} ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_options(PushMpcSetup PRIVATE /DEBUG /OPT:REF /PDBALTPATH:%_PDB% /MANIFEST:NO)
get_filename_component(PM_SETUP_STEM "${PM_kSetupBuildExe}" NAME_WE)   # output file name from the names table
set_target_properties(PushMpcSetup PROPERTIES OUTPUT_NAME "${PM_SETUP_STEM}" RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin" RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_BINARY_DIR}/bin")

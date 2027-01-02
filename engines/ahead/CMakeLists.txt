# PushMpcAhead.exe: reads a film ahead of the player that plays it (main.cpp). Built by scripts/build-pushmpc.cmd ahead into <build tree>/bin.
#   -DFFMPEG_ROOT=<prefix with include/, lib/, bin/>   FFmpeg of the engine's version; its libraries are loaded at run time, from beside the program or the install's runtime folder
cmake_minimum_required(VERSION 3.24)
project(PushMpcAhead CXX)
include("${CMAKE_CURRENT_LIST_DIR}/../../cmake/msvc-loop-guard.cmake")   # MSVC loop optimiser bug guard (/d2NoLUR)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded")
set(FFMPEG_ROOT "" CACHE PATH "FFmpeg prefix (include/, lib/, bin/)")
include("${CMAKE_CURRENT_LIST_DIR}/../../cmake/pm_data_root.cmake")   # pm_data_root.h's Windows bodies, linked by every target here
include("${CMAKE_CURRENT_LIST_DIR}/../../cmake/pm_names.cmake")   # the names table (PM_<id>)
include("${CMAKE_CURRENT_LIST_DIR}/../../pmml/pmml.cmake")
pm_pmml()
add_compile_definitions(UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
add_compile_options(/W3 /permissive- /utf-8 /EHsc /wd4996 /external:W0)   # 4996: fopen and sscanf are the language's own

add_executable(PushMpcAhead main.cpp film.cpp small.cpp network.cpp)
target_include_directories(PushMpcAhead SYSTEM PRIVATE "${FFMPEG_ROOT}/include")
include("${CMAKE_CURRENT_LIST_DIR}/../../engine/shaders/d3d11.cmake")
pm_d3d11_shaders(PushMpcAhead small_picture)
target_link_libraries(PushMpcAhead PRIVATE pmml d3d11 dxgi delayimp)
foreach(l avformat avcodec avutil swscale)
  target_link_libraries(PushMpcAhead PRIVATE "${FFMPEG_ROOT}/lib/${l}.lib")
  file(GLOB _dll RELATIVE "${FFMPEG_ROOT}/bin" "${FFMPEG_ROOT}/bin/${l}-*.dll")
  target_link_options(PushMpcAhead PRIVATE "/DELAYLOAD:${_dll}")
endforeach()
# beside the program in this build tree; an install has them in its runtime folder
file(GLOB _ff_dlls "${FFMPEG_ROOT}/bin/av[cfu]*.dll" "${FFMPEG_ROOT}/bin/sw*.dll")
list(FILTER _ff_dlls EXCLUDE REGEX "avfilter")
add_custom_command(TARGET PushMpcAhead POST_BUILD COMMAND "${CMAKE_COMMAND}" -E copy_if_different ${_ff_dlls} "${CMAKE_BINARY_DIR}/bin" VERBATIM)
get_filename_component(PM_AHEAD_STEM "${PM_kAheadExe}" NAME_WE)   # output file name from the names table
set_target_properties(PushMpcAhead PROPERTIES OUTPUT_NAME "${PM_AHEAD_STEM}" RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
include("${CMAKE_CURRENT_LIST_DIR}/../../cmake/build-stamp.cmake")
pushmpc_build_stamp(PushMpcAhead)

# the program and the player's side of it (platform/ahead/client.h) together, on films of this repository or one that is named
add_executable(ahead_test ../../tests/e2e/ahead_test.cpp ../../tests/contract/logic_test.cpp)
target_include_directories(ahead_test PRIVATE ../../tests/contract)
target_link_libraries(ahead_test PRIVATE d3d11 dxgi)
add_dependencies(ahead_test PushMpcAhead)
include("${CMAKE_CURRENT_LIST_DIR}/../../cmake/test_data.cmake")
pm_test_data(ahead_test TABLES kodi_drain_h264.mkv)

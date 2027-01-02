# PushMPC for VLC 3.0.x: libpushmpc_plugin.{so,dll,dylib}
#   -DVLC_PLUGIN_INCLUDE=<dir with vlc_common.h>   (Linux: /usr/include/vlc/plugins; Windows/macOS: <vlc-win64-7z>/sdk/include/vlc/plugins)
#   -DVLC_CORE_LIB=<libvlccore import library>      (Windows: <sdk>/lib/libvlccore.dll.a; Linux: libvlccore.so; macOS: none,
#                                                    symbols resolve from VLC's libvlccore at load)
#   -DPM_ALT_ENTRY=<entry name>                     (the plug-in entry name the headers do not define; see routes/vlc/src/pushmpc_vlc.c)
# The engine is engines/portable (PushFPS's portable core, GPL-3), linked statically, with the C++ runtime
# linked statically too, so the plugin only depends on libvlccore and the C library.
cmake_minimum_required(VERSION 3.20)
project(pushmpc_vlc C CXX)
include("${CMAKE_CURRENT_LIST_DIR}/../../cmake/msvc-loop-guard.cmake")   # MSVC loop optimiser bug guard (/d2NoLUR)
include("${CMAKE_CURRENT_LIST_DIR}/../../cmake/build-stamp.cmake")   # pm_read, the build stamp (Windows: RC)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_C_STANDARD 11)
set(CMAKE_C_EXTENSIONS ON)          # VLC's headers want gnu11
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
set(CMAKE_CXX_VISIBILITY_PRESET hidden)
set(CMAKE_C_VISIBILITY_PRESET hidden)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

set(VLC_PLUGIN_INCLUDE "" CACHE PATH "VLC 3 plugin headers")
set(VLC_CORE_LIB "" CACHE FILEPATH "libvlccore to link (optional on macOS)")
set(PM_ALT_ENTRY "" CACHE STRING "second plug-in entry name to export")
set(PM_GL_INCLUDE "" CACHE PATH "OpenGL headers (GL/gl.h, GL/glext.h, KHR/) for the OpenGL output fork, if not in the system")
option(PM_BUILD_PLUGIN "the plug-ins (need VLC_PLUGIN_INCLUDE); OFF: the engine and its tests (the local vlc component)" ON)
if(PM_BUILD_PLUGIN AND NOT EXISTS "${VLC_PLUGIN_INCLUDE}/vlc_common.h")
  message(FATAL_ERROR "VLC_PLUGIN_INCLUDE must point at the VLC 3 plugin headers (vlc_common.h)")
endif()

set(VS "${CMAKE_CURRENT_SOURCE_DIR}/../vapoursynth")
find_package(Threads REQUIRED)
include("${CMAKE_CURRENT_LIST_DIR}/../../cmake/pm_data_root.cmake")   # pm_data_root.h's Windows bodies, linked by every target here
add_library(pm_pushfps_portable STATIC "${VS}/third_party/pushfps-portable/src/Motion.cpp" "${VS}/third_party/pushfps-portable/src/Interpolate.cpp")
target_include_directories(pm_pushfps_portable PUBLIC "${VS}/third_party/pushfps-portable/include")
add_library(pm_engine_portable STATIC "${VS}/../../engines/portable/portable_engine.cpp" src/engine_portable.cpp src/pm_comb.cpp src/pm_deint.cpp src/pm_ivtc.cpp)
pm_folder_sources(pm_engine_portable engines/portable/*.cpp routes/vlc/src/*.cpp platform/store/*.cpp EXCEPT pm_dmabuf_vk)   # platform/store: stored_c.cpp, the filter's read of the store
target_include_directories(pm_engine_portable PUBLIC "${VS}/../../engines/portable" "${VS}/src" src)
target_include_directories(pm_engine_portable PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../../engine/include")   # cadence_detect.h (pm_comb.cpp: telecine)
target_link_libraries(pm_engine_portable PUBLIC pm_pushfps_portable Threads::Threads)
if(WIN32)
  target_link_libraries(pm_engine_portable PUBLIC gdi32)   # the status text's letters (platform/os/osd_letters_pc.h)
endif()
# macOS: Auto tries the apple engine (VideoToolbox) first, through libpushmpc_engine_apple.dylib next to the plugin
if(APPLE)
  target_include_directories(pm_engine_portable PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../mpv/include" "${CMAKE_CURRENT_SOURCE_DIR}/../mpv/engine")
  target_compile_definitions(pm_engine_portable PRIVATE PM_APPLE_MODULE)
endif()

# the portable GPU engine (engines/gpu: Vulkan 1.2 compute, the Vulkan library loaded at run time through volk;
# MoltenVK on macOS). Vulkan-Headers and volk at the commits engines/gpu/gpu-pins.json pins (-DPM_FETCH_GPU_DEPS=ON, CI),
# shaders from the checked-in SPIR-V. Without them: the CPU engine only. At run time the module falls back to the CPU
# engine when there is no usable Vulkan device.
option(PM_GPU "build the portable GPU engine" ON)
option(PM_FETCH_GPU_DEPS "download the pinned Vulkan-Headers and volk" OFF)
set(PM_VULKAN_HEADERS_DIR "" CACHE PATH "Vulkan-Headers checkout")
set(PM_VOLK_DIR "" CACHE PATH "volk checkout")
if(PM_GPU)
  if(PM_FETCH_GPU_DEPS AND (NOT PM_VULKAN_HEADERS_DIR OR NOT PM_VOLK_DIR))
    pm_read(_pins "${VS}/../../engines/gpu/gpu-pins.json")
    include(FetchContent)
    string(JSON _vh_url GET "${_pins}" vulkanHeaders url)
    string(JSON _vh_sha GET "${_pins}" vulkanHeaders sha256)
    string(JSON _volk_url GET "${_pins}" volk url)
    string(JSON _volk_sha GET "${_pins}" volk sha256)
    FetchContent_Declare(pm_vkh URL "${_vh_url}" URL_HASH SHA256=${_vh_sha} DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
    FetchContent_Declare(pm_volk URL "${_volk_url}" URL_HASH SHA256=${_volk_sha} DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
    FetchContent_GetProperties(pm_vkh)
    if(NOT pm_vkh_POPULATED)
      FetchContent_Populate(pm_vkh)
    endif()
    FetchContent_GetProperties(pm_volk)
    if(NOT pm_volk_POPULATED)
      FetchContent_Populate(pm_volk)
    endif()
    set(PM_VULKAN_HEADERS_DIR "${pm_vkh_SOURCE_DIR}" CACHE PATH "" FORCE)
    set(PM_VOLK_DIR "${pm_volk_SOURCE_DIR}" CACHE PATH "" FORCE)
  endif()
  if(EXISTS "${PM_VULKAN_HEADERS_DIR}/include/vulkan/vulkan_core.h" AND EXISTS "${PM_VOLK_DIR}/volk.c")
    add_library(pm_engine_gpu STATIC "${VS}/../../engines/gpu/vk_context.cpp" "${VS}/../../engines/gpu/gpu_engine.cpp"
      "${VS}/../../engines/gpu/subtitle_hold.cpp" "${VS}/third_party/pushfps-portable/src/CrosshairHold.cpp" "${PM_VOLK_DIR}/volk.c")
    pm_folder_sources(pm_engine_gpu engines/gpu/*.cpp)
    target_include_directories(pm_engine_gpu PUBLIC "${VS}/../../engines/gpu" "${PM_VULKAN_HEADERS_DIR}/include" "${PM_VOLK_DIR}"
      "${VS}/third_party/nis" PRIVATE "${VS}/../../engines/gpu/spv")
    target_compile_definitions(pm_engine_gpu PUBLIC PMVS_GPU VK_NO_PROTOTYPES)
    target_link_libraries(pm_engine_gpu PUBLIC pm_engine_portable ${CMAKE_DL_LIBS})
    target_link_libraries(pm_engine_portable PUBLIC pm_engine_gpu)   # engine_portable.cpp picks the GPU first
    message(STATUS "PushMPC VLC: portable GPU engine (Vulkan) included")
  else()
    message(STATUS "PushMPC VLC: Vulkan-Headers / volk not found: CPU engine only")
  endif()
endif()

# zero copy on Linux with the GPU engine: VA-API surfaces as dmabufs into the engine and back (src/pm_dmabuf_vk.cpp). It
# needs the SPIR-V of src/vk/*.comp: compiled here with -DPM_GLSLANG=<glslangValidator>, or pre-built headers in
# -DPM_SPV_DIR (CI makes them on the host for the manylinux build). Without them the hardware path copies.
set(PM_GLSLANG "" CACHE FILEPATH "glslangValidator for src/vk/*.comp")
set(PM_SPV_DIR "" CACHE PATH "pre-built pm_dmabuf_*.h")
set(PM_ZEROCOPY OFF)
if(TARGET pm_engine_gpu AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
  set(_db_dir "${CMAKE_CURRENT_BINARY_DIR}/gen")
  if(PM_GLSLANG)
    file(MAKE_DIRECTORY "${_db_dir}")
    foreach(_v IN ITEMS in out8 out16)
      set(_src out)
      set(_def "")
      if(_v STREQUAL "in")
        set(_src in)
      elseif(_v STREQUAL "out16")
        set(_def -DB16)
      endif()
      execute_process(COMMAND "${PM_GLSLANG}" -V --target-env vulkan1.2 ${_def} --vn kSpv_pm_dmabuf_${_v}
                      -o "${_db_dir}/pm_dmabuf_${_v}.h" "${CMAKE_CURRENT_SOURCE_DIR}/src/vk/dmabuf_${_src}.comp" RESULT_VARIABLE _r)
      if(NOT _r EQUAL 0)
        message(FATAL_ERROR "glslangValidator failed on dmabuf_${_src}.comp (${_v})")
      endif()
    endforeach()
  elseif(PM_SPV_DIR)
    set(_db_dir "${PM_SPV_DIR}")
  endif()
  if(EXISTS "${_db_dir}/pm_dmabuf_in.h" AND EXISTS "${_db_dir}/pm_dmabuf_out8.h" AND EXISTS "${_db_dir}/pm_dmabuf_out16.h")
    target_sources(pm_engine_portable PRIVATE src/pm_dmabuf_vk.cpp)
    target_include_directories(pm_engine_portable PRIVATE "${_db_dir}")
    target_compile_definitions(pm_engine_portable PRIVATE PM_DMABUF)
    set(PM_ZEROCOPY ON)
  endif()
endif()
message(STATUS "PushMPC VLC: zero copy (VA-API dmabuf -> GPU engine) ${PM_ZEROCOPY}")

add_library(pushmpc_plugin SHARED ../../platform/display/display_hz.cpp src/engine_pushcore.c src/pm_snap_boot.c src/pm_hw.c src/pm_content.c)
pm_folder_sources(pushmpc_plugin routes/vlc/src/*.c EXCEPT pm_cvpx)
set_target_properties(pushmpc_plugin PROPERTIES PREFIX "lib" OUTPUT_NAME "pushmpc_plugin")
target_include_directories(pushmpc_plugin PRIVATE "${VLC_PLUGIN_INCLUDE}" src "${CMAKE_CURRENT_SOURCE_DIR}/../../engine/content-shim/include")
target_compile_definitions(pushmpc_plugin PRIVATE __PLUGIN__ MODULE_STRING="pushmpc" _FILE_OFFSET_BITS=64 _REENTRANT _THREAD_SAFE)
if(PM_ALT_ENTRY)
  target_compile_definitions(pushmpc_plugin PRIVATE PM_ALT_ENTRY=${PM_ALT_ENTRY})
endif()
target_link_libraries(pushmpc_plugin PRIVATE pm_engine_portable)
if(VLC_CORE_LIB)
  target_link_libraries(pushmpc_plugin PRIVATE "${VLC_CORE_LIB}")
endif()
if(WIN32)
  # libvlc beside libvlccore in VLC's SDK: libvlc_free (src/vlc_owned.h)
  string(REGEX REPLACE "vlccore([^/]*)$" "vlc\\1" VLC_LIB "${VLC_CORE_LIB}")
  target_link_libraries(pushmpc_plugin PRIVATE "${VLC_LIB}")
  # MinGW: one self-contained DLL (libstdc++, libgcc, winpthread inside)
  target_link_options(pushmpc_plugin PRIVATE -static -static-libgcc -static-libstdc++)
  target_link_libraries(pushmpc_plugin PRIVATE user32)
elseif(APPLE)
  target_link_options(pushmpc_plugin PRIVATE -undefined dynamic_lookup)
  # VideoToolbox pictures zero copy into the apple engine and back (guarded: src/pm_cvpx.h)
  target_sources(pushmpc_plugin PRIVATE src/pm_cvpx.c)
  target_link_libraries(pushmpc_plugin PRIVATE "-framework CoreGraphics" "-framework CoreVideo" "-framework CoreFoundation")
else()
  target_link_options(pushmpc_plugin PRIVATE -static-libstdc++ -static-libgcc)
  if(VLC_CORE_LIB)
    target_link_options(pushmpc_plugin PRIVATE -Wl,--no-undefined -Wl,-z,defs)
  endif()
  # without VLC_CORE_LIB (the manylinux2014 release build) libvlccore's symbols stay undefined and resolve from the
  # VLC process at load, as on macOS, so one binary fits every distro's VLC 3.0.x (glibc >= 2.17)
  target_link_libraries(pushmpc_plugin PRIVATE ${CMAKE_DL_LIBS})
endif()

# PushMPC's content library (../../engine/content-shim: what the picture is; the module loads it at run time from its own
# folder and runs without it): built here on Linux and macOS (with the image model, through pmml); on Windows it is built with MSVC next to pm_pushcore.dll (vlc-plugin.yml build-bridge)
option(PM_CONTENT_LIB "build libpushmpc_content with the module (not on Windows)" ON)
if(PM_CONTENT_LIB AND NOT WIN32)
  add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../../engine/content-shim" content-shim)
endif()

# the zero-copy path without VLC: udmabuf surfaces through the GPU engine, compared with the copy path (CI: lavapipe)
option(PM_HDR_ANY_SCREEN "a test build of the Mac's output: PUSHMPC_HDR_ANY_SCREEN=1 shows HDR on a screen without it (scripts/ci/vlc-plugin/macos-hdr-output.sh); never in what people get" OFF)
option(PM_DMABUF_TEST "build pm_dmabuf_test (needs a recent glibc and kernel headers: memfd, udmabuf)" OFF)
if(PM_ZEROCOPY AND PM_DMABUF_TEST)
  add_executable(pm_dmabuf_test tests/pm_dmabuf_test.c)
  target_link_libraries(pm_dmabuf_test PRIVATE pm_engine_portable)
  set_target_properties(pm_dmabuf_test PROPERTIES LINKER_LANGUAGE CXX)
endif()

# a headless check of the engine through the C interface (no VLC needed)
add_executable(pm_deint_tool tests/pm_deint_tool.c)   # the deinterlacer on raw frames (vlc-plugin.yml scores it)
target_link_libraries(pm_deint_tool PRIVATE pm_engine_portable)
set_target_properties(pm_deint_tool PROPERTIES LINKER_LANGUAGE CXX)
add_executable(pm_engine_test ../../tests/e2e/vlc_engine_test.cpp)   # the engine output contract's vlc row (tests/e2e)
target_link_libraries(pm_engine_test PRIVATE pm_engine_portable)
set_target_properties(pm_engine_test PROPERTIES LINKER_LANGUAGE CXX)
include("${CMAKE_CURRENT_LIST_DIR}/../../cmake/test_data.cmake")
pm_test_data(pm_engine_test TABLES route_output.txt)   # its vlc rows beside the exe
# the Mac's hosts with an engine that stands in a call, on stand-ins for Apple's headers and module: here, and on Linux
if(NOT APPLE)
  foreach(_h dlfcn.h CoreVideo/CoreVideo.h)
    file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/apple_stand/${_h}" "#include \"${CMAKE_CURRENT_SOURCE_DIR}/../../tests/support/apple_stand.h\"\n")
  endforeach()
  add_executable(apple_stand_test ../../tests/unit/apple_stand_test.cpp src/engine_portable.cpp)
  target_compile_definitions(apple_stand_test PRIVATE PM_APPLE_MODULE)
  target_include_directories(apple_stand_test BEFORE PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/apple_stand" ../mpv/include ../mpv/engine ../../engine/include ../../engines/apple)
  target_link_libraries(apple_stand_test PRIVATE pm_engine_portable)
  if(MINGW)
    target_link_options(apple_stand_test PRIVATE -static)
  endif()
  if(WIN32)
    add_library(apple_stand_host MODULE ../../tests/unit/apple_stand_host.cpp)
    set_target_properties(apple_stand_host PROPERTIES PREFIX "" LIBRARY_OUTPUT_DIRECTORY "$<TARGET_FILE_DIR:apple_stand_test>")
    target_include_directories(apple_stand_host BEFORE PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/apple_stand")
    add_dependencies(apple_stand_test apple_stand_host)
    if(MINGW)
      target_link_options(apple_stand_host PRIVATE -static)
    endif()
  endif()
endif()
if(WIN32)
  pushmpc_build_stamp(pm_engine_test)   # the stamp carrier of the local vlc and vlcplugin components (scripts/build-pushmpc.cmd)
endif()
if(MINGW)
  target_link_options(pm_engine_test PRIVATE -static)
  target_link_options(pm_deint_tool PRIVATE -static)
endif()

# what VLC made goes back to VLC (src/vlc_owned.h): the module's own files against a VLC whose memory is a heap of its own
if(WIN32 AND PM_BUILD_PLUGIN)
  add_executable(pm_vlc_memory_test tests/pm_vlc_memory_test.c src/options.c src/picture_ring.c src/sub_status.c)
  target_include_directories(pm_vlc_memory_test PRIVATE $<TARGET_PROPERTY:pushmpc_plugin,INCLUDE_DIRECTORIES>)
  target_compile_definitions(pm_vlc_memory_test PRIVATE __PLUGIN__ MODULE_STRING="pm_vlc_memory_test")
  target_link_libraries(pm_vlc_memory_test PRIVATE pm_engine_portable d3d11 dxgi uuid)
  target_link_options(pm_vlc_memory_test PRIVATE -static)
  set_target_properties(pm_vlc_memory_test PROPERTIES LINKER_LANGUAGE CXX)
  # a film through the module's own files without VLC (tests/support/vlc_stand.h)
  add_executable(pm_vlc_film_test ../../tests/e2e/vlc_film_test.cpp ../../tests/support/vlc_stand.c ../../platform/display/display_hz.cpp)
  pm_folder_sources(pm_vlc_film_test routes/vlc/src/*.c EXCEPT pm_cvpx)
  target_include_directories(pm_vlc_film_test PRIVATE $<TARGET_PROPERTY:pushmpc_plugin,INCLUDE_DIRECTORIES>)
  target_compile_definitions(pm_vlc_film_test PRIVATE __PLUGIN__ MODULE_STRING="pushmpc" _FILE_OFFSET_BITS=64 pm_engine_ahead=vlc_stand_ahead pm_engine_push=vlc_stand_push pm_engine_generate=vlc_stand_generate)
  target_link_libraries(pm_vlc_film_test PRIVATE pm_engine_portable d3d11 dxgi uuid user32 psapi)
  target_link_options(pm_vlc_film_test PRIVATE -static)
  set_target_properties(pm_vlc_film_test PROPERTIES LINKER_LANGUAGE CXX)
endif()

# a real VLC in a process of ours, never shown (tests/e2e/vlc-real.py starts it beside an unpacked VLC): it takes VLC's libraries from there
if(WIN32 AND PM_BUILD_PLUGIN AND VLC_CORE_LIB)
  add_executable(vlc_real_host ../../tests/support/vlc_real_host.cpp)
  target_include_directories(vlc_real_host PRIVATE $<TARGET_PROPERTY:pushmpc_plugin,INCLUDE_DIRECTORIES>)
  target_compile_definitions(vlc_real_host PRIVATE __PLUGIN__ MODULE_STRING="vlc_real_host" "gettext_noop(s)=s" "N_(s)=s" "_(s)=(s)")
  target_link_libraries(vlc_real_host PRIVATE "${VLC_CORE_LIB}" "${VLC_LIB}" d3d11 dbghelp user32)
  target_link_options(vlc_real_host PRIVATE -static)
endif()

# ---- Windows: PushMPC's fork of VLC 3.0.24's Direct3D 11 output (display/vlc3, LGPL-2.1+) with NIS upscaling on any
# GPU: libpushmpc_d3d11_plugin.dll (vout=pushmpc_d3d11); the VLC sources come from fetch-vlc-sources.sh (tarball +
# PushMPC patch). NIS 1.0.3 (MIT) from routes/vapoursynth/third_party/nis; its HLSL is
# embedded at build time and compiled at run time with the system's d3dcompiler_47.dll.
if(WIN32 AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/display/vlc3/modules/video_output/win32/direct3d11.c")   # display/vlc3/fetch-vlc-sources.sh first
  set(D3 "${CMAKE_CURRENT_SOURCE_DIR}/display/vlc3/modules")
  set(NISDIR "${VS}/third_party/nis")
  pm_read(_nis_src "${NISDIR}/NIS_Scaler.h")
  file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/gen/pm_nis_shader.h"
       "// generated from NIS_Scaler.h (NVIDIA Image Scaling 1.0.3, MIT)\nstatic const char kPmNisScalerHlsl[] = R\"PMNIS(${_nis_src})PMNIS\";\n")
  # SDR to HDR (pm_hdr_d3d11): the core's own curve text in the output's pixel shader; its test also runs the core's stage itself
  foreach(_f sdr_curve.hlsli sdr_curve.hlsl light.hlsli colour_vision.hlsli seen_sure.hlsli colour_vision.hlsl)
    pm_read(_src "${CMAKE_CURRENT_SOURCE_DIR}/../../engine/shaders/${_f}")
    string(MAKE_C_IDENTIFIER "pm_${_f}" _n)
    file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/gen/${_n}.h" "// generated from engine/shaders/${_f}\nstatic const char k_${_n}[] = R\"PMCURVE(${_src})PMCURVE\";\n")
  endforeach()
  set(D3D11_FORK_SOURCES
    ${D3}/video_output/win32/direct3d11.c ${D3}/video_output/win32/common.c ${D3}/video_output/win32/events.c
    ${D3}/video_output/win32/pm_sensors_stub.c ${D3}/video_output/win32/win32touch.c ${D3}/video_output/win32/d3d11_quad.c
    ${D3}/video_output/win32/d3d11_shaders.c ${D3}/video_output/win32/d3d11_scaler.cpp
    ${D3}/video_output/win32/d3d11_tonemap.cpp ${D3}/video_output/win32/pm_nis_d3d11.cpp ${D3}/video_output/win32/pm_yuv_d3d11.cpp src/pm_film.c ${D3}/video_output/win32/pm_again_d3d11.cpp ${D3}/video_output/win32/pm_shaders_d3d11.cpp
    ${D3}/video_output/win32/pm_pcsr_d3d11.cpp ${D3}/video_output/win32/pm_hdr_d3d11.cpp ${D3}/video_output/win32/pm_vision_d3d11.cpp
    ${D3}/video_chroma/d3d11_fmt.c ${D3}/video_chroma/dxgi_fmt.c ${D3}/video_chroma/copy.c)
  add_library(pushmpc_d3d11_plugin SHARED ${D3D11_FORK_SOURCES})
  set_target_properties(pushmpc_d3d11_plugin PROPERTIES PREFIX "lib" OUTPUT_NAME "pushmpc_d3d11_plugin")
  target_include_directories(pushmpc_d3d11_plugin PRIVATE "${VLC_PLUGIN_INCLUDE}" "${D3}/../include" "${D3}/video_output" "${D3}/video_output/win32"
                             "${NISDIR}" "${CMAKE_CURRENT_BINARY_DIR}/gen"
                             # pushcore's upscaler (pm_pcsr_d3d11): the bridge's C header (loaded at run time), the anime
                             # models and Auto's pick, and the Kodi add-on's switch that follows the measured class
                             "${CMAKE_CURRENT_SOURCE_DIR}/pushcore_bridge" "${CMAKE_CURRENT_SOURCE_DIR}/../kodi/src/engine"
                             "${CMAKE_CURRENT_SOURCE_DIR}/src")   # pm_film.h, the filter's too
  target_compile_definitions(pushmpc_d3d11_plugin PRIVATE __PLUGIN__ MODULE_STRING="pushmpc_d3d11" MODULE_NAME_IS_direct3d11
                             _WIN32_WINNT=0x0601 WINVER=0x0601 COBJMACROS "gettext_noop(s)=s" "N_(s)=s" "_(s)=vlc_gettext(s)")
  # what VLC's own config.h sets for this module (without HAVE_ID3D11VIDEODECODER the output never creates its staging
  # texture for software-decoded pictures and crashes in Prepare; the other two give the HDR detection and render fence)
  include(CheckIncludeFile)
  check_include_file(d3d11_4.h PM_HAVE_D3D11_4_H)
  check_include_file(dxgi1_6.h PM_HAVE_DXGI1_6_H)
  target_compile_definitions(pushmpc_d3d11_plugin PRIVATE HAVE_ID3D11VIDEODECODER
                             $<$<BOOL:${PM_HAVE_D3D11_4_H}>:HAVE_D3D11_4_H> $<$<BOOL:${PM_HAVE_DXGI1_6_H}>:HAVE_DXGI1_6_H>)
  message(STATUS "pushmpc_d3d11: d3d11_4.h ${PM_HAVE_D3D11_4_H}, dxgi1_6.h ${PM_HAVE_DXGI1_6_H}")
  target_compile_options(pushmpc_d3d11_plugin PRIVATE -Wno-unknown-pragmas -Wno-deprecated-declarations
    # vlc_threads.h calls poll(), which VLC's own tree declares in its compat layer: Winsock's WSAPoll for the C++ files
    "$<$<COMPILE_LANGUAGE:CXX>:SHELL:-include winsock2.h>" "$<$<COMPILE_LANGUAGE:CXX>:-Dpoll=WSAPoll>")
  if(VLC_CORE_LIB)
    target_link_libraries(pushmpc_d3d11_plugin PRIVATE "${VLC_CORE_LIB}" "${VLC_LIB}")
  endif()
  target_link_libraries(pushmpc_d3d11_plugin PRIVATE uuid gdi32 ole32 user32 dxgi d3d11 ws2_32)
  target_link_options(pushmpc_d3d11_plugin PRIVATE -static -static-libgcc -static-libstdc++)

  # the NIS upscaler on WARP without VLC (CI)
  add_executable(pm_nis_test display/tests/pm_nis_test.cpp ${D3}/video_output/win32/pm_nis_d3d11.cpp ${D3}/video_output/win32/pm_yuv_d3d11.cpp)
  target_include_directories(pm_nis_test PRIVATE "${VLC_PLUGIN_INCLUDE}" "${D3}/video_output/win32" "${NISDIR}" "${CMAKE_CURRENT_BINARY_DIR}/gen")
  target_compile_definitions(pm_nis_test PRIVATE _WIN32_WINNT=0x0601 COBJMACROS poll=WSAPoll)
  target_compile_options(pm_nis_test PRIVATE "SHELL:-include winsock2.h")
  target_link_libraries(pm_nis_test PRIVATE d3d11 dxgi uuid ws2_32)
  target_link_options(pm_nis_test PRIVATE -static)

  # the output itself, on WARP without VLC (CI): a film with PushMPC's curve against the core's stage; one film after another
  foreach(_t pm_hdr_test pm_next_test)
    set(_of ${D3D11_FORK_SOURCES})
    list(REMOVE_ITEM _of "${D3}/video_output/win32/d3d11_tonemap.cpp")   # rtx_stand.cpp has it in it
    add_executable(${_t} display/tests/${_t}.cpp display/tests/rtx_stand.cpp ${_of})
    foreach(_p INCLUDE_DIRECTORIES COMPILE_DEFINITIONS COMPILE_OPTIONS)   # built as the plug-in is
      set_target_properties(${_t} PROPERTIES ${_p} "$<TARGET_PROPERTY:pushmpc_d3d11_plugin,${_p}>")
    endforeach()
    target_link_libraries(${_t} PRIVATE d3d11 dxgi d3dcompiler_47 uuid gdi32 ole32 user32 ws2_32)
    target_link_options(${_t} PRIVATE -static)
  endforeach()

  # the filter's zero-copy path reads VLC's D3D11 pictures: its layout copy against VLC 3.0.24's own headers (compile only)
  add_library(pm_d3d11_layout_check OBJECT tests/pm_d3d11_layout_check.c)
  target_include_directories(pm_d3d11_layout_check PRIVATE "${VLC_PLUGIN_INCLUDE}" "${D3}" "${D3}/../include")
  target_compile_definitions(pm_d3d11_layout_check PRIVATE __PLUGIN__ MODULE_STRING="pm_check" HAVE_ID3D11VIDEODECODER
                             _WIN32_WINNT=0x0601 WINVER=0x0601 COBJMACROS)
endif()

# what both OpenGL output forks (Linux, macOS) are made of beside VLC's own files; the texts of the SDR to HDR curve and of Colour vision assist are made here of the core's (cmake/shared_glsl.cmake)
set(PM_GL_FORK "${CMAKE_CURRENT_SOURCE_DIR}/display/vlc3/modules/video_output/opengl")
if(NOT WIN32 AND EXISTS "${PM_GL_FORK}/vout_helper.c")   # display/vlc3/fetch-vlc-sources.sh first
  include("${CMAKE_CURRENT_LIST_DIR}/../../cmake/shared_glsl.cmake")
  pm_shared_glsl(_src sdr_curve)
  file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/gen/pm_sdr_curve_glsl.h" "// generated from engine/shaders/sdr_curve.hlsli\nstatic const char k_pm_sdr_curve_glsl[] = R\"PMCURVE(${_src})PMCURVE\";\n")
  pm_shared_glsl(_src sdr_curve light colour_vision)
  file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/gen/pm_seen_glsl.h" "// generated from engine/shaders/sdr_curve.hlsli, light.hlsli, colour_vision.hlsli\nstatic const char k_pm_seen_glsl[] = R\"PMSEEN(${_src})PMSEEN\";\n")
  set(PM_GL_SOURCES ${PM_GL_FORK}/vout_helper.c ${PM_GL_FORK}/fragment_shaders.c ${PM_GL_FORK}/converter_sw.c ${PM_GL_FORK}/pm_glpass.c ${PM_GL_FORK}/pm_glpace.cpp ${PM_GL_FORK}/pm_glscale.c ${PM_GL_FORK}/pm_glhdr.cpp ${PM_GL_FORK}/pm_glvision.cpp ${PM_GL_FORK}/pm_gluser.cpp src/pm_film.c)
  set(PM_GL_INCLUDES "${VLC_PLUGIN_INCLUDE}" "${PM_GL_FORK}" "${PM_GL_FORK}/../../../include" "${CMAKE_CURRENT_BINARY_DIR}/gen" "${CMAKE_CURRENT_SOURCE_DIR}/src")
  # an ordinary film in HDR through this, without a window: needs a VLC (its libvlccore; libvlc lies beside it), so it is built by name alone (vlc-plugin.yml)
  get_filename_component(_vlc "${VLC_CORE_LIB}" DIRECTORY)
  file(GLOB _vlc "${_vlc}/libvlc.so*" "${_vlc}/libvlc.dylib")
  if(VLC_CORE_LIB AND _vlc)
    list(GET _vlc 0 _vlc)
    add_executable(pm_glhdr_test EXCLUDE_FROM_ALL ../../tests/e2e/vlc_glhdr_test.cpp ${PM_GL_SOURCES} ${PM_GL_FORK}/pm_glturn.cpp src/shown.cpp ../../platform/store/stored_c.cpp)
    target_include_directories(pm_glhdr_test PRIVATE ${PM_GL_INCLUDES})
    target_compile_definitions(pm_glhdr_test PRIVATE __PLUGIN__ MODULE_STRING="pm_glhdr_test" _GNU_SOURCE "gettext_noop(s)=s" "N_(s)=s" "_(s)=vlc_gettext(s)")
    target_compile_options(pm_glhdr_test PRIVATE -Wno-deprecated-declarations)
    target_link_libraries(pm_glhdr_test PRIVATE "${VLC_CORE_LIB}" "${_vlc}" m ${CMAKE_DL_LIBS})
    if(APPLE)
      target_sources(pm_glhdr_test PRIVATE ${PM_GL_FORK}/pm_compat.c)
      target_compile_definitions(pm_glhdr_test PRIVATE HAVE_GL_CORE_SYMBOLS GL_SILENCE_DEPRECATION)
      target_compile_options(pm_glhdr_test PRIVATE "SHELL:-include ${PM_GL_FORK}/pm_compat.h")
      target_link_libraries(pm_glhdr_test PRIVATE "-framework OpenGL" "-framework CoreFoundation")
      # the layer a Mac shows it with, in a window of its own
      enable_language(OBJC OBJCXX)
      add_executable(pm_layer_test EXCLUDE_FROM_ALL ../../tests/e2e/vlc_layer_test.mm ${PM_GL_FORK}/../pm_layer_macosx.m)
      target_include_directories(pm_layer_test PRIVATE "${VLC_PLUGIN_INCLUDE}")
      target_compile_definitions(pm_layer_test PRIVATE __PLUGIN__ MODULE_STRING="pm_layer_test" GL_SILENCE_DEPRECATION "gettext_noop(s)=s" "N_(s)=s" "_(s)=vlc_gettext(s)")
      set_target_properties(pm_layer_test PROPERTIES OBJCXX_STANDARD 20)
      target_link_libraries(pm_layer_test PRIVATE "${VLC_CORE_LIB}" "${_vlc}" "-framework OpenGL" "-framework Cocoa" "-framework QuartzCore")
    else()
      target_link_libraries(pm_glhdr_test PRIVATE EGL)
    endif()
  endif()
endif()

# ---- Linux: PushMPC's fork of VLC 3.0.24's OpenGL output (display/vlc3, LGPL-2.1+) with FSR 1 upscaling on any GPU:
# libpushmpc_gl_plugin.so (vout=pushmpc_gl). It takes VLC's own OpenGL providers (glx, egl) and glconv modules (VA-API,
# VDPAU), resolves every GL function through the provider (no libGL link) and, like the filter, only needs libvlccore and
# the C library.
if(UNIX AND NOT APPLE AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/display/vlc3/modules/video_output/opengl/display.c")
  add_library(pushmpc_gl_plugin SHARED ${PM_GL_FORK}/display.c ${PM_GL_SOURCES})
  set_target_properties(pushmpc_gl_plugin PROPERTIES PREFIX "lib" OUTPUT_NAME "pushmpc_gl_plugin")
  target_include_directories(pushmpc_gl_plugin PRIVATE ${PM_GL_INCLUDES})
  if(PM_GL_INCLUDE)
    target_include_directories(pushmpc_gl_plugin PRIVATE "${PM_GL_INCLUDE}")
  endif()
  target_compile_definitions(pushmpc_gl_plugin PRIVATE __PLUGIN__ MODULE_STRING="pushmpc_gl" _GNU_SOURCE
                             "gettext_noop(s)=s" "N_(s)=s" "_(s)=vlc_gettext(s)")
  if(PM_ALT_ENTRY)
    target_compile_definitions(pushmpc_gl_plugin PRIVATE PM_ALT_ENTRY=${PM_ALT_ENTRY})
  endif()
  target_compile_options(pushmpc_gl_plugin PRIVATE -Wno-deprecated-declarations)
  target_link_libraries(pushmpc_gl_plugin PRIVATE m)
  target_link_options(pushmpc_gl_plugin PRIVATE -static-libstdc++ -static-libgcc)   # as the filter: only libvlccore and the C library
  if(VLC_CORE_LIB)
    target_link_libraries(pushmpc_gl_plugin PRIVATE "${VLC_CORE_LIB}")
  endif()
endif()

# ---- macOS: PushMPC's fork of VLC 3.0.24's macOS OpenGL output (macosx.m + the same vout_helper patch as pushmpc_gl):
# libpushmpc_macosx_plugin.dylib (vout=pushmpc_macosx), FSR 1 upscaling. It takes its window from VLC's macosx interface
# (or a drawable-nsobject), like VLC's own macosx output.
if(APPLE AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/display/vlc3/modules/video_output/macosx.m")
  enable_language(OBJC)
  set(MVO "${CMAKE_CURRENT_SOURCE_DIR}/display/vlc3/modules/video_output")
  add_library(pushmpc_macosx_plugin SHARED ${MVO}/macosx.m ${MVO}/pm_layer_macosx.m ${PM_GL_SOURCES} ${MVO}/opengl/pm_glturn.cpp ${MVO}/opengl/pm_compat.c)
  set_target_properties(pushmpc_macosx_plugin PROPERTIES PREFIX "lib" OUTPUT_NAME "pushmpc_macosx_plugin")
  target_include_directories(pushmpc_macosx_plugin PRIVATE ${PM_GL_INCLUDES} "${MVO}")
  # VLCOpenGLVideoView renamed: VLC's own macosx output defines the same Objective-C class in the same process
  target_compile_definitions(pushmpc_macosx_plugin PRIVATE __PLUGIN__ MODULE_STRING="pushmpc_macosx" HAVE_GL_CORE_SYMBOLS
                             VLCOpenGLVideoView=PushMPCOpenGLVideoView
                             GL_SILENCE_DEPRECATION "gettext_noop(s)=s" "N_(s)=s" "_(s)=vlc_gettext(s)")
  # strverscmp / sincosf: VLC takes them from its compat layer, which plugins built outside its tree do not have
  target_compile_options(pushmpc_macosx_plugin PRIVATE -Wno-deprecated-declarations "SHELL:-include ${MVO}/opengl/pm_compat.h")
  target_link_options(pushmpc_macosx_plugin PRIVATE -undefined dynamic_lookup)
  if(PM_HDR_ANY_SCREEN)
    target_compile_definitions(pushmpc_macosx_plugin PRIVATE PM_HDR_ANY_SCREEN=1)
  endif()
  target_link_libraries(pushmpc_macosx_plugin PRIVATE "-framework OpenGL" "-framework Cocoa" "-framework QuartzCore")
endif()

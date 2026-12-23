# A MinGW-w64 toolchain out of one zig.exe (PUSHMPC_ZIG: clang, lld and MinGW-w64's headers), for the parts that are no MSVC
# build: VLC's plug-ins on a Windows PC (scripts/build-pushmpc.cmd vlcplugin). The cloud builds them with Debian's MinGW-w64.
# Read twice: as the toolchain file, then after CMake's own MinGW rules, which name a plain ar and windres.
if(NOT CMAKE_USER_MAKE_RULES_OVERRIDE)
  set(CMAKE_USER_MAKE_RULES_OVERRIDE "${CMAKE_CURRENT_LIST_FILE}")
  set(CMAKE_SYSTEM_NAME Windows)
  set(CMAKE_SYSTEM_PROCESSOR AMD64)
  file(TO_CMAKE_PATH "$ENV{PUSHMPC_ZIG}" _zig)
  set(CMAKE_C_COMPILER "${_zig}" cc -target x86_64-windows-gnu)
  set(CMAKE_CXX_COMPILER "${_zig}" c++ -target x86_64-windows-gnu)
  set(CMAKE_C_FLAGS_INIT "-Wno-error=implicit-function-declaration")   # VLC's vlc_threads.h calls poll(): a warning of GCC, an error of clang
  set(CMAKE_AR "${_zig}" CACHE FILEPATH "")
  set(CMAKE_RANLIB "${_zig}" CACHE FILEPATH "")
  set(CMAKE_RC_COMPILER "${_zig}")
endif()
set(CMAKE_RC_COMPILE_OBJECT "<CMAKE_RC_COMPILER> rc <DEFINES> <INCLUDES> /fo <OBJECT> -- <SOURCE>")
foreach(l C CXX)
  set(CMAKE_${l}_ARCHIVE_CREATE "<CMAKE_AR> ar qc <TARGET> <LINK_FLAGS> <OBJECTS>")
  set(CMAKE_${l}_ARCHIVE_APPEND "<CMAKE_AR> ar q <TARGET> <LINK_FLAGS> <OBJECTS>")
  set(CMAKE_${l}_ARCHIVE_FINISH "<CMAKE_RANLIB> ranlib <TARGET>")
endforeach()

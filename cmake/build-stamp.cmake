# The build stamp: scripts/build-stamp.ps1 -Id writes it to <build>/build_stamp.h (PUSHMPC_STAMP_H) as PUSHMPC_BUILD_STAMP,
# so an id change is an RC compile + relink, never a reconfigure. Each carrier's version resource includes that header and
# names it as "BuildStamp"; pushmpc_build_stamp(<target>) adds such a resource to a target that has none of its own.
# pm_read(<var> <file>): file(READ) that also makes the file a configure input, so the stamp sees it (check-size.ps1
# refuses a bare file(READ) in a CMakeLists.txt that includes this file). include() at directory scope.
set(PUSHMPC_STAMP_H "${CMAKE_BINARY_DIR}/build_stamp.h")
if(NOT EXISTS "${PUSHMPC_STAMP_H}")
  file(WRITE "${PUSHMPC_STAMP_H}" "#define PUSHMPC_BUILD_STAMP \"unsealed\"\n")
endif()
function(pm_read var file)
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${file}")
  file(READ "${file}" _c ${ARGN})   # HEX: a picture
  set(${var} "${_c}" PARENT_SCOPE)
endfunction()
if(WIN32)
  enable_language(RC)
  file(CONFIGURE OUTPUT "${CMAKE_BINARY_DIR}/build_stamp.rc" CONTENT "#include \"${PUSHMPC_STAMP_H}\"\n1 VERSIONINFO\nBEGIN\n BLOCK \"StringFileInfo\"\n BEGIN\n  BLOCK \"040904b0\"\n  BEGIN\n   VALUE \"BuildStamp\", PUSHMPC_BUILD_STAMP\n  END\n END\nEND\n")
endif()
function(pushmpc_build_stamp target)
  set_property(SOURCE "${CMAKE_BINARY_DIR}/build_stamp.rc" APPEND PROPERTY OBJECT_DEPENDS "${PUSHMPC_STAMP_H}")   # not every RC compiler lists its includes
  target_sources(${target} PRIVATE "${CMAKE_BINARY_DIR}/build_stamp.rc")
endfunction()

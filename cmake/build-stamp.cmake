# The build stamp (scripts/build-stamp.ps1, passed by scripts/build-pushmpc.cmd as PUSHMPC_BUILD_STAMP) as the "BuildStamp"
# of a version resource, for targets that have none of their own (a binary holds one: the core, filter, updater and Setup
# carry the same value in theirs). include() this file at directory scope (Windows only), then pushmpc_build_stamp(<target>).
enable_language(RC)
file(CONFIGURE OUTPUT "${CMAKE_BINARY_DIR}/build_stamp.rc" CONTENT "1 VERSIONINFO\nBEGIN\n BLOCK \"StringFileInfo\"\n BEGIN\n  BLOCK \"040904b0\"\n  BEGIN\n   VALUE \"BuildStamp\", \"${PUSHMPC_BUILD_STAMP}\"\n  END\n END\nEND\n")
function(pushmpc_build_stamp target)
  target_sources(${target} PRIVATE "${CMAKE_BINARY_DIR}/build_stamp.rc")
endfunction()

# Guard against an MSVC x64 optimiser bug (seen in cl 19.44 and 19.52 at /O2 and /Ox): in a counted loop whose body
# starts with "if (i == K) <call or store>;" followed by a comparison of i, the loop unroller can treat iteration K as
# the first one and drop the iterations before it. /d2NoLUR turns that unroller off (measured cost: about -0.02 % of the
# instructions); it is an undocumented switch, so a toolset without it stops the build with error C1007 instead of
# silently going back to the bug. tests/msvc-loop-guard.cpp checks it on every Windows CI build.
# Included by every CMake project of this repository, and passed to PushFPS's build as CMAKE_PROJECT_INCLUDE. Not for
# /GL builds (the switch does not reach link-time code generation; nothing here uses /GL).
# /bigobj: an object file may hold more than 65,279 sections (error C1128); a host that takes in the whole plan has that many. Other compilers have no such limit
# the names of the headers a new file can put itself in front of (scripts/header-names.ps1, beside the build files): the list's hash stands on every compile line and
# nothing reads it. A header that would be found first from now on, or that __has_include finds now, changes the list, and with it what ninja and ccache take for the same compile
set(_names "${CMAKE_BINARY_DIR}/header-names.txt")
if(EXISTS "${_names}")
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_names}")
  file(SHA256 "${_names}" _hash)
  string(SUBSTRING "${_hash}" 0 12 _hash)
  add_compile_definitions(PM_HEADER_NAMES=${_hash})
endif()
# /experimental:deterministic /pathmap: an object names its sources from the checkout's root (logic\x.cpp), in __FILE__, in debug records and in the names cl
# makes for unnamed namespaces and lambdas. So no program holds a folder of the PC that built it, and two checkouts compile the same bytes
get_filename_component(_root "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
file(TO_NATIVE_PATH "${_root}" _root)
foreach(lang C CXX)
  add_compile_options("$<$<COMPILE_LANG_AND_ID:${lang},MSVC>:/d2NoLUR;/bigobj;/experimental:deterministic;/pathmap:${_root}\\=>")
endforeach()

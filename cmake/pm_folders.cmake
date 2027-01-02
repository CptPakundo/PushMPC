# Where sources are found, the same for every build of this repository (pm_data_root.cmake includes this file, and every
# project includes that one before its first target). The repository root is an include folder, so a header anywhere is
# "logic/picture/cut.h" from anywhere. pm_folder_sources(<target> <pattern>... [EXCEPT <name>...]) compiles every file the
# patterns name (relative to the root) into the target, without a line per file: a new file is picked up by the next build
# and moves its stamp. A folder that does not exist yet gives nothing. EXCEPT: file names without extension that another
# target or an option of this one owns.
get_filename_component(PM_REPO_ROOT "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
include_directories("${PM_REPO_ROOT}")
function(pm_folder_sources target)
  cmake_parse_arguments(_a "" "" "EXCEPT" ${ARGN})
  list(TRANSFORM _a_UNPARSED_ARGUMENTS PREPEND "${PM_REPO_ROOT}/")
  file(GLOB _f CONFIGURE_DEPENDS LIST_DIRECTORIES false ${_a_UNPARSED_ARGUMENTS})
  foreach(_e IN LISTS _a_EXCEPT)
    list(FILTER _f EXCLUDE REGEX "/${_e}\\.[a-z]+$")
  endforeach()
  if(_f)
    target_sources(${target} PRIVATE ${_f})
  endif()
endfunction()

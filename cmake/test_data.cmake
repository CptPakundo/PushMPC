# pm_test_data(<target>... TABLES <leaf or full path>...): the named tables of tests/data, or files that lie elsewhere, in data/ beside the targets' exes (one folder),
# where tests/row_table.h reads them, so a program run from an artifact or a copy carries its tables. The first target owns the
# folder's one copy step (after its link); the others build after it. The tables are link inputs of every target: an edit
# relinks them (Ninja/Makefiles; a fresh build anyway on the cloud), the copy follows, and the build stamp sees the tables. So does a table more or less: the
# list is a link input too, and what an earlier list put there goes.
if(CMAKE_SCRIPT_MODE_FILE)   # the copy step: -DLIST=<this build's list> -DTO=<data folder>
  set(_had)
  if(EXISTS "${TO}/tables.txt")
    file(STRINGS "${TO}/tables.txt" _had)
  endif()
  file(STRINGS "${LIST}" _now)
  foreach(t ${_had})
    get_filename_component(n "${t}" NAME)
    file(REMOVE "${TO}/${n}")
  endforeach()
  file(COPY ${_now} "${LIST}" DESTINATION "${TO}")
  get_filename_component(n "${LIST}" NAME)
  file(RENAME "${TO}/${n}" "${TO}/tables.txt")
  return()
endif()
function(pm_test_data)
  cmake_parse_arguments(_t "" "" "TABLES" ${ARGN})
  list(TRANSFORM _t_TABLES PREPEND "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../tests/data/" REGEX "^[^/:][^:]*$")   # a relative one
  list(POP_FRONT _t_UNPARSED_ARGUMENTS owner)
  set(_list "${CMAKE_CURRENT_BINARY_DIR}/${owner}-tables.txt")
  list(JOIN _t_TABLES "\n" _names)
  file(CONFIGURE OUTPUT "${_list}" CONTENT "${_names}\n" @ONLY)   # written when it differs
  list(APPEND _t_TABLES "${_list}")
  foreach(t ${owner} ${_t_UNPARSED_ARGUMENTS})
    set_property(TARGET ${t} APPEND PROPERTY LINK_DEPENDS ${_t_TABLES})
  endforeach()
  foreach(t ${_t_UNPARSED_ARGUMENTS})
    add_dependencies(${t} ${owner})
  endforeach()
  add_custom_command(TARGET ${owner} POST_BUILD COMMAND ${CMAKE_COMMAND} "-DLIST=${_list}" "-DTO=$<TARGET_FILE_DIR:${owner}>/data" -P "${CMAKE_CURRENT_FUNCTION_LIST_FILE}" VERBATIM)
endfunction()

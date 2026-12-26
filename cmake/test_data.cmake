# pm_test_data(<target>... TABLES <leaf>...): the named tables of tests/data in data/ beside the targets' exes (one folder),
# where tests/row_table.h reads them, so a program run from an artifact or a copy carries its tables. The first target owns the
# folder's one copy step (after its link); the others build after it. The tables are link inputs of every target: an edit
# relinks them (Ninja/Makefiles; a fresh build anyway on the cloud), the copy follows, and the build stamp sees the tables.
function(pm_test_data)
  cmake_parse_arguments(_t "" "" "TABLES" ${ARGN})
  list(TRANSFORM _t_TABLES PREPEND "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../tests/data/")
  list(POP_FRONT _t_UNPARSED_ARGUMENTS owner)
  foreach(t ${owner} ${_t_UNPARSED_ARGUMENTS})
    set_property(TARGET ${t} APPEND PROPERTY LINK_DEPENDS ${_t_TABLES})
  endforeach()
  foreach(t ${_t_UNPARSED_ARGUMENTS})
    add_dependencies(${t} ${owner})
  endforeach()
  add_custom_command(TARGET ${owner} POST_BUILD COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:${owner}>/data"
                     COMMAND ${CMAKE_COMMAND} -E copy ${_t_TABLES} "$<TARGET_FILE_DIR:${owner}>/data")
endfunction()

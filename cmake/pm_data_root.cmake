# pm_data_root: the Windows bodies of engine/include/pushmpc/pm_data_root.h (engine/src/pm_data_root.cpp) as one static
# library each binary links (its module walk resolves the binary that linked it); off Windows the header is inline and
# this is an empty interface target, so every host writes one unconditional target_link_libraries(<t> PRIVATE pm_data_root).
include("${CMAKE_CURRENT_LIST_DIR}/pm_folders.cmake")   # the include root and pm_folder_sources, for every target here
if(NOT TARGET pm_data_root)
  if(WIN32)
    add_library(pm_data_root STATIC "${CMAKE_CURRENT_LIST_DIR}/../engine/src/pm_data_root.cpp")
    target_compile_features(pm_data_root PRIVATE cxx_std_20)   # the settings reader (logic/settings/stored.h) is C++20
    target_compile_definitions(pm_data_root PRIVATE UNICODE _UNICODE)
    target_link_libraries(pm_data_root PUBLIC shell32 ole32 advapi32 uuid pdh)
  else()
    add_library(pm_data_root INTERFACE)
  endif()
endif()
# every target this directory (and its subdirectories) creates from here on links it: a static library costs a binary
# nothing it does not call, and no target that reaches the header through another header can miss it
link_libraries(pm_data_root)
# every test program tests/suites.json names gets a world of its own before its main, whoever starts it (tests/support/own_world.cpp):
# at the end of this directory, for the ones that exist by then
if(WIN32)
  function(pm_own_world)
    set(_table "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../tests/suites.json")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_table}")
    file(READ "${_table}" _t)
    string(JSON _n LENGTH "${_t}" suites)
    math(EXPR _n "${_n} - 1")
    foreach(_i RANGE ${_n})
      string(JSON _suite MEMBER "${_t}" suites ${_i})
      if(TARGET ${_suite})
        get_target_property(_has ${_suite} PM_OWN_WORLD)
        if(NOT _has)
          target_sources(${_suite} PRIVATE "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../tests/support/own_world.cpp")
          set_target_properties(${_suite} PROPERTIES PM_OWN_WORLD ON)
        endif()
      endif()
    endforeach()
  endfunction()
  cmake_language(DEFER CALL pm_own_world)
endif()

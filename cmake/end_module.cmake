# pm_end_module(<program that has tests/contract/calls.cpp>): the small library its row loads and lets go of. Hidden, as the product's own are: a visible static of an inline function would keep it loaded by itself
function(pm_end_module program)
  add_library(end_module MODULE "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../tests/support/end_module.cpp")
  target_include_directories(end_module PRIVATE "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/..")
  set_target_properties(end_module PROPERTIES PREFIX "" CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON
      LIBRARY_OUTPUT_DIRECTORY "$<TARGET_FILE_DIR:${program}>")
  target_link_libraries(end_module PRIVATE ${CMAKE_DL_LIBS})
  target_link_libraries(${program} PRIVATE ${CMAKE_DL_LIBS})
  target_compile_definitions(${program} PRIVATE "PM_END_MODULE=\"$<TARGET_FILE:end_module>\"")
  add_dependencies(${program} end_module)
endfunction()

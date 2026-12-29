# pmml.cmake: how a host takes pmml and ContentDetect's image model, in one place. include() it, then
#   pm_pmml([TOOLS])                         pmml in this build tree, once; TOOLS: its programs are built with the tree too
#   pm_image_model(<target> [PUBLIC] [LATE]) the target tells drawn from filmed with the image model (engine/include/pushmpc/content_model.h).
#                                            PUBLIC: whoever links it as well. LATE: a DLL that a player loads brings no d3d12.dll with it (pmml's
#                                            DirectML asks for that one when it is used)
#   pm_no_image_model(<target> [PUBLIC])     the target does without it, on purpose
# A target that includes content_model.h and calls neither does not build.
function(pm_pmml)
  cmake_parse_arguments(PARSE_ARGV 0 A "TOOLS" "" "")
  if(TARGET pmml)
    return()
  endif()
  if(A_TOOLS)
    add_subdirectory("${CMAKE_CURRENT_FUNCTION_LIST_DIR}" "${CMAKE_BINARY_DIR}/pmml")
  else()
    add_subdirectory("${CMAKE_CURRENT_FUNCTION_LIST_DIR}" "${CMAKE_BINARY_DIR}/pmml" EXCLUDE_FROM_ALL)
  endif()
endfunction()

function(pm_image_model tgt)
  cmake_parse_arguments(PARSE_ARGV 1 A "PUBLIC;LATE" "" "")
  pm_pmml()
  set(_as PRIVATE)
  if(A_PUBLIC)
    set(_as PUBLIC)
  endif()
  target_link_libraries(${tgt} ${_as} pmml)
  target_compile_definitions(${tgt} ${_as} PUSHMPC_CONTENT_MODEL=1)
  if(A_LATE AND MSVC)
    target_link_libraries(${tgt} PRIVATE delayimp)
    target_link_options(${tgt} PRIVATE /DELAYLOAD:d3d12.dll)
  endif()
endfunction()

function(pm_no_image_model tgt)
  cmake_parse_arguments(PARSE_ARGV 1 A "PUBLIC" "" "")
  set(_as PRIVATE)
  if(A_PUBLIC)
    set(_as PUBLIC)
  endif()
  target_compile_definitions(${tgt} ${_as} PUSHMPC_CONTENT_MODEL=0)
endfunction()

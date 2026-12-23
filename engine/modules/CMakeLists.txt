# The engine's parts (include/pushmpc/method_abi.h): one folder per part, each with its own CMakeLists.txt, found by itself, so a
# new part changes no shared file. pm_methods = the base's side: the host, the install record's reader and every part's forwarder (the part's folder adds its
# forward.cpp), a static library the engine's pipeline hands to every binary that links it.
add_library(pm_methods STATIC "${CMAKE_CURRENT_SOURCE_DIR}/../src/method_host.cpp" "${CMAKE_CURRENT_SOURCE_DIR}/../src/installed_parts.cpp")
target_include_directories(pm_methods PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/../include")
target_link_libraries(pm_methods PUBLIC veyra_base d3d12 dxgi)
add_custom_target(pm_parts)   # every part; pushmpc_release takes it

# pm_part(<id> FORWARD <file>... SOURCES <file>... [SHADERS <name>...] [SHADERS_SM66 <name>...]): <id>.dll in <folder of pushcore.dll>/modules/<id>, its compiled
# shaders beside it in shaders/. SOURCES: a name below the engine tree's src/ moves: the base does not build it any more, whichever
# CMakeLists.txt names it there; a full path is built into the part only. SHADERS: names below the engine tree's shaders/, compiled by
# the engine's own rule (SHADERS_SM66: its rule for shader model 6.6 with 16-bit types). The caller adds its vendor's headers and libraries to the target <id>.
function(pm_part id)
  cmake_parse_arguments(_p "" "" "FORWARD;SOURCES;SHADERS;SHADERS_SM66" ${ARGN})
  list(TRANSFORM _p_FORWARD PREPEND "${CMAKE_CURRENT_SOURCE_DIR}/")
  target_sources(pm_methods PRIVATE ${_p_FORWARD})
  set(_src "${PM_REPO_ROOT}/engine/modules/common/services.cpp")
  foreach(_s IN LISTS _p_SOURCES)
    if(NOT IS_ABSOLUTE "${_s}")
      foreach(_t veyra_pipeline veyra_gfx)
        get_target_property(_have ${_t} SOURCES)
        list(REMOVE_ITEM _have "src/${_s}" "${CMAKE_SOURCE_DIR}/src/${_s}")
        set_property(TARGET ${_t} PROPERTY SOURCES ${_have})
      endforeach()
      set(_s "${CMAKE_SOURCE_DIR}/src/${_s}")
    endif()
    list(APPEND _src "${_s}")
  endforeach()
  add_library(${id} SHARED ${_src})
  pushmpc_build_stamp(${id})
  set(_dir "${PM_PARTS_DIR}/${id}")
  set_target_properties(${id} PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${_dir}")
  target_compile_features(${id} PRIVATE cxx_std_20)
  veyra_apply_warnings(${id})
  target_compile_options(${id} PRIVATE /utf-8 /WX-)   # the engine's own sources build with warnings shown, not refused
  target_compile_definitions(${id} PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)   # as the engine's own targets
  target_include_directories(${id} PRIVATE "${CMAKE_SOURCE_DIR}/include" "${PM_REPO_ROOT}/engine/include")
  target_link_libraries(${id} PRIVATE d3d12 dxgi dxguid d3dcompiler bcrypt)
  if(_p_SHADERS OR _p_SHADERS_SM66)
    file(MAKE_DIRECTORY "${_dir}/shaders")
    set(CMAKE_CURRENT_SOURCE_DIR "${CMAKE_SOURCE_DIR}")   # the engine's rule reads <source>/shaders and writes <binary>/shaders
    set(CMAKE_CURRENT_BINARY_DIR "${_dir}")
    foreach(_s IN LISTS _p_SHADERS)
      veyra_add_compute_shader(${id}_${_s} ${_s})
    endforeach()
    foreach(_s IN LISTS _p_SHADERS_SM66)
      veyra_add_compute_shader_sm66(${id}_${_s} ${_s})
    endforeach()
    list(TRANSFORM _p_SHADERS PREPEND "${id}_")
    list(TRANSFORM _p_SHADERS_SM66 PREPEND "${id}_")
    add_dependencies(${id} ${_p_SHADERS} ${_p_SHADERS_SM66})
  endif()
  add_dependencies(pm_parts ${id})
endfunction()

file(GLOB _parts CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/*/CMakeLists.txt")
foreach(_p IN LISTS _parts)
  get_filename_component(_p "${_p}" DIRECTORY)
  add_subdirectory("${_p}")
endforeach()

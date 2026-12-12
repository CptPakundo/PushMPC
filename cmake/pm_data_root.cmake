# pm_data_root: the Windows bodies of pushmpc/include/pushmpc/pm_data_root.h (pushmpc/src/pm_data_root.cpp) as one static
# library each binary links (its module walk resolves the binary that linked it); off Windows the header is inline and
# this is an empty interface target, so every host writes one unconditional target_link_libraries(<t> PRIVATE pm_data_root).
include("${CMAKE_CURRENT_LIST_DIR}/pm_folders.cmake")   # the include root and pm_folder_sources, for every target here
if(NOT TARGET pm_data_root)
  if(WIN32)
    add_library(pm_data_root STATIC "${CMAKE_CURRENT_LIST_DIR}/../pushmpc/src/pm_data_root.cpp")
    target_compile_features(pm_data_root PRIVATE cxx_std_20)   # the settings reader (logic/settings/stored.h) is C++20
    target_compile_definitions(pm_data_root PRIVATE UNICODE _UNICODE)
    target_link_libraries(pm_data_root PUBLIC shell32 ole32 advapi32 uuid)
  else()
    add_library(pm_data_root INTERFACE)
  endif()
endif()
# every target this directory (and its subdirectories) creates from here on links it: a static library costs a binary
# nothing it does not call, and no target that reaches the header through another header can miss it
link_libraries(pm_data_root)

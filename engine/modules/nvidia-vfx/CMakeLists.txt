# core-nvidia-vfx: NVIDIA Video Frame Generation and the Video Effects upscaler, on CUDA and the files of NVIDIA Video Effects. The sources
# are the engine tree's own; part.cpp is the part's side, forward.cpp the base's. No shaders: the pair test runs in the base.
pm_part(core-nvidia-vfx
  FORWARD forward.cpp ../common/vfg_folder.cpp
  SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/part.cpp" "${CMAKE_CURRENT_SOURCE_DIR}/../common/device_context.cpp"
          pipeline/VfgBackend.cpp pipeline/VfxSrBackend.cpp pipeline/VfgAmpereCompat.cpp pipeline/VfgFlowScalePatch.cpp
          "${CMAKE_SOURCE_DIR}/src/base/FileIdentity.cpp")
string(REGEX MATCH "^[0-9]+(\\.[0-9]+)+" _v "${VEYRA_DISPLAY_VERSION}")
target_compile_definitions(core-nvidia-vfx PRIVATE PM_UPSTREAM="Veyra ${_v}")
target_link_libraries(core-nvidia-vfx PRIVATE wintrust crypt32)
# The CUDA driver's headers (VEYRA_CUDA_DRIVER_INCLUDE_DIR, the engine's own option); without them both methods say "not built".
if(EXISTS "${VEYRA_CUDA_DRIVER_INCLUDE_DIR}/cuda.h")
  target_include_directories(core-nvidia-vfx PRIVATE "${VEYRA_CUDA_DRIVER_INCLUDE_DIR}")
  target_compile_definitions(core-nvidia-vfx PRIVATE VEYRA_HAVE_CUDA_DRIVER_HEADERS=1)
endif()

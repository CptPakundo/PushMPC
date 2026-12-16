# core-amd: AMD's video methods (FSR upscaling, FSR 4 on Arc, FSR frame generation, AMD FRC, AMD's video upscaler). Their sources are the
# engine tree's own files; part.cpp is the part's side, forward.cpp the base's, upscaler.h the base's choice in front of FSR. No shaders.
pm_part(core-amd
  FORWARD forward.cpp
  SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/part.cpp" gfx/FsrSrBackend.cpp gfx/Fsr4SrBackend.cpp gfx/FsrFgPresenter.cpp gfx/AmfFrcBackend.cpp gfx/AmfVideoSrBackend.cpp)
# The SDKs' headers, as the engine tree's CMakeLists.txt takes them; the runtimes are loaded at run time. Without them the part is built
# and its probe says so.
if(EXISTS "${VEYRA_FIDELITYFX2_ROOT}/framegeneration/include/dx12/ffx_api_framegeneration_dx12.h")
  target_include_directories(core-amd PRIVATE "${VEYRA_FIDELITYFX2_ROOT}/api/include" "${VEYRA_FIDELITYFX2_ROOT}/framegeneration/include" "${VEYRA_FIDELITYFX2_ROOT}/upscalers/include")
  target_compile_definitions(core-amd PRIVATE VEYRA_HAS_FSR=1)
  message(STATUS "core-amd: FidelityFX headers from ${VEYRA_FIDELITYFX2_ROOT}")
else()
  message(STATUS "core-amd: FidelityFX headers not found; FSR is built as unavailable")
endif()
if(EXISTS "${VEYRA_AMF_SDK_ROOT}/include/components/FRC.h")
  target_include_directories(core-amd PRIVATE "${VEYRA_AMF_SDK_ROOT}/include")
  target_compile_definitions(core-amd PRIVATE VEYRA_HAS_AMF=1)
  if(EXISTS "${VEYRA_AMF_SDK_ROOT}/include/components/HQScaler.h")
    target_compile_definitions(core-amd PRIVATE VEYRA_HAS_AMF_HQ_SCALER=1)
  endif()
  target_link_libraries(core-amd PRIVATE ole32)
  message(STATUS "core-amd: AMF headers from ${VEYRA_AMF_SDK_ROOT}")
else()
  message(STATUS "core-amd: AMF headers not found; AMD FRC and AMD's video upscaler are built as unavailable")
endif()

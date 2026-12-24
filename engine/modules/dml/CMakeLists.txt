# core-dml: the frame generation networks that run through DirectML: NVIDIA's (VfgAmdDmlBackend, any DirectX 12 card) and RIFE. The sources and
# the shaders are the engine tree's own; part.cpp is the part's side, forward.cpp the base's.
pm_part(core-dml
  FORWARD forward.cpp
  SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/part.cpp" "${CMAKE_CURRENT_SOURCE_DIR}/../common/device_context.cpp" "${CMAKE_CURRENT_SOURCE_DIR}/../common/vfg_folder.cpp"
          pipeline/VfgAmdDmlBackend.cpp pipeline/VfgDmlGraphBuilder.cpp pipeline/VfgEma32OnnxBuilder.cpp pipeline/VfgMediumOnnxBuilder.cpp gfx/RifeDmlBackend.cpp
  SHADERS VfgAmdPreprocess VfgAmdWindowCrossAttn VfgAmdFlowMidWarp VfgAmdFinalMerge VfgAmdShotChange
          VfgAmdMedPreprocess VfgAmdMedWindowAttn VfgAmdMedExactGelu VfgAmdMedMidWarp VfgAmdMedFinalWarp
          RifePack RifeUnpack RifeShotChange
  SHADERS_SM66 VfgAmdHighDwGelu VfgAmdWindowCrossAttnCompact VfgAmdFinalMergeDirect VfgAmdFlowMidWarpSlot VfgAmdMedWindowAttnSm66)
# the headers the engine's own option names (VEYRA_ORT_DML_ROOT); without them both methods say "not built"
if(EXISTS "${VEYRA_ORT_DML_ROOT}/ort/build/native/include/dml_provider_factory.h" AND EXISTS "${VEYRA_ORT_DML_ROOT}/dml/include/DirectML.h")
  target_include_directories(core-dml PRIVATE "${VEYRA_ORT_DML_ROOT}/ort/build/native/include" "${VEYRA_ORT_DML_ROOT}/dml/include")
  target_compile_definitions(core-dml PRIVATE VEYRA_HAS_VFG_AMD_DML=1 VEYRA_HAS_RIFE_DML=1)
endif()
target_link_libraries(core-dml PRIVATE pmml)   # the process's one DirectML runtime (PushMpcMlRuntime.h)
# Veyra's test of the network's reader calls the reader itself
if(TARGET veyra_vfg_amd_dml_tests)
  target_sources(veyra_vfg_amd_dml_tests PRIVATE "${CMAKE_SOURCE_DIR}/src/pipeline/VfgEma32OnnxBuilder.cpp" "${CMAKE_SOURCE_DIR}/src/pipeline/VfgMediumOnnxBuilder.cpp")
endif()

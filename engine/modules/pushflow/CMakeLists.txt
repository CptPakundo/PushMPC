# core-pushflow: PushFlow (RIFE through ONNX Runtime on DirectML, or through pmml on another runtime). Its source and its 5 shaders
# are the engine tree's own files; part.cpp is the part's side, forward.cpp the base's.
pm_part(core-pushflow
  FORWARD forward.cpp
  SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/part.cpp" pushflow/PushFlowBackend.cpp
  SHADERS PushFlowPack PushFlowUnpack PushFlowReconstruct PushGuard PushPredict)
# ONNX Runtime (DirectML build) headers; the runtime itself is loaded at run time from runtime/pushflow. Without them PushFlow is
# built as unavailable and says so.
set(VEYRA_ONNXRUNTIME_ROOT "" CACHE PATH "Extracted Microsoft.ML.OnnxRuntime.DirectML NuGet package (PushFlow)")
set(VEYRA_DIRECTML_ROOT "" CACHE PATH "Extracted Microsoft.AI.DirectML NuGet package (PushFlow)")
if(VEYRA_ONNXRUNTIME_ROOT AND EXISTS "${VEYRA_ONNXRUNTIME_ROOT}/build/native/include/onnxruntime_c_api.h")
  target_include_directories(core-pushflow PRIVATE "${VEYRA_ONNXRUNTIME_ROOT}/build/native/include")
  if(VEYRA_DIRECTML_ROOT AND EXISTS "${VEYRA_DIRECTML_ROOT}/include/DirectML.h")
    target_include_directories(core-pushflow BEFORE PRIVATE "${VEYRA_DIRECTML_ROOT}/include")
  endif()
  target_compile_definitions(core-pushflow PRIVATE VEYRA_HAVE_ONNXRUNTIME=1)
  message(STATUS "PushFlow: ONNX Runtime headers from ${VEYRA_ONNXRUNTIME_ROOT}")
else()
  message(STATUS "PushFlow: ONNX Runtime headers not found; PushFlow is built as unavailable")
endif()
target_link_libraries(core-pushflow PRIVATE pmml)
target_compile_definitions(core-pushflow PRIVATE VEYRA_HAVE_PMML=1)   # the engine tree's own switch (patches/engine)

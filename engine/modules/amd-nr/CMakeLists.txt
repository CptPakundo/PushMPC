# core-amd-nr: Neural Rendering on AMD cards, lmxxf's runtime on an RX 9000 and the RedDuke worker on an RX 7000. The sources and the two
# shaders are the engine tree's own; part.cpp is the part's side, forward.cpp the base's.
pm_part(core-amd-nr
  FORWARD forward.cpp
  SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/part.cpp" pipeline/LmxxfNrBackend.cpp pipeline/Rdna3NrBackend.cpp pipeline/AmdHipPreflight.cpp
  SHADERS ParityEncode Rdna3NrDecode)
string(REGEX MATCH "^[0-9]+(\\.[0-9]+)+" _v "${VEYRA_DISPLAY_VERSION}")
target_compile_definitions(core-amd-nr PRIVATE PM_UPSTREAM="Veyra ${_v}")
# The engine's own tests of these sources (the HIP try-out's result lines, the RX 7000 worker's contract) look inside them: they build them in.
target_sources(veyra_amd_hip_preflight_tests PRIVATE "${CMAKE_SOURCE_DIR}/src/pipeline/AmdHipPreflight.cpp")
target_sources(veyra_rdna3_nr_contract_tests PRIVATE "${CMAKE_SOURCE_DIR}/src/pipeline/Rdna3NrBackend.cpp")

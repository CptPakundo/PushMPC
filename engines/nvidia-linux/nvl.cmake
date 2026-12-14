# The Linux NVIDIA backend (engines/nvidia-linux), included by routes/vapoursynth/CMakeLists.txt:
#   nvl_test           every OS: colour conversions, cut guard, Auto, fatbin retarget, SHA-256, settings, HUD Lock
#                      (the kernels' bodies against the rule on the CPU; pure C++)
#   nvl_got_test       Linux: the GOT hooks of the RTX 30 compatibility on a demo library pair (no GPU)
#   pmvs_nvl           Linux, PMVS_NVIDIA_LINUX: the CUDA engine (libcuda and the Video Effects runtime loaded at run
#                      time; only nvcc is needed at build time, for the kernels' fatbin)
#   pushmpc-nvvfx-selftest   the RTX 30 VFG gate and smoke test (next to the plugin)
#   nvl_struct_test    Linux: the pinned runtime's libraries loaded against a stub libcuda (CI, no GPU)
set(NVL "${CMAKE_SOURCE_DIR}/../../engines/nvidia-linux")
set(NVL_PUSHMPC_INCLUDE "${CMAKE_CURRENT_LIST_DIR}/../../engine/include")   # the HUD Lock rule (pushmpc/hud_lock.h) and its golden sequence

add_executable(nvl_test tests/nvl_test.cpp)
set_target_properties(nvl_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}" RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_BINARY_DIR}")
target_include_directories(nvl_test PRIVATE "${NVL}" src "${NVL_PUSHMPC_INCLUDE}")
add_test(NAME nvl_test COMMAND nvl_test)

set(PMVS_NVIDIA_LINUX_DEFAULT OFF)
if(UNIX AND NOT APPLE AND CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64|aarch64|arm64")
  # NVIDIA publishes the Video Effects runtime for Linux x86-64 only (nvidia-vfx wheels: manylinux x86_64, win_amd64,
  # win_arm64): on Linux aarch64 (DGX Spark, Jetson) the backend would have nothing to load, so it is off by default
  # there and Auto never offers it (ProbeGpu says why when it is built anyway).
  if(CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64")
    set(PMVS_NVIDIA_LINUX_DEFAULT ON)
  endif()
  # the GOT hooks on a demo pair: libnvl_cudademo.so (cuDeviceGetAttribute, cuModuleLoadData, cuCtxGetDevice) and
  # libnvl_gotdemo.so importing them, as libnvVFXVideoFrameGeneration.so imports them from libcuda.so.1
  add_library(nvl_cudademo SHARED tests/nvidia-linux/cudademo.cpp)
  add_library(nvl_gotdemo SHARED tests/nvidia-linux/gotdemo.cpp)
  target_link_libraries(nvl_gotdemo PRIVATE nvl_cudademo)
  set_target_properties(nvl_cudademo nvl_gotdemo PROPERTIES LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
  add_executable(nvl_got_test tests/nvidia-linux/got_test.cpp "${NVL}/nvl_ampere.cpp")
  set_target_properties(nvl_got_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
  target_include_directories(nvl_got_test PRIVATE "${NVL}")
  target_link_libraries(nvl_got_test PRIVATE ${CMAKE_DL_LIBS})
  add_dependencies(nvl_got_test nvl_gotdemo nvl_cudademo)
  add_test(NAME nvl_got_test COMMAND nvl_got_test "${CMAKE_BINARY_DIR}/libnvl_gotdemo.so" "${CMAKE_BINARY_DIR}/libnvl_cudademo.so")
endif()
option(PMVS_NVIDIA_LINUX "the nvidia backend on Linux (CUDA + NVIDIA's Video Effects runtime; needs nvcc at build time)" ${PMVS_NVIDIA_LINUX_DEFAULT})

# Windows on Arm (NVIDIA RTX Spark): the same engine from the win_arm64 wheel (CUDA 13; pushcore has no ARM64 build).
# Its kernels need no nvcc on Windows: PMVS_NVL_FATBIN takes the fatbin the Linux job builds (SASS + PTX 7.5, which the
# CUDA 13 driver JIT-compiles for SM 12.1); cubins and PTX are the same on every OS.
set(PMVS_NVIDIA_WINARM64_DEFAULT OFF)
if(WIN32 AND (CMAKE_SYSTEM_PROCESSOR MATCHES "ARM64|aarch64" OR CMAKE_GENERATOR_PLATFORM MATCHES "ARM64"))
  set(PMVS_NVIDIA_WINARM64_DEFAULT ON)
endif()
option(PMVS_NVIDIA_WINARM64 "the CUDA / Video Effects nvidia backend on Windows on Arm (RTX Spark)" ${PMVS_NVIDIA_WINARM64_DEFAULT})
set(PMVS_NVL_FATBIN "" CACHE FILEPATH "a prebuilt nvl_kernels.fatbin (instead of nvcc)")

set(PMVS_NVIDIA_VFX OFF)
if((PMVS_NVIDIA_LINUX AND UNIX AND NOT APPLE) OR (PMVS_NVIDIA_WINARM64 AND WIN32))
  set(PMVS_NVIDIA_VFX ON)
  if(NOT PMVS_NVL_FATBIN)
    find_program(PMVS_NVCC nvcc HINTS "$ENV{CUDA_PATH}/bin" /usr/local/cuda/bin)
    if(NOT PMVS_NVCC)
      message(WARNING "nvidia (CUDA / Video Effects): neither nvcc nor PMVS_NVL_FATBIN: the backend is not built")
      set(PMVS_NVIDIA_VFX OFF)
    endif()
  endif()
endif()

if(PMVS_NVIDIA_VFX)
  # SASS for Turing, Ampere, Ada, Blackwell (consumer); PTX 7.5 (JIT on anything else: Hopper, Blackwell data centre) and 12.0
  set(PMVS_CUDA_GENCODE "-gencode;arch=compute_75,code=sm_75;-gencode;arch=compute_86,code=sm_86;-gencode;arch=compute_89,code=sm_89;-gencode;arch=compute_120,code=sm_120;-gencode;arch=compute_75,code=compute_75;-gencode;arch=compute_120,code=compute_120"
      CACHE STRING "nvcc -gencode list for the kernels' fatbin")
  # the kernels' headers (nvl_kernels.cu holds a copy of the HUD Lock kernels; the rule is engine/include/pushmpc/hud_lock.h)
  set(NVL_KERNEL_DEPS "${NVL}/nvl_colour.h" "${NVL}/nvl_hudlock.h" "${NVL}/nvl_hudlock_kernels.cuh" "${NVL_PUSHMPC_INCLUDE}/pushmpc/hud_lock.h")
  set(NVL_FATBIN_CPP "${CMAKE_BINARY_DIR}/nvl_kernels_fatbin.cpp")
  if(PMVS_NVL_FATBIN)
    set(NVL_FATBIN "${PMVS_NVL_FATBIN}")
  else()
    set(NVL_FATBIN "${CMAKE_BINARY_DIR}/nvl_kernels.fatbin")
    add_custom_command(OUTPUT "${NVL_FATBIN}"
      COMMAND "${PMVS_NVCC}" -fatbin -O3 -std=c++17 -I "${NVL}" ${PMVS_CUDA_GENCODE} -o "${NVL_FATBIN}" "${NVL}/nvl_kernels.cu"
      DEPENDS "${NVL}/nvl_kernels.cu" ${NVL_KERNEL_DEPS} VERBATIM COMMAND_EXPAND_LISTS)
  endif()
  add_custom_command(OUTPUT "${NVL_FATBIN_CPP}"
    COMMAND "${CMAKE_COMMAND}" -DIN=${NVL_FATBIN} -DOUT=${NVL_FATBIN_CPP} -P "${NVL}/bin2cpp.cmake"
    DEPENDS "${NVL_FATBIN}" "${NVL}/bin2cpp.cmake" VERBATIM)

  # HUD Lock's kernels built with --fmad=false: no multiply-add contraction, the rule's arithmetic bit for bit (the
  # engine loads this module when it is linked in, else it takes the copy in nvl_kernels.fatbin). PMVS_NVL_HUD_FATBIN
  # takes a prebuilt one; with PMVS_NVL_FATBIN it is looked for beside that file.
  set(PMVS_NVL_HUD_FATBIN "" CACHE FILEPATH "a prebuilt nvl_hudlock.fatbin (instead of nvcc)")
  set(NVL_HUD_FATBIN "")
  if(PMVS_NVL_HUD_FATBIN)
    set(NVL_HUD_FATBIN "${PMVS_NVL_HUD_FATBIN}")
  elseif(PMVS_NVL_FATBIN)
    get_filename_component(_nvl_fb_dir "${PMVS_NVL_FATBIN}" DIRECTORY)
    if(EXISTS "${_nvl_fb_dir}/nvl_hudlock.fatbin")
      set(NVL_HUD_FATBIN "${_nvl_fb_dir}/nvl_hudlock.fatbin")
    endif()
  elseif(PMVS_NVCC)
    set(NVL_HUD_FATBIN "${CMAKE_BINARY_DIR}/nvl_hudlock.fatbin")
    add_custom_command(OUTPUT "${NVL_HUD_FATBIN}"
      COMMAND "${PMVS_NVCC}" -fatbin -O3 -std=c++17 --fmad=false -I "${NVL}" ${PMVS_CUDA_GENCODE} -o "${NVL_HUD_FATBIN}" "${NVL}/nvl_hudlock.cu"
      DEPENDS "${NVL}/nvl_hudlock.cu" ${NVL_KERNEL_DEPS} VERBATIM COMMAND_EXPAND_LISTS)
  endif()
  set(NVL_HUD_SOURCES "")
  if(NVL_HUD_FATBIN)
    add_custom_command(OUTPUT "${CMAKE_BINARY_DIR}/nvl_hudlock_fatbin.cpp"
      COMMAND "${CMAKE_COMMAND}" -DIN=${NVL_HUD_FATBIN} -DOUT=${CMAKE_BINARY_DIR}/nvl_hudlock_fatbin.cpp -DNAME=nvl_hudlock_fatbin -P "${NVL}/bin2cpp.cmake"
      DEPENDS "${NVL_HUD_FATBIN}" "${NVL}/bin2cpp.cmake" VERBATIM)
    set(NVL_HUD_SOURCES "${CMAKE_BINARY_DIR}/nvl_hudlock_fatbin.cpp")
  endif()

  # The GPU cut guard: Windows' HLSL (shaders/, PushFPS 4.5.3 + PushMPC's patch) through Slang to CUDA, then nvcc.
  # slangc at build time only (CI pins it: scripts/slang-pin.json); PMVS_NVL_GUARD_DIR takes the two prebuilt fatbins
  # instead (Windows on Arm: from the Linux job). Without either, the CPU guard (nvl_cutguard.h) runs.
  find_program(PMVS_SLANGC slangc HINTS "$ENV{SLANG_DIR}/bin")
  set(PMVS_NVL_GUARD_DIR "" CACHE PATH "prebuilt nvl_guard_sc.fatbin / nvl_guard_fm.fatbin (instead of slangc + nvcc)")
  set(NVL_GUARD_SOURCES "")
  foreach(g sc fm)
    set(src "${NVL}/shaders/VfgShotChange.hlsl")
    if(g STREQUAL "fm")
      set(src "${NVL}/shaders/VfgFourierMellin.hlsl")
    endif()
    set(fb "${CMAKE_BINARY_DIR}/nvl_guard_${g}.fatbin")
    if(PMVS_NVL_GUARD_DIR)
      set(fb "${PMVS_NVL_GUARD_DIR}/nvl_guard_${g}.fatbin")
    elseif(PMVS_SLANGC AND PMVS_NVCC)
      get_filename_component(slang_root "${PMVS_SLANGC}" DIRECTORY)
      add_custom_command(OUTPUT "${CMAKE_BINARY_DIR}/nvl_guard_${g}.cu"
        COMMAND "${PMVS_SLANGC}" -lang slang "${src}" -entry main -stage compute -target cuda -o "${CMAKE_BINARY_DIR}/nvl_guard_${g}.cu"
        DEPENDS "${src}" VERBATIM)
      add_custom_command(OUTPUT "${fb}"
        COMMAND "${PMVS_NVCC}" -fatbin -O3 -std=c++17 -include cuda_fp16.h -I "${slang_root}/../include" ${PMVS_CUDA_GENCODE} -o "${fb}" "${CMAKE_BINARY_DIR}/nvl_guard_${g}.cu"
        DEPENDS "${CMAKE_BINARY_DIR}/nvl_guard_${g}.cu" VERBATIM COMMAND_EXPAND_LISTS)
    else()
      set(fb "")
    endif()
    if(fb)
      add_custom_command(OUTPUT "${CMAKE_BINARY_DIR}/nvl_guard_${g}_fatbin.cpp"
        COMMAND "${CMAKE_COMMAND}" -DIN=${fb} -DOUT=${CMAKE_BINARY_DIR}/nvl_guard_${g}_fatbin.cpp -DNAME=nvl_guard_${g}_fatbin -P "${NVL}/bin2cpp.cmake"
        DEPENDS "${fb}" "${NVL}/bin2cpp.cmake" VERBATIM)
      list(APPEND NVL_GUARD_SOURCES "${CMAKE_BINARY_DIR}/nvl_guard_${g}_fatbin.cpp")
    endif()
  endforeach()
  list(LENGTH NVL_GUARD_SOURCES nvl_guard_n)

  add_library(pmvs_nvl STATIC "${NVL}/nvl_loader.cpp" "${NVL}/nvl_engine.cpp" "${NVL}/nvl_ampere.cpp" "${NVL}/nvl_selftest.cpp" "${NVL}/nvl_gpuguard.cpp" "${NVL}/nvl_nvof.cpp"
                              "${NVL_FATBIN_CPP}" ${NVL_GUARD_SOURCES} ${NVL_HUD_SOURCES})
  if(nvl_guard_n EQUAL 2)
    target_compile_definitions(pmvs_nvl PRIVATE PMVS_NVL_GPU_GUARD)
    message(STATUS "nvidia: GPU cut guard from the HLSL (Slang)")
  else()
    message(STATUS "nvidia: no slangc / prebuilt guard: the CPU cut guard only")
  endif()
  if(NVL_HUD_SOURCES)
    target_compile_definitions(pmvs_nvl PRIVATE PMVS_NVL_HUD_EXACT)
    message(STATUS "nvidia: HUD Lock kernels without contraction (nvl_hudlock.fatbin: ${NVL_HUD_FATBIN})")
  else()
    message(STATUS "nvidia: no nvl_hudlock.fatbin: HUD Lock takes nvl_kernels.fatbin's copy of its kernels")
  endif()
  target_include_directories(pmvs_nvl PUBLIC "${NVL}" src)
  target_include_directories(pmvs_nvl PRIVATE "${NVL_PUSHMPC_INCLUDE}")   # HudSelfTestRun: the rule's golden sequence
  target_link_libraries(pmvs_nvl PUBLIC ${CMAKE_DL_LIBS} Threads::Threads)
  set_target_properties(pmvs_nvl PROPERTIES CXX_VISIBILITY_PRESET hidden)

  add_executable(pushmpc-nvvfx-selftest "${NVL}/nvl_selftest_main.cpp")
  target_link_libraries(pushmpc-nvvfx-selftest PRIVATE pmvs_nvl)
  set_target_properties(pushmpc-nvvfx-selftest PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${PMVS_BIN}")

  if(UNIX)
    add_executable(nvl_struct_test tests/nvidia-linux/struct_test.cpp)
    target_link_libraries(nvl_struct_test PRIVATE pmvs_nvl)
    set_target_properties(nvl_struct_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
  else()
    # Windows on Arm: the win_arm64 runtime against the loader with no GPU (CI windows-11-arm)
    add_executable(nvl_struct_test tests/nvidia-linux/struct_test.cpp)
    target_link_libraries(nvl_struct_test PRIVATE pmvs_nvl)
    set_target_properties(nvl_struct_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
  endif()
  # run by CI with the pinned runtime and a stub libcuda: nvl_struct_test <runtime-dir> (see vsplugin.yml (nvl-* jobs))
endif()

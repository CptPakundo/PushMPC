@echo off
rem Builds PushMPC targets in PushFPS's build tree: pushcore_dll (pushcore.dll, C ABI), pushcore_gpu_harness,
rem pushcore_session_edit, pushcore, pushcore_harness, the shader targets.
rem   build-pushmpc.cmd <targets...>      for example: build-pushmpc.cmd pushcore_dll pushcore_gpu_harness
rem   build-pushmpc.cmd core [more]       the core component, the same targets on CI and locally (alias: release):
rem                                       pushmpc_release (every shader target, pushcore.dll and its helpers) plus the
rem                                       checks' executables the shared test runner needs
rem   build-pushmpc.cmd core-<name>       one engine part alone (its pm_part call in engine\modules\*\CMakeLists.txt; as core.yml's job
rem                                       per part builds it): <tree>\pushmpc\modules\core-<name>\ and the program that loads it,
rem                                       egress_contract_test --part core-<name>; a tree and a stamp of its own
rem   build-pushmpc.cmd filter            the filter (repo routes\dshow\): <tree>\bin\PushMpcFilter.ax, PushMpcExit.dll, the test
rem                                       executables in <tree>; default tree <repo>\routes\dshow\build; more CMake options in
rem                                       PUSHMPC_FILTER_CMAKE_ARGS; MPC Video Renderer source: the pinned commit (below)
rem   build-pushmpc.cmd updater           the updater (repo app\updater\): <tree>\bin\PushMpcUpdater.exe; default tree
rem                                       <repo>\app\updater\build; more CMake options in PUSHMPC_UPDATER_CMAKE_ARGS
rem   build-pushmpc.cmd app               the companion app (repo app\host\): <tree>\bin\PushMP.exe; default tree
rem                                       <repo>\app\host\build; more CMake options in PUSHMPC_APP_CMAKE_ARGS
rem   build-pushmpc.cmd contract          the contract checks (repo tests\contract\): <tree>\logic_test.exe; default tree
rem                                       <repo>\tests\contract\build; more CMake options in PUSHMPC_CONTRACT_CMAKE_ARGS
rem   build-pushmpc.cmd installer         Setup (repo app\installer\): <tree>\bin\PushMPC-Setup.exe; its payload (package
rem                                       step) in PUSHMPC_INSTALLER_CMAKE_ARGS (-DPUSHMPC_PAYLOAD=<setup-payload.bin>)
rem   build-pushmpc.cmd bridge | stub     the portable bridge (repo routes\vlc\pushcore_bridge\): <tree>\pm_pushcore.dll and
rem                                       its WARP tests | the VapourSynth plugin project (repo routes\vapoursynth\), every target as
rem                                       on CI: <tree>\bin\stub\pushcore.dll (the stub core), bin\pushmpc_vs.dll, the tests
rem   build-pushmpc.cmd mpvengine         the mpv route's engine module (repo routes\mpv\engine\), as on CI: <tree>\out\
rem                                       pushmpc_engine.dll and its tests; glslang in <deps>\glslang-<pinned version>
rem   build-pushmpc.cmd kodi              the Kodi add-on's engines and tests (repo routes\kodi\, no add-on): <tree>\cadence_test.exe
rem   build-pushmpc.cmd vlc               the VLC module's engine and its tests (repo routes\vlc\, no plug-in): <tree>\pm_engine_test.exe, apple_stand_test.exe
rem   build-pushmpc.cmd vlcplugin         VLC's plug-ins (module and Direct3D 11 output) with a MinGW-w64 toolchain: PUSHMPC_ZIG = zig.exe
rem                                       (cmake\mingw-zig.cmake), PUSHMPC_VLC_SDK = VLC's sdk folder; display\vlc3\fetch-vlc-sources.sh first
rem   build-pushmpc.cmd kodiaddon         the Kodi add-on itself: <tree>\addon\; PUSHMPC_KODI_DEVKIT = kodi-dev-kit\include of its Kodi
rem Fastest layout for several checkouts (ccache hits across them): <base>\pushfps (PUSHMPC_PUSHFPS_SRC) and
rem <base>\build (PUSHMPC_BUILD_DIR) side by side, one <base> per checkout.
rem A new build tree is configured for pushcore only, as release.yml does (no PushFPS app, Qt or streaming clients), so
rem build-pushfps.cmd is not needed first; a tree that build-pushfps.cmd made works too. Incremental: CMake runs only
rem on a new tree or changed options; a compiler cache is used when one is installed (scripts\build-env.cmd).
rem Paths (defaults relative to this repository; the path must not contain spaces, FFmpeg/vcpkg break on them):
rem   PUSHMPC_PUSHFPS_SRC  the engine tree (scripts\engine-tree.ps1)   (default <tip root>\<branch>\engine, else <repo>\PushFPS)
rem   PUSHMPC_BUILD_DIR    the build tree                           (default <repo>\build)
rem   PUSHMPC_DEPS         the dependencies, laid out as build-pushfps.cmd expects   (required; on CI <repo>\deps)
rem Local settings (these paths, PUSHMPC_TIP_ROOT, PUSHMPC_ENGINE_SOURCE, component options) go in one untracked
rem pushmpc-build-env.cmd beside the repository (scripts\build-env.cmd), so a build is one line: build-pushmpc.cmd <component>
rem   PUSHMPC_TEST_COPY    optional folder that gets a copy of a newer pushcore.dll and its parts (modules\)
rem   PUSHMPC_PUSHFPS_CMAKE_ARGS   more CMake options for a new tree
setlocal
set NoDefaultCurrentDirectoryInExePath=
call "%~dp0build-env.cmd" || exit /b 1
set "REPO=%PUSHMPC_REPO%"
rem one build per branch tip (user rule 12-07): with PUSHMPC_TIP_ROOT set, the default tree is <tip root>\<branch, / as ->\core
rem and a rebuild of the same branch reuses it; tests run only on a tree whose stamp matches (scripts\build-stamp.ps1 -Check);
rem the default engine source is <tip root>\<branch>\engine, made and checked by scripts\engine-tree.ps1 as on CI (from
rem PUSHMPC_ENGINE_SOURCE, a local repository with the tag, when set)
if defined PUSHMPC_TIP_ROOT for /f "usebackq delims=" %%b in (`git -C "%REPO%" branch --show-current`) do set "_TIPB=%%b"
if not defined PUSHMPC_PUSHFPS_SRC if defined _TIPB (set "PUSHMPC_PUSHFPS_SRC=%PUSHMPC_TIP_ROOT%\%_TIPB:/=-%\engine"& set _MKENG=1)
if not defined PUSHMPC_PUSHFPS_SRC set PUSHMPC_PUSHFPS_SRC=%REPO%\PushFPS
rem a component other than the core: its source folder, its stamp carrier and (_CENG) whether it needs the engine tree (the core does)
set _COMP=core& set "_CCAR=pushmpc\pushcore.dll,pushmpc\modules\*\core-*.dll"& set _CENG=
if /i "%~1"=="filter" (set _COMP=filter& set "_CSRC=routes\dshow"& set "_CCAR=bin\PushMpcFilter.ax")
if /i "%~1"=="contract" (set _COMP=contract& set "_CSRC=tests\contract"& set "_CCAR=logic_test.exe"& set _CENG=1)
if /i "%~1"=="updater" (set _COMP=updater& set "_CSRC=app\updater"& set "_CCAR=bin\PushMpcUpdater.exe")
if /i "%~1"=="app" (set _COMP=app& set "_CSRC=app\host"& set "_CCAR=bin\PushMP.exe")
if /i "%~1"=="installer" (set _COMP=installer& set "_CSRC=app\installer"& set "_CCAR=bin\PushMPC-Setup.exe")
if /i "%~1"=="bridge" (set _COMP=bridge& set "_CSRC=routes\vlc\pushcore_bridge"& set "_CCAR=pm_pushcore.dll")
if /i "%~1"=="stub" (set _COMP=stub& set "_CSRC=routes\vapoursynth"& set "_CCAR=bin\stub\pushcore.dll")
if /i "%~1"=="mpvengine" (set _COMP=mpvengine& set "_CSRC=routes\mpv\engine"& set "_CCAR=out\pushmpc_engine.dll")
if /i "%~1"=="kodi" (set _COMP=kodi& set "_CSRC=routes\kodi"& set "_CCAR=cadence_test.exe")
if /i "%~1"=="vlc" (set _COMP=vlc& set "_CSRC=routes\vlc"& set "_CCAR=pm_engine_test.exe")
if /i "%~1"=="vlcplugin" (set _COMP=vlcplugin& set "_CSRC=routes\vlc"& set "_CCAR=pm_engine_test.exe")
if /i "%~1"=="kodiaddon" (set _COMP=kodiaddon& set "_CSRC=routes\kodi"& set "_CCAR=cadence_test.exe")
if %_COMP%==core set _CENG=1
rem an engine part is the core's tree with that part's targets; _WORD = the component as it was named
set _PART=
for /d %%d in ("%REPO%\engine\modules\*") do if exist "%%d\CMakeLists.txt" for /f "usebackq tokens=2 delims=( " %%p in (`findstr /b /c:"pm_part(" "%%d\CMakeLists.txt"`) do if "%%p"=="%~1" (set "_PART=%%p"& set "_CCAR=pushmpc\modules\%%p\%%p.dll")
if defined _PART (set "_WORD=%_PART%") else set "_WORD=%_COMP%"
if not defined PUSHMPC_BUILD_DIR if defined _TIPB set "PUSHMPC_BUILD_DIR=%PUSHMPC_TIP_ROOT%\%_TIPB:/=-%\%_WORD%"
if not defined PUSHMPC_BUILD_DIR if defined _CSRC set "PUSHMPC_BUILD_DIR=%REPO%\%_CSRC%\build"
if not defined PUSHMPC_BUILD_DIR set PUSHMPC_BUILD_DIR=%REPO%\build
set "DEPS=%PUSHMPC_DEPS%"
set "CORE=%REPO%\engine"
rem pmml's ONNX Runtime C API headers (pmml\scripts\fetch_runtime.py --headers lays them out as <deps>\pmml\ort\core\include)
if not defined PUSHMPC_PMML_ORT_INCLUDE set "PUSHMPC_PMML_ORT_INCLUDE=%DEPS%\pmml\ort\core\include"
if not exist "%PUSHMPC_BUILD_DIR%\" mkdir "%PUSHMPC_BUILD_DIR%" || exit /b 1
rem a component that needs the engine tree never builds without it: the tip default, or a folder that is not there (CI),
rem is made first (or checked as made before); a tree of your own is used as it is
if defined _CENG if not exist "%PUSHMPC_PUSHFPS_SRC%\" set _MKENG=1
if defined _CENG if defined _MKENG powershell -NoProfile -ExecutionPolicy Bypass -File "%REPO%\scripts\engine-tree.ps1" -Out "%PUSHMPC_PUSHFPS_SRC%" -Strict -Source "%PUSHMPC_ENGINE_SOURCE%" || exit /b 1
if defined _CSRC goto :component
rem NVIDIA Optical Flow SDK interface headers (developer builds only, for the DLSS-G comparison; never published):
rem PUSHMPC_NVOF_SDK = a folder with NvOFInterface\nvOpticalFlowCommon.h and nvOpticalFlowD3D12.h (default <deps>\nvof-sdk)
if not defined PUSHMPC_NVOF_SDK if exist "%DEPS%\nvof-sdk\NvOFInterface\nvOpticalFlowD3D12.h" set PUSHMPC_NVOF_SDK=%DEPS%\nvof-sdk
set NVOF_ARG=
if defined PUSHMPC_NVOF_SDK set "NVOF_ARG=-DVEYRA_NVOF_SDK_ROOT=%PUSHMPC_NVOF_SDK:\=/%"
rem the engine's version string (pushcore.dll's version resource and the core manifest) from scripts\engine-pin.json, on
rem every build: part of the compared options, so a reused tree is configured again when the pin's version changes
set PUSHFPS_DISPLAY_VERSION=
for /f "usebackq delims=" %%v in (`powershell -NoProfile -Command "(Get-Content '%REPO%\scripts\engine-pin.json' -Raw | ConvertFrom-Json).displayVersion" 2^>nul`) do set "PUSHFPS_DISPLAY_VERSION=%%v"
if not defined PUSHFPS_DISPLAY_VERSION (echo build-pushmpc: scripts\engine-pin.json has no displayVersion & exit /b 1)
rem the SDKs: the ONE resolution step (scripts\engine-sdks.ps1, as on CI): the pins the engine itself names, fetched by
rem commit into <deps>\sdk-<name>-<version> (kept, one folder per version); their roots are part of the compared options,
rem so a pin change configures a reused tree again; the CUDA headers too (sdk.extra CUDART_ZIP -> CUDART_ROOT). FidelityFX
rem 1.x from FFX1_ROOT when set, else <deps>\ffx1\sdk.
del "%PUSHMPC_BUILD_DIR%\sdk.env" 2>nul
powershell -NoProfile -ExecutionPolicy Bypass -File "%REPO%\scripts\engine-sdks.ps1" -EngineRoot "%PUSHMPC_PUSHFPS_SRC%" -FetchTo "%DEPS%" -EnvFile "%PUSHMPC_BUILD_DIR%\sdk.env" >"%PUSHMPC_BUILD_DIR%\sdk.log" 2>&1 || (type "%PUSHMPC_BUILD_DIR%\sdk.log" & exit /b 1)
for /f "usebackq tokens=1* delims==" %%a in ("%PUSHMPC_BUILD_DIR%\sdk.env") do set "SDK_%%a=%%b"
if not defined FFX1_ROOT set "FFX1_ROOT=%DEPS%\ffx1\sdk"
set DOVI=-DVEYRA_ENABLE_LIBDOVI=OFF
if exist "%DEPS%\libdovi\bin\dolby_vision.dll" set "DOVI=-DVEYRA_ENABLE_LIBDOVI=ON "-DVEYRA_LIBDOVI_ROOT=%DEPS:\=/%/libdovi""
set VPL=
if exist "%DEPS%\vpl\lib\vpl.lib" set "VPL="-DPUSHMPC_VPL_ROOT=%DEPS:\=/%/vpl""
for %%h in ("%DEPS%\pushflow\ort\build\native\include\dml_provider_factory.h" "%DEPS%\pushflow\dml\include\DirectML.h" "%PUSHMPC_PMML_ORT_INCLUDE%\onnxruntime_c_api.h") do if not exist %%h (echo build-pushmpc: %%~h missing: AMD DirectML frame generation, RIFE or pmml would not be built & exit /b 1)
rem the MSVC loop optimiser bug guard for PushFPS's own targets too (cmake\msvc-loop-guard.cmake, no patch hunk needed)
set "PUSHMPC_CFG="-DPUSHMPC_SOURCE_DIR=%CORE:\=/%" "-DCMAKE_PROJECT_INCLUDE=%REPO:\=/%/cmake/msvc-loop-guard.cmake" "-DVEYRA_DISPLAY_VERSION=%PUSHFPS_DISPLAY_VERSION%" %NVOF_ARG%"
set "PUSHMPC_CFG=%PUSHMPC_CFG% "-DVEYRA_DLSS_SDK_ROOT=%SDK_DLSS_ROOT%" "-DVEYRA_NVENC_HEADERS_ROOT=%SDK_NVCODEC_ROOT%" "-DVEYRA_XESS_ROOT=%SDK_XESS_ROOT%""
set "PUSHMPC_CFG=%PUSHMPC_CFG% "-DVEYRA_FIDELITYFX2_ROOT=%SDK_FFX2_ROOT%" "-DVEYRA_AMF_SDK_ROOT=%SDK_AMF_ROOT%""
set "PUSHMPC_CFG=%PUSHMPC_CFG% "-DVEYRA_CUDA_DRIVER_INCLUDE_DIR=%SDK_CUDART_ROOT%/include" "-DVEYRA_FIDELITYFX_ROOT=%FFX1_ROOT:\=/%""
set "PUSHMPC_CFG=%PUSHMPC_CFG% "-DVEYRA_ONNXRUNTIME_ROOT=%DEPS:\=/%/pushflow/ort" "-DVEYRA_DIRECTML_ROOT=%DEPS:\=/%/pushflow/dml" "-DVEYRA_ORT_DML_ROOT=%DEPS:\=/%/pushflow""
set "PUSHMPC_CFG=%PUSHMPC_CFG% "-DPUSHMPC_PMML_ORT_INCLUDE=%PUSHMPC_PMML_ORT_INCLUDE:\=/%" -DPMML_REQUIRE_PLUGIN_EPS=ON %DOVI% %VPL%"
rem the GPU harness's FidelityFX runtime files, when there (<deps>\fidelityfx: the pinned files of runtime-pins.json FidelityFX)
set "PUSHMPC_CFG=%PUSHMPC_CFG% "-DPUSHMPC_FFX_RUNTIME_DIR=%DEPS:\=/%/fidelityfx""
rem the AMD NR graph test's RIFE runtime files, when the caller names the runtime pin (ENGINE_RUNTIME: <pin>\runtime)
if defined ENGINE_RUNTIME set "PUSHMPC_CFG=%PUSHMPC_CFG% "-DPUSHMPC_ENGINE_RUNTIME=%ENGINE_RUNTIME:\=/%""
set "_SRC=%PUSHMPC_PUSHFPS_SRC%"
rem a new tree: pushcore only, with the options release.yml uses (no PushFPS app, Qt or streaming clients)
set PUSHMPC_CFG_NEW=
if exist "%PUSHMPC_BUILD_DIR%\build.ninja" goto :configure
set "FFMPEG=%DEPS%\vcpkg\installed\x64-windows"
set PUSHMPC_CFG_NEW=-DCMAKE_BUILD_TYPE=Release "-DCMAKE_PREFIX_PATH=%FFMPEG%" "-DVEYRA_FFMPEG_ROOT=%FFMPEG%" ^
  -DVEYRA_BUILD_QML_UI=OFF -DVEYRA_BUILD_QT_PROBE=OFF -DVEYRA_ENABLE_EXPERIMENTAL_DLSSNR=ON -DVEYRA_ENABLE_D3D12_DEBUG=OFF ^
  -DVEYRA_ENABLE_REMOTEPLAY=OFF -DVEYRA_ENABLE_MOONLIGHT=OFF -DVEYRA_ENABLE_XBOX=OFF %PUSHMPC_PUSHFPS_CMAKE_ARGS%
goto :configure
:component
set "_SRC=%REPO%\%_CSRC%"
call set "PUSHMPC_CFG=-DCMAKE_BUILD_TYPE=Release %%PUSHMPC_%_COMP%_CMAKE_ARGS%%"
if %_COMP%==contract set "PUSHMPC_CFG=%PUSHMPC_CFG% "-DPUSHMPC_ENGINE_INCLUDE=%PUSHMPC_PUSHFPS_SRC:\=/%/include""
rem the stub component builds the whole project as CI does, the portable GPU engine and gpu_test with it (the pinned Vulkan-Headers + volk)
if %_COMP%==stub set "PUSHMPC_CFG=%PUSHMPC_CFG% "-DPMVS_BIN=%PUSHMPC_BUILD_DIR:\=/%/bin" -DPMVS_FETCH_GPU_DEPS=ON "-DFFMPEG_ROOT=%DEPS:\=/%/vcpkg/installed/x64-windows""
rem the Kodi add-on's engines and tests without Kodi's dev kit (the add-on itself is built on CI); the pushcore route's test
rem takes FFmpeg's avutil from the deps' vcpkg prefix
if %_COMP%==kodi set "PUSHMPC_CFG=%PUSHMPC_CFG% -DPM_BUILD_ADDON=OFF "-DFFMPEG_ROOT=%DEPS:\=/%/vcpkg/installed/x64-windows""
if not defined PUSHMPC_KODI_DEVKIT set "PUSHMPC_KODI_DEVKIT=%DEPS%\kodi-dev-kit-22.0rc2\include"
if %_COMP%==kodiaddon set "PUSHMPC_CFG=%PUSHMPC_CFG% "-DKODI_DEVKIT=%PUSHMPC_KODI_DEVKIT:\=/%" "-DFFMPEG_ROOT=%DEPS:\=/%/vcpkg/installed/x64-windows""
rem the VLC module's engine and its test without VLC's SDK, with MSVC (the plug-ins are built on CI with MinGW)
if %_COMP%==vlc set "PUSHMPC_CFG=%PUSHMPC_CFG% -DPM_BUILD_PLUGIN=OFF"
rem the plug-ins as on CI, zig's caches in the build tree and no compiler cache (none knows "zig cc")
if not defined PUSHMPC_VLC_SDK set "PUSHMPC_VLC_SDK=%DEPS%\vlc-3.0.24\sdk"
if %_COMP%==vlcplugin if not exist "%PUSHMPC_ZIG%" (echo build-pushmpc: PUSHMPC_ZIG names no zig.exe & exit /b 1)
if %_COMP%==vlcplugin if not exist "%REPO%\routes\vlc\display\vlc3\modules\video_output\win32\direct3d11.c" (echo build-pushmpc: run routes\vlc\display\vlc3\fetch-vlc-sources.sh first & exit /b 1)
if %_COMP%==vlcplugin set "PUSHMPC_CFG=%PUSHMPC_CFG% "-DCMAKE_TOOLCHAIN_FILE=%REPO:\=/%/cmake/mingw-zig.cmake" "-DVLC_PLUGIN_INCLUDE=%PUSHMPC_VLC_SDK:\=/%/include/vlc/plugins" "-DVLC_CORE_LIB=%PUSHMPC_VLC_SDK:\=/%/lib/libvlccore.lib" -DPM_FETCH_GPU_DEPS=ON"
if %_COMP%==vlcplugin set "PUSHMPC_LAUNCHER=-DCMAKE_C_COMPILER_LAUNCHER= -DCMAKE_CXX_COMPILER_LAUNCHER="
if %_COMP%==vlcplugin set "ZIG_GLOBAL_CACHE_DIR=%PUSHMPC_BUILD_DIR%\zig"& set "ZIG_LOCAL_CACHE_DIR=%PUSHMPC_BUILD_DIR%\zig"
for %%c in (filter kodi kodiaddon) do if %_COMP%==%%c if exist "%PUSHMPC_PMML_ORT_INCLUDE%\onnxruntime_c_api.h" set "PUSHMPC_CFG=%PUSHMPC_CFG% "-DPMML_ORT_INCLUDE=%PUSHMPC_PMML_ORT_INCLUDE:\=/%""
rem the engine module whole (Vulkan, ONNX Runtime's headers, the pinned glslang), never silently without a part
if %_COMP%==mpvengine if not exist "%PUSHMPC_PMML_ORT_INCLUDE%\onnxruntime_c_api.h" (echo build-pushmpc: %PUSHMPC_PMML_ORT_INCLUDE%\onnxruntime_c_api.h missing & exit /b 1)
if %_COMP%==mpvengine for /f "usebackq delims=" %%v in (`powershell -NoProfile -Command "(Get-Content '%REPO%\engines\gpu\gpu-pins.json' -Raw | ConvertFrom-Json).glslang.version"`) do set "PUSHMPC_CFG=%PUSHMPC_CFG% -DPME_FETCH_GPU_DEPS=ON "-DPMML_ORT_INCLUDE=%PUSHMPC_PMML_ORT_INCLUDE:\=/%" "-DPME_GLSLANG=%DEPS:\=/%/glslang-%%v/bin/glslang.exe""
rem the filter's MPC Video Renderer source: the same pin step, without an engine tree (scripts\engine-sdks.ps1): the commit
rem in scripts\engine-pin.json, fetched into <deps>\mpcvr-<commit8> when missing (PUSHMPC_MPCVR_DIR: a checkout of your own),
rem checked (that commit, no local changes); passed last, so it wins over a -DPUSHMPC_MPCVR_DIR in PUSHMPC_FILTER_CMAKE_ARGS
if not %_COMP%==filter goto :configure
del "%PUSHMPC_BUILD_DIR%\pin.env" 2>nul
powershell -NoProfile -ExecutionPolicy Bypass -File "%REPO%\scripts\engine-sdks.ps1" -FetchTo "%DEPS%" -EnvFile "%PUSHMPC_BUILD_DIR%\pin.env" >"%PUSHMPC_BUILD_DIR%\pin.log" 2>&1 || (type "%PUSHMPC_BUILD_DIR%\pin.log" & exit /b 1)
for /f "usebackq tokens=1* delims==" %%a in ("%PUSHMPC_BUILD_DIR%\pin.env") do set "PIN_%%a=%%b"
set "PUSHMPC_CFG=%PUSHMPC_CFG% "-DPUSHMPC_MPCVR_DIR=%PIN_MPCVR_ROOT%""
:configure
call "%~dp0cmake-configure.cmd" "%_SRC%" "%PUSHMPC_BUILD_DIR%" || exit /b 1
rem the engine prints these when the DirectML headers are not usable: never let a core drop them silently
findstr /c:"AMD VFG DirectML is unavailable" /c:"RIFE is unavailable" /c:"no Vulkan engine" "%PUSHMPC_BUILD_DIR%\cmake-configure.log" && (echo build-pushmpc: the engine dropped DirectML frame generation, RIFE or Vulkan & exit /b 1)
rem ccache: paths under the folder that holds the build tree are hashed relative to it, so checkouts laid out alike
rem (<base>\pushfps and <base>\build) share their hits
if not defined PUSHMPC_CCACHE_BASEDIR for %%i in ("%PUSHMPC_BUILD_DIR%\..") do set "CCACHE_BASEDIR=%%~fi"
rem a component's default targets (none: all); the core's are the ONE list, CI and local: pushmpc_release (engine\CMakeLists.txt) and the checks' exes
if %_COMP%==core set "_DEFT=pushmpc_release pushflow_pmml_check zluda_vsr_test deband_test egress_contract_test"
if defined _PART set "_DEFT=%_PART% egress_contract_test"
rem a named group, built only when its word is given: gputests = the engine's GPU test programs (the join runs them; CI runners have no GPU)
if %_COMP%==vlc set "_DEFT=pm_engine_test apple_stand_test"
if %_COMP%==core set "_GPUT=veyra_vfg_gpu_tests veyra_amd_nr_graph_tests"
set TARGETS=
for %%t in (%*) do if /i "%%~t"=="release" (call set "TARGETS=%%TARGETS%% %_DEFT%") else if /i "%%~t"=="gputests" (call set "TARGETS=%%TARGETS%% %_GPUT%") else if /i not "%%~t"=="%_WORD%" (call set "TARGETS=%%TARGETS%% %%~t") else if defined _DEFT call set "TARGETS=%%TARGETS%% %_DEFT%"
if defined TARGETS (set "_TGT=%TARGETS%"& set "TARGETS=--target%TARGETS%") else set _TGT=all
rem the build stamp (scripts\build-stamp.ps1: the id of the inputs these targets' build record names) in <build>\build_stamp.h,
rem which the carriers' version resources include: predicted before the build, sealed after it, built again (RC + link
rem only) when the seal moved it; <build>\build-stamp.json only after a green build
set _PRED=& set PUSHMPC_STAMP=
set _SID=powershell -NoProfile -ExecutionPolicy Bypass -File "%REPO%\scripts\build-stamp.ps1" -Id -Build "%PUSHMPC_BUILD_DIR%" -Targets "%_TGT%" -Carrier "%_CCAR%"
for /f "usebackq delims=" %%s in (`%_SID%`) do set "_PRED=%%s"
if not defined _PRED (echo build-pushmpc: no build stamp & exit /b 1)
cmake --build "%PUSHMPC_BUILD_DIR%" %TARGETS% %PUSHMPC_PARALLEL% || exit /b 1
for /f "usebackq delims=" %%s in (`%_SID%`) do set "PUSHMPC_STAMP=%%s"
if not defined PUSHMPC_STAMP (echo build-pushmpc: no build stamp & exit /b 1)
if not "%_PRED%"=="%PUSHMPC_STAMP%" cmake --build "%PUSHMPC_BUILD_DIR%" %TARGETS% %PUSHMPC_PARALLEL% || exit /b 1
move /y "%PUSHMPC_BUILD_DIR%\build-stamp.pending.json" "%PUSHMPC_BUILD_DIR%\build-stamp.json" >nul || exit /b 1
echo build-pushmpc: stamp %PUSHMPC_STAMP%
if defined PUSHMPC_TEST_COPY if exist "%PUSHMPC_BUILD_DIR%\pushmpc\pushcore.dll" (xcopy /d /y "%PUSHMPC_BUILD_DIR%\pushmpc\pushcore.dll" "%PUSHMPC_TEST_COPY%\" >nul & xcopy /d /y /s /i "%PUSHMPC_BUILD_DIR%\pushmpc\modules" "%PUSHMPC_TEST_COPY%\modules" >nul)

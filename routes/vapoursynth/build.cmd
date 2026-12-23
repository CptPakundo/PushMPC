@echo off
rem Builds bin\pushmpc_vs.dll (when third_party\vapoursynth has the SDK headers), bin\stub\pushcore.dll (the stub core),
rem build\sched_test.exe, build\core_test.exe and build\vs_harness.exe (paths relative to this script); tests: scripts\run-tests.py
rem Incremental: CMake runs only on a new tree or changed options. PUSHMPC_VSPLUGIN_CMAKE_ARGS: more CMake options (for
rem example -DPMVS_VULKAN_HEADERS_DIR=<dir> -DPMVS_VOLK_DIR=<dir>). Settings (Visual Studio, compiler cache, parallel jobs):
rem scripts\build-env.cmd.
setlocal
set NoDefaultCurrentDirectoryInExePath=
set HERE=%~dp0
set HERE=%HERE:~0,-1%
call "%HERE%\..\..\scripts\build-env.cmd" || exit /b 1
set "PUSHMPC_CFG=-DCMAKE_BUILD_TYPE=Release %PUSHMPC_VSPLUGIN_CMAKE_ARGS%"
call "%HERE%\..\..\scripts\cmake-configure.cmd" "%HERE%" "%HERE%\build" || exit /b 1
cmake --build "%HERE%\build" %PUSHMPC_PARALLEL% || exit /b 1

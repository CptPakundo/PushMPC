@echo off
rem Local syntax gate of the VapourSynth plugin's Windows sources (cl /Zs: parsed and type-checked, no objects), for edits
rem to sources whose full build runs on CI only. Usage: scripts\check-vs.cmd (the tree is the one this script is in);
rem exit 1 = a compile error. Visual Studio and the ORT headers come from build-env.cmd / PUSHMPC_DEPS as for the builds.
setlocal
call "%~dp0build-env.cmd" || exit /b 1
for %%i in ("%~dp0..") do set "T=%%~fi"
if not defined PUSHMPC_PMML_ORT_INCLUDE set "PUSHMPC_PMML_ORT_INCLUDE=%PUSHMPC_DEPS%\pmml\ort\core\include"
set "V=%T%\routes\vapoursynth"
set R=0
for %%f in (ml_vs pushmpc_vs portable_vs corehost) do (
  cl /nologo /Zs /std:c++20 /EHsc /W3 /utf-8 /DUNICODE /D_UNICODE /D_CRT_SECURE_NO_WARNINGS /DNOMINMAX /DPMVS_HAVE_PMML=1 /DPUSHMPC_CONTENT_MODEL=1 "/I%V%\src" "/I%V%\third_party\vapoursynth" "/I%T%\engine\include" "/I%V%\..\..\engines\ml" "/I%V%\..\..\engines\portable" "/I%V%\third_party\pushfps-portable\include" "/I%T%" "/I%T%\routes\dshow\src" "/I%T%\pmml\include" "/I%PUSHMPC_PMML_ORT_INCLUDE%" "%V%\src\%%f.cpp" || set R=1
)
exit /b %R%

@echo off
rem Local syntax gate of the Kodi add-on's Windows sources (routes\kodi\src and its engine units) (cl /Zs: parsed and type-checked, no objects), for edits whose full
rem build runs on CI only; CI's kodi-addon workflow stays the proof. Kodi's dev-kit headers are stubs (tests\kodistub, written
rem from the add-on's own use, not from Kodi: an override's signature against Kodi's real API is checked on CI only); ffmpeg's
rem headers from PUSHMPC_DEPS\vcpkg. Usage: scripts\check-kodi.cmd (the tree is the one this script is in); exit 1 = a compile error.
setlocal
call "%~dp0build-env.cmd" || exit /b 1
for %%i in ("%~dp0..") do set "T=%%~fi"
set "K=%T%\routes\kodi\src"
set "F=/nologo /Zs /std:c++20 /EHsc /W3 /utf-8 /DUNICODE /D_UNICODE /DNOMINMAX /DWIN32_LEAN_AND_MEAN /D_CRT_SECURE_NO_WARNINGS /DPM_KODI22=1 /DPUSHMPC_CONTENT_MODEL=0"
set "I=/I%T%\tests\kodistub /I%T%\routes\kodi\src /I%K% /I%K%\engine /I%T%\routes\vapoursynth\src /I%T%\engines\portable /I%T%\engines\nvidia-linux /I%T%\routes\vapoursynth\third_party\pushfps-portable\include /I%T%\routes\vlc\pushcore_bridge /I%T%\routes\mpv\include /I%T%\engine\include /I%T%\pmml\include /I%T% /I%PUSHMPC_DEPS%\vcpkg\installed\x64-windows\include"
set R=0
for %%f in ("%T%\routes\kodi\src\*.cpp" "%K%\engine\kodi_engine.cpp" "%K%\engine\engine_portable.cpp" "%K%\engine\pushcore_route.cpp") do cl %F% %I% "%%~f" || set R=1
cl %F% /DPM_NVL %I% "%K%\engine\kodi_nvl.cpp" || set R=1
exit /b %R%

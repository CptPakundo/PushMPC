@echo off
rem Builds PushMPC-Setup.exe through the one build entry: scripts\build-pushmpc.cmd installer (tree, stamp and options there).
rem Usage: build.cmd [<setup-payload.bin>]. The payload (the filter and core components) is written by "pushmpc-install.ps1
rem package", which calls this script; without one the exe is a developer build (repair / update / uninstall only).
setlocal
set "PUSHMPC_INSTALLER_CMAKE_ARGS="
if not "%~1"=="" set "PUSHMPC_INSTALLER_CMAKE_ARGS="-DPUSHMPC_PAYLOAD=%~f1""
call "%~dp0..\scripts\build-pushmpc.cmd" installer

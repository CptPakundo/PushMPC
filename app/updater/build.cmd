@echo off
rem Builds the updater through the one build entry: scripts\build-pushmpc.cmd updater (tree, stamp and options there;
rem a release: set PUSHMPC_UPDATER_CMAKE_ARGS=-DPUSHMPC_UPDATER_DEV=OFF).
call "%~dp0..\..\scripts\build-pushmpc.cmd" updater %*

// A player's way out, watched: the exit helper (PushMpcExit.dll) that ends the process before NGX's own shutdown, its timeline, and the
// teardown watchdog that logs where a stuck close hangs.
#pragma once
#include <windows.h>

void ArmExitHelper(const char* why = "loaded after pushcore and NGX");
bool ExitHelperArmed();
void ExitMark(const char* what);
HANDLE StartTeardownWatch();

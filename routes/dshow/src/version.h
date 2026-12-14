// PushMPC filter version (the single place to change it; pushmpc-install.ps1 reads it for the filter's manifest)
#pragma once
#define PUSHMPC_VERSION_STR "1.0.0"
#define PUSHMPC_VERSION_COMMA 1,0,0,0
#include "../../../engine/include/pushmpc/pm_names_c.h"   // the names table as C macros (rc.exe reads this file too)
#define PUSHMPC_REPO_URL PM_kRepoUrl

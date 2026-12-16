// Windows: what the player requests (player_requests.h) ask of this PC: the components' install root, start and runs, the table's
// detection and the user's browser.
#pragma once
#include "../../platform/os/players_pc.h"
#include "components_host.h"
#include "player_requests.h"
#include <shellapi.h>

namespace pm { namespace app {

struct WinPlayers : HostComponents {
    static const players::Pc& Pc() { static const players::WinPc pc; return pc; }
    static bool Open(const char* address) { return INT_PTR(ShellExecuteW(nullptr, L"open", stored::Wide(address).c_str(), nullptr, nullptr, SW_SHOWNORMAL)) > 32; }   // 32: ShellExecute's own last error value
};

} }  // namespace pm::app

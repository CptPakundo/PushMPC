// What the player requests (player_requests.h) ask of this PC, on every system: the components' install root, start and runs, the table's
// detection and the user's browser.
#pragma once
#include "../../platform/os/open.h"
#include "../../platform/os/players_pc.h"
#include "components_host.h"
#include "player_requests.h"

namespace pm { namespace app {

struct HostPlayers : HostComponents {
    static const players::Pc& Pc() { static const players::ThisPc pc; return pc; }
    static bool Open(const char* address) { return OpenForUser(address); }
};

} }  // namespace pm::app

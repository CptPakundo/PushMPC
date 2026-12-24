// Windows: this PC's players and what can switch variable refresh on for them, for the app's requests (vrr_requests.h).
#pragma once
#include "../../platform/display/vrr_switch.h"
#include "vrr_requests.h"

namespace pm { namespace app {

struct WinVrr { WinVrrWriters writers; vrr::SwitchPc pc = WinSwitchPc(writers); };

} }  // namespace pm::app

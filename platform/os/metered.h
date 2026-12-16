// Is this PC's way to the internet one the user pays for by the byte (Windows: the connection's "metered" switch, a phone's, roaming)? Not known = no.
#pragma once
#ifdef _WIN32
#include "win.h"
#include <netlistmgr.h>

namespace pm {
inline bool Metered() {
    const HRESULT in = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    INetworkCostManager* m = nullptr; DWORD cost = 0;
    if (SUCCEEDED(CoCreateInstance(__uuidof(NetworkListManager), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&m)))) { if (FAILED(m->GetCost(&cost, nullptr))) cost = 0; m->Release(); }
    if (SUCCEEDED(in)) CoUninitialize();
    return (cost & (NLM_CONNECTION_COST_FIXED | NLM_CONNECTION_COST_VARIABLE | NLM_CONNECTION_COST_OVERDATALIMIT | NLM_CONNECTION_COST_ROAMING)) != 0;
}
}  // namespace pm
#else
#include <cstdio>
#include <string>

namespace pm {
inline bool Metered() {   // Linux: NetworkManager's own word for each connection that is up ("yes", "yes (guessed)"); macOS says it to no command line
    std::string said; char part[128];
    if (FILE* p = popen("LC_ALL=C nmcli -t -f GENERAL.METERED device show 2>/dev/null", "r")) { while (std::fgets(part, sizeof part, p)) said += part; pclose(p); }
    return said.find("METERED:yes") != said.npos;
}
}  // namespace pm
#endif

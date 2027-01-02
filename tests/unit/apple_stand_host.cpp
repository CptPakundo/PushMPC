// apple_stand_host: a plug-in of a player's that keeps a picture for a call of the engine module's that stands (routes/mpv/include/pmeng_load.h Lent), as a library the player lets go of:
// apple_stand_test.cpp loads it, frees it and has the call come back
#include "../../routes/mpv/include/pmeng_load.h"
#include <memory>

static std::unique_ptr<pme::Lent> lent;
extern "C" __declspec(dllexport) void host_opens(const pmeng_api* api, void (*gone)())   // gone: called when the picture is let go; none: no call stands
{
    lent = std::make_unique<pme::Lent>(*api, &lent);
    if (gone) lent->Keep(std::shared_ptr<void>(&lent, [gone](void*) { gone(); }));
}
extern "C" __declspec(dllexport) void host_ends() { lent.reset(); }

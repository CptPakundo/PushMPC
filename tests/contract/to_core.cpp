// Module "to_core": the one settings -> pushcore translation (logic/settings/to_core.h) that the MPC-HC filter, VapourSynth + mpv
// D3D11 and the VLC / Kodi bridge all call. Contract: for the same settings, choice and facts, every route gives the filter's bytes,
// except where its route data holds a word (kCoreRoutes) - and then only for a choice that uses that word, and only in that word's
// fields (copying them over gives the filter's bytes); ForRoute changes only the rows the route fixes. One table, every route x fixture.
#include "logic_test.h"
#include "../../filter/src/PushMpcAuto.h"
#include "../../filter/src/PushMpcNrWire.h"
#include "../../logic/settings/to_core.h"
#include <cstring>

using namespace pm;

namespace {
struct Plan : PushCoreSettings { uint32_t plan = 0; };   // a plan-carrying type, as the filter's (part B's plan rides with it)
// a choice that uses one route word (null: none) on top of a plain FG choice; take: copy that word's fields from the filter's bytes
struct Fx { const char* name; void (*set)(Choice&); bool CoreRoute::*word; void (*take)(Plan& b, const Plan& a); };
const Fx kFx[] = {
    { "plain",          [](Choice&) {},                                                                   nullptr, nullptr },
    { "dlssg lite",     [](Choice& c) { c.fgMethod = FgMethod::Dlssg; c.fgQuality = kDlssgLiteQ; },        &CoreRoute::liteFg,
      [](Plan& b, const Plan& a) { b.fgLite = a.fgLite; } },
    { "anime deband",   [](Choice& c) { c.deband = true; c.debandStrength = 3; },                          nullptr, nullptr },
    { "anime, deband off", [](Choice& c) { c.deband = false; c.debandStrength = 3; },                      nullptr, nullptr },
    { "grain Auto",     [](Choice& c) { c.grainRemoval = 2; },                                             nullptr, nullptr },
    { "part B",         [](Choice& c) { c.built = 4; },                                                    &CoreRoute::builtMult,
      [](Plan& b, const Plan& a) { b.multiplier = a.multiplier; b.plan = a.plan; b.fgBackend = a.fgBackend; } },
};
}  // namespace

LOGIC_MODULE(to_core)
{
    const CoreRoute& ref = kCoreRoutes[kRouteDshow];
    Display d; d.height = 2160;
    for (int hdr = 0; hdr < 2; ++hdr)   // SDR / HDR source and output
        for (const Fx& fx : kFx)
            for (int r = 0; r < int(std::size(kCoreRoutes)); ++r) {
                Settings s; Choice c; c.multiplier = 2; c.fgMethod = FgMethod::Vfg; c.sr = true; c.srLevel = 2; fx.set(c);
                CoreIn in; in.srcHdr = in.hdrOut = hdr != 0; in.visW = 1920; in.visH = 1080; in.display = &d;
                const Plan a = ToCore<Plan>(s, c, in);
                in.route = CoreRouteId(r);
                Plan b = ToCore<Plan>(s, c, in);
                const bool held = fx.word && kCoreRoutes[r].*fx.word != ref.*fx.word;
                CHECK_EQ(std::memcmp(&a, &b, sizeof(a)) != 0, held);
                if (fx.take) fx.take(b, a);
                CHECK(std::memcmp(&a, &b, sizeof(a)) == 0);   // field level: nothing but the word's fields differs
                CHECK_EQ(a.grainRemoval, c.grainRemoval);
                HeldFill(b, s, c, in.features, false);   // a caller that takes every picture at once: no pass that waits for the next one
                CHECK(b.grainRemoval == 0 && b.heldFrames == 0);
            }
    // ForRoute: only the rows a route fixes change (NR, SDR to HDR, who tone-maps)
    Settings on; on.cleanUp = 1; on.sdrToHdr = 1; on.hdrToSdr = HdrToSdr::Auto;
    for (int r = 0; r < int(std::size(kCoreRoutes)); ++r) {
        const CoreRoute& k = kCoreRoutes[r];
        const Settings f = ForRoute(on, CoreRouteId(r));
        CHECK_EQ(f.cleanUp == kOff, k.noNr);
        CHECK_EQ(f.sdrToHdr == kOff, k.noSdrToHdr);
        CHECK_EQ(int(f.hdrToSdr), k.hdrToSdr >= 0 ? k.hdrToSdr : int(HdrToSdr::Auto));
        Settings g = f; g.cleanUp = on.cleanUp; g.sdrToHdr = on.sdrToHdr; g.hdrToSdr = on.hdrToSdr;
        CHECK(g == on);
    }
}

// anime_switch: the contract of logic/auto/anime_switch.h, Auto's anime upscaler switch on the routes that follow the measured class
// (Kodi, VLC's output upscaler): the model for a measured class (pick rows) and the switch with its hold rule, SwitchDue at
// kParams.animeModelGapS (switch rows; the pushcore gate's class and held-frame gaps: the Kodi add-on's win_anime_route_test).
#include "logic_test.h"
#include "logic/auto/anime_switch.h"

namespace {
using namespace pushmpc::content;
const std::string m16 = "artcnn-c4f16", m32 = "artcnn-c4f32";
// pick: (the model Auto armed, class, CG, low bitrate) -> the model that runs ("" the plain route)
struct Pick { const char* name; std::string armed; int cls; bool cg, low; std::string want; };
const Pick kPick[] = {
    { "hand-drawn: the armed model", m16, kDrawn, false, false, m16 },
    { "hand-drawn, low bitrate: plain too (DS never automatic)", m16, kDrawn, false, true, m16 },
    { "rendered CG: the plain model, never DS", m16, kDrawn, true, true, m16 },
    { "a DS pick is made plain for CG", m16 + "-ds", kDrawn, true, false, m16 },
    { "no DS variant to pick", "cunny-fast", kDrawn, false, true, "cunny-fast" },
    { "no model armed: the plain route", "", kDrawn, false, false, "" },
};
// switch: armed (low bitrate), a first switch committed at 1.5 s on cls0 (kUnknown: none), then one measured state -> Update, the model
struct Sw { const char* name; std::string armed; bool low; int cls0, cls; bool cg; double t; bool update; std::string model; };
const Sw kSw[] = {
    { "still measuring: nothing changes", m16 + "-ds", true, kUnknown, kUnknown, false, 0.5, false, "" },
    { "the first decision at once; a DS id is armed plain", m16 + "-ds", true, kUnknown, kDrawn, false, 1.5, true, m16 },
    { "the same model (hand-drawn after CG too): no reopen", m16 + "-ds", true, kDrawn, kDrawn, true, 5.0, false, m16 },
    { "live action 18.5 s after the switch: held back", m16, false, kDrawn, kLive, false, 20.0, false, m16 },
    { "live action past the gap: the plain route", m16, false, kDrawn, kLive, false, 31.6, true, "" },
    { "game footage past the gap: the plain route", m16, false, kDrawn, kGame, false, 130.0, true, "" },
    { "armed with no model: never armed", "", false, kUnknown, kDrawn, false, 1.0, false, "" },
};
}  // namespace

LOGIC_MODULE(anime_switch)
{
    for (const Pick& r : kPick) {
        const std::string got = pm::AnimeModelFor(r.armed, r.cls, r.cg, r.low);
        logic_test::Report(lt_counts_, got == r.want, r.name, __FILE__, __LINE__, "got '" + got + "'");
    }
    for (int cls : {int(kUnknown), int(kCg), int(kLive), int(kGame)})   // not drawn: no anime upscaler
        for (bool low : {false, true}) CHECK(pm::AnimeModelFor(m16, cls, false, low).empty());
    int ds = 0;   // the DS helpers agree with the model table: two DS variants, each of a model AnimeModelHasDs names
    for (int i = 0; i < pm::kAnimeSrModels; ++i) {
        const std::wstring w = pm::AnimeSrModel(i).id;
        const std::string id(w.begin(), w.end()), plain = pm::AnimeModelPlain(id);
        const bool tableDs = pm::AnimeSrModel(i).variantOf >= 0 && w.ends_with(L"-ds");
        CHECK(pm::AnimeModelIsDs(id) == tableDs && (!tableDs || (pm::AnimeModelHasDs(plain) && !pm::AnimeModelIsDs(plain))));
        ds += tableDs;
    }
    CHECK_EQ(ds, 2);
    for (const Sw& r : kSw) {
        pm::AnimeAutoSwitch s;
        s.Arm(r.armed, r.low);
        if (r.cls0 != kUnknown && s.Update(r.cls0, false, 1.5)) s.Commit(1.5);
        const bool up = s.Update(r.cls, r.cg, r.t);
        logic_test::Report(lt_counts_, up == r.update && (up ? s.Next() : s.Running()) == r.model, r.name, __FILE__, __LINE__,
                           "update " + std::to_string(up) + " next '" + s.Next() + "' running '" + s.Running() + "'");
    }
    pm::AnimeAutoSwitch n;   // a failed reopen disarms: no more switches this stream
    n.Arm(m32);
    CHECK(n.Update(kDrawn, false, 2.0) && n.Next() == m32);
    n.Disarm();
    CHECK(!n.Armed() && !n.Update(kLive, false, 100.0) && !n.Update(kDrawn, false, 200.0));
    pm::AnimeAutoSwitch h;   // the gap counts from the latest switch: drawn at 2.0, live at 32.6, then drawn again
    h.Arm(m16);
    for (auto [cls, t] : {std::pair{int(kDrawn), 2.0}, {int(kLive), 32.6}}) if (h.Update(cls, false, t)) h.Commit(t);
    CHECK(!h.Update(kDrawn, false, 40.0));                     // 7.4 s after the latest switch: held back
    CHECK(h.Update(kDrawn, false, 70.0) && h.Next() == m16);   // past the gap again: the model comes back
}

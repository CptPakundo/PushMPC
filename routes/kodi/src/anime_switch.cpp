// anime_switch.cpp: Auto's anime upscaler on the engines route: follows the measured class, steps back where it does not keep up
#include "adapter.h"

namespace pmkodi {

void AnimeOpen(CodecSys* sys)
{
    sys->anime.sw.Arm(EngCfg(sys).animeAutoModel);   // "" (nothing prepared): disarmed
    sys->anime.late.NewModel();
}
pmk::AnimeAutoSwitch& AnimeSwitch(CodecSys* sys) { return sys->anime.sw; }
void AnimePushed(CodecSys* sys, bool pushed) { sys->anime.lastPushed = pushed; }
void AnimeRestart(CodecSys* sys)
{
    sys->anime.late.Restart();       // the warm-up again (PushMpcAnimeKeepUp.h)
    sys->anime.lastPushed = false;   // ... and no time from before fed with a timestamp from after
}

// the measured class through its DrawnPolicy (win_anime_route.h AnimeAutoSwitch): on once the picture is drawn animation
// (rendered 3D CG too, never a denoise + sharpen model there), off again when a later shot is measured as something else
// (the class itself needs 2 s of margin to change; the engine is reopened at most once per 30 s). Every measured state
// comes here: a change held back by the 30 s limit is made by a later one
void AnimeFollow(CodecSys* sys, int cls, bool cg)
{
    const double now = NowS();
    if (sys->anime.sw.Paused() && sys->anime.late.RetryDue(now)) {
        if (sys->anime.sw.SteppedDown()) sys->anime.late.ModelChanged();   // back from the cheaper model
        sys->anime.sw.Resume();
        Log(ADDON_LOG_INFO, "anime upscaler (Auto): tried again after the wait (trip %d of %d so far)", sys->anime.late.Trips(), pm::AnimeKeepUp::kMaxTrips);
    }
    if (!sys->anime.sw.Armed() || EngCfg(sys).external || !Eng(sys)) return;
    if (!sys->anime.sw.Update(cls, cg, now)) return;
    pmk::EngineCfg c2 = pmk::AnimeAutoConfig(EngCfg(sys), !sys->anime.sw.Next().empty());
    c2.animeModel = sys->anime.sw.Next();
    std::string why;
    auto e = pmk::OpenEngine(c2, why);
    if (!e) { Log(ADDON_LOG_WARNING, "anime upscaler (Auto) not switched: %s", why.c_str()); sys->anime.sw.Disarm(); return; }
    if (!SameOutput(sys, *e)) {   // never resize mid-stream
        Log(ADDON_LOG_WARNING, "anime upscaler (Auto) not switched: output %dx%d would replace %dx%d", e->OutWidth(), e->OutHeight(), Eng(sys)->OutWidth(), Eng(sys)->OutHeight());
        sys->anime.sw.Disarm(); return;
    }
    sys->anime.sw.Commit(now);
    const bool want = !c2.animeModel.empty();
    SwapEngine(sys, std::move(e), c2);
    Log(ADDON_LOG_INFO, "anime upscaler (Auto): %s, measured %s%s", want ? c2.animeModel.c_str() : "off", pushmpc::content::ClassName(cls), cg ? " (rendered 3D CG)" : "");
}

// Auto's anime upscaler that does not keep up here (its cost was a prior, card 1.0; PushMpcAnimeKeepUp.h): fed the
// model's time on each source frame. A trip: the plain route at the same output size (a real one: a cheaper ranked
// model priced on the model's on-time speed, when one fits and opens), then the stream's own model again after the
// back-off. When nothing else opens at the same size, the trip does not count and the model keeps running.
void AnimeLateCheck(CodecSys* sys)
{
    if (!sys->anime.lastPushed || !Eng(sys) || sys->anime.sw.Running().empty() || PaceFrameUs(sys) <= 0) return;
    const double ms = Eng(sys)->AnimeMs(), frameMs = PaceFrameUs(sys) / 1000.0, now = NowS();
    const pm::AnimeKeepUp::Trip trip = sys->anime.late.FeedMs(ms, frameMs, double(Prev(sys).pts) / 1e6, now);
    if (trip == pm::AnimeKeepUp::Trip::None) return;
    const std::string was = sys->anime.sw.Running();
    char counts[200];
    std::snprintf(counts, sizeof(counts), "%d of the last %d frames (%.1f s) over a source frame (median of those %.1f ms of %.1f)", sys->anime.late.LastLate(),
                  sys->anime.late.LastSeen(), sys->anime.late.LastWindowS(), sys->anime.late.LastMedianMs(), frameMs);
    int next = -1;
    if (trip == pm::AnimeKeepUp::Trip::Real)
        next = pm::AnimeSrStepDown(pm::AnimeSrModelIndex(std::wstring(was.begin(), was.end())), sys->anime.late.OnTimeMs(), unsigned(WorkW(sys)), unsigned(WorkH(sys)),
                                   unsigned(Eng(sys)->OutWidth()), unsigned(Eng(sys)->OutHeight()), 1000.0 / frameMs);
    // the cheaper model, else (or when it does not open) the plain route, at the same output size
    std::string why;
    std::unique_ptr<pmk::IEngine> e;
    pmk::EngineCfg c2;
    std::vector<int> tries;
    if (next >= 0) tries.push_back(next);
    tries.push_back(-1);
    for (const int m : tries) {
        c2 = pmk::AnimeAutoConfig(EngCfg(sys), m >= 0);
        c2.animeModel = m >= 0 ? AnimeModelId(m) : std::string();
        std::string w;
        e = pmk::OpenEngine(c2, w);
        if (e && !SameOutput(sys, *e)) { e.reset(); w = "another output size"; }
        if (e) break;
        why += (why.empty() ? "" : "; ") + (m >= 0 ? c2.animeModel : std::string("the plain route")) + ": " + w;
    }
    if (!e) {
        sys->anime.late.Defer(now);
        Log(ADDON_LOG_WARNING, "anime upscaler (Auto) %s: %s, but nothing else opened (%s): it keeps running; %s", was.c_str(), counts, why.c_str(),
            sys->anime.late.GaveUp() ? "not checked again" : ("checked again in " + std::to_string(int(sys->anime.late.LastWaitS())) + " s").c_str());
        return;
    }
    SwapEngine(sys, std::move(e), c2);
    const char* kind = trip == pm::AnimeKeepUp::Trip::Real ? "the long wait" : "transient";
    if (!c2.animeModel.empty()) {
        sys->anime.sw.StepDown(c2.animeModel, now);
        sys->anime.late.ModelChanged();
        Log(ADDON_LOG_WARNING, "anime upscaler (Auto) %s: %s: the cheaper %s for %.0f s, then %s again (trip %d, %s)", was.c_str(), counts, c2.animeModel.c_str(),
            sys->anime.late.LastWaitS(), was.c_str(), sys->anime.late.Trips(), kind);
    } else {
        sys->anime.sw.Pause();
        Log(ADDON_LOG_WARNING, "anime upscaler (Auto) %s: %s: the plain route for %.0f s (%s), then the model again (trip %d, %s)", was.c_str(), counts,
            sys->anime.late.LastWaitS(), next >= 0 ? ("the cheaper " + AnimeModelId(next) + " did not open: " + why).c_str() : "no cheaper model fits",
            sys->anime.late.Trips(), kind);
    }
}

} // namespace pmkodi

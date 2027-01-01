// anime_switch.cpp: Auto's anime upscaler on the engines route: follows the measured class; the late film there: what gives way (logic/auto/step/playing.h)
#include "adapter.h"

namespace pmkodi {

void AnimeOpen(CodecSys* sys, bool anew)
{
    if (anew || EngCfg(sys).animeAutoModel.empty()) sys->anime.sw.Arm(EngCfg(sys).animeAutoModel); else sys->anime.sw.Reopened();   // "" (nothing prepared): disarmed
    pm::step::PlayingFilm& film = sys->anime.film;   // an engine opens for the film, or for a change of the user's: nothing is given up. For HDR that ended: what the film gave up stays
    film.Told([](const std::string& line) { Log(ADDON_LOG_WARNING, "%s", line.c_str()); });
    if (anew) film.Open("", pmk::StoredPreset(), pm::MonoS()); else film.NewGraph();
    film.Rate(EngCfg(sys).srcFps);
    film.Last(Eng(sys) && Eng(sys)->Hdr() && EngCfg(sys).sdrToHdr != 1 ? pm::step::kHdrStep : "");   // the user's own On stays, whatever it takes
    film.Screen(EngCfg(sys).displayHz, Eng(sys) && Eng(sys)->pace.ask && Eng(sys)->pace.ask->facts.vrr == 1); film.Decided();
    sys->anime.taken = pm::step::BreaksOf(sys->in->breaks.load());
}
void AnimeClose(CodecSys* sys) { sys->anime.opening = {}; }
pmk::AnimeAutoSwitch& AnimeSwitch(CodecSys* sys) { return sys->anime.sw; }
pm::step::PlayingFilm& Plays(CodecSys* sys) { return sys->anime.film; }
void LateWork(CodecSys* sys, double fromS) { sys->anime.film.Worked((pm::MonoS() - fromS) * 1000.0); }
const char* FilmBroke(CodecSys* sys)
{
    const pm::step::Breaks now = pm::step::BreaksOf(sys->in->breaks.load()), was = std::exchange(sys->anime.taken, now);
    return now == was ? nullptr : now.speed != was.speed ? "another playing speed" : "a pause";
}

namespace {
// the models in order ("" = the plain route), each opened beside the running engine: pictures go on, then(what opened) comes with a later picture
void OpenBeside(CodecSys* sys, std::vector<std::string> models, std::function<void(AnimeOpened)> then)
{
    sys->anime.opened = std::move(then);
    sys->anime.opening.Start([cfg = EngCfg(sys), left = EngineLeft(sys->in), w = Eng(sys)->OutWidth(), h = Eng(sys)->OutHeight(), models = std::move(models)] {
        AnimeOpened o;
        for (const std::string& m : models) {
            o.cfg = pmk::AnimeAutoConfig(cfg, !m.empty());
            o.cfg.animeModel = m;
            std::string why;
            o.e = pmk::OpenEngine(o.cfg, left, why);
            if (o.e && (o.e->OutWidth() != w || o.e->OutHeight() != h)) {   // never resize mid-stream
                why = "output " + std::to_string(o.e->OutWidth()) + "x" + std::to_string(o.e->OutHeight()) + " would replace " + std::to_string(w) + "x" + std::to_string(h);
                o.e.reset();
            }
            if (o.e) break;
            o.why += (o.why.empty() ? "" : "; ") + (m.empty() ? std::string("the plain route") : m) + ": " + why;
        }
        return o;
    });
}
// true: an engine is still opening. One that is there goes to who asked for it; the pictures got another size meanwhile: it is dropped
bool Opening(CodecSys* sys)
{
    if (auto o = sys->anime.opening.Take()) {
        const pmk::EngineCfg& now = EngCfg(sys);
        if (!Eng(sys) || now.width != o->cfg.width || now.height != o->cfg.height || now.bits != o->cfg.bits) return false;
        sys->anime.opened(std::move(*o));
    }
    return sys->anime.opening.Busy();
}
}

// the measured class through its DrawnPolicy (win_anime_route.h AnimeAutoSwitch): on once the picture is drawn animation
// (rendered 3D CG too, never a denoise + sharpen model there), off again when a later shot is measured as something else
// (the class itself needs 2 s of margin to change; the engine is reopened at most once per 30 s). Every measured state
// comes here: a change held back by the 30 s limit is made by a later one
void AnimeFollow(CodecSys* sys, int cls, bool cg)
{
    if (Opening(sys)) return;
    const double now = pm::MonoS();
    if (sys->anime.sw.Paused() && !sys->anime.film.StepBack(now).empty()) {
        sys->anime.sw.Resume();
        Log(ADDON_LOG_INFO, "anime upscaler (Auto): its own model again: there is room for it, or the film was at a break");
    }
    if (!sys->anime.sw.Armed() || EngCfg(sys).external || !Eng(sys)) return;
    if (!sys->anime.sw.Update(cls, cg, now)) return;
    OpenBeside(sys, { sys->anime.sw.Next() }, [sys, cls, cg](AnimeOpened o) {
        if (!o.e) { Log(ADDON_LOG_WARNING, "anime upscaler (Auto) not switched: %s", o.why.c_str()); sys->anime.sw.Disarm(); return; }
        sys->anime.sw.Commit(pm::MonoS());
        const std::string model = o.cfg.animeModel;
        SwapEngine(sys, std::move(o.e), o.cfg);
        Log(ADDON_LOG_INFO, "anime upscaler (Auto): %s, measured %s%s", model.empty() ? "off" : model.c_str(), pushmpc::content::ClassName(cls), cg ? " (rendered 3D CG)" : "");
    });
}

// The film does not keep up on the engines route: made pictures and the anime model give way in the preset's order (step/playing.h). The model: a
// cheaper ranked one when it opens, else the plain route, at the same output size; when nothing else opens, the model keeps running
void LateCheck(CodecSys* sys)
{
    pm::step::PlayingFilm& film = sys->anime.film;
    const double frameMs = PaceInterval(sys) / 1000.0, now = pm::MonoS();
    if (const char* what = FilmBroke(sys)) film.Seek(now, what);
    film.Speed(PlayingSpeed(sys->in), now);   // the pictures' times are the film's own (FramesOut); a pause is a break alone
    film.Source();
    if (Opening(sys) || !Eng(sys)) return;
    const std::string was = sys->anime.sw.Running();
    if (film.Look(now, EngCfg(sys).smoother == pm::wire::kUnset ? PaceK(sys) : 1, [&](std::string_view type, int) { return type == pm::step::kAnimeStep && !was.empty(); })   // the user's own count stays
        != pm::step::PlayingFilm::Gives::Step) return;
    if (film.Step() == pm::step::kHdrStep) {
        const auto [took, left] = film.Took(); film.StepGiven(now);
        return HdrLeave(sys->in, "not even its own pictures keep up with it (" + film.Counts() + ")", took > left ? pm::live::Lack{ "", "slow", took, left } : pm::live::Lack{ "", "other" });
    }
    const pmk::AnimeCosts costs = pmk::AnimeCostsOf(EngCfg(sys));
    const int next = pm::AnimeSrStepDown(pm::policy::OrderOf(EngCfg(sys).preset).policy, pm::AnimeSrModelIndex(std::wstring(was.begin(), was.end())), unsigned(WorkW(sys)), unsigned(WorkH(sys)),
                                         unsigned(Eng(sys)->OutWidth()), unsigned(Eng(sys)->OutHeight()), 1000.0 / frameMs, costs.card, costs.learned.data());
    std::vector<std::string> tries;
    if (next >= 0) tries.push_back(AnimeModelId(next));
    tries.emplace_back();
    OpenBeside(sys, std::move(tries), [sys, was, next, said = film.Counts()](AnimeOpened o) {
        const double at = pm::MonoS();
        if (!o.e) {
            sys->anime.film.Refused(at);
            Log(ADDON_LOG_WARNING, "anime upscaler (Auto) %s: %s, but nothing else opened (%s): it keeps running", was.c_str(), said.c_str(), o.why.c_str());
            return;
        }
        const std::string model = o.cfg.animeModel;
        SwapEngine(sys, std::move(o.e), o.cfg);
        sys->anime.film.StepGiven(at);
        if (model.empty()) sys->anime.sw.Pause(); else sys->anime.sw.StepDown(model, at);
        Log(ADDON_LOG_WARNING, "anime upscaler (Auto) %s: %s: %s from here%s", was.c_str(), said.c_str(), model.empty() ? "the plain route" : ("the cheaper " + model).c_str(),
            !model.empty() ? "" : next >= 0 ? (" (the cheaper " + AnimeModelId(next) + " did not open: " + o.why + ")").c_str() : " (no cheaper model fits)");
    });
}

} // namespace pmkodi

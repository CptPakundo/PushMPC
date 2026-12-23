// anime_switch.cpp: Auto's anime upscaler on the engines route: follows the measured class; the late film: what gives way (logic/auto/step/film.h)
#include "adapter.h"

namespace pmkodi {

void AnimeOpen(CodecSys* sys)
{
    sys->anime.sw.Arm(EngCfg(sys).animeAutoModel);   // "" (nothing prepared): disarmed
    LateOpen(sys);
}
void LateOpen(CodecSys* sys)
{
    sys->anime.late = pm::step::LateFilm(pm::policy::OrderOf(pmk::StoredPreset()));
    sys->anime.late.Shown(EngCfg(sys).displayHz, EngCfg(sys).srcFps, Eng(sys) && Eng(sys)->pace.ask && Eng(sys)->pace.ask->facts.vrr == 1);
    sys->anime.taken = pm::step::BreaksOf(sys->in->breaks.load());
}
void AnimeClose(CodecSys* sys) { sys->anime.opening = {}; }
pmk::AnimeAutoSwitch& AnimeSwitch(CodecSys* sys) { return sys->anime.sw; }
pm::step::LateFilm& Late(CodecSys* sys) { return sys->anime.late; }
void LateWork(CodecSys* sys, double fromS) { sys->anime.workMs += (pm::MonoS() - fromS) * 1000.0; }
void LateSpeed(CodecSys* sys)
{
    const pm::step::Breaks now = pm::step::BreaksOf(sys->in->breaks.load()), was = std::exchange(sys->anime.taken, now);
    if (now != was && sys->anime.late.Break(pm::MonoS(), now.speed != was.speed ? pm::step::Broke::Speed : pm::step::Broke::Stand)) Log(ADDON_LOG_INFO, "%s: the made pictures given up are back", now.speed != was.speed ? "another playing speed" : "a pause");
}
void LateSeek(CodecSys* sys)
{
    sys->anime.workMs = 0;
    if (sys->anime.late.Break(pm::MonoS())) Log(ADDON_LOG_INFO, "a seek: the made pictures given up are back");
}

namespace {
// the models in order ("" = the plain route), each opened beside the running engine: pictures go on, then(what opened) comes with a later picture
void OpenBeside(CodecSys* sys, std::vector<std::string> models, std::function<void(AnimeOpened)> then)
{
    sys->anime.opened = std::move(then);
    sys->anime.opening.Start([cfg = EngCfg(sys), w = Eng(sys)->OutWidth(), h = Eng(sys)->OutHeight(), models = std::move(models)] {
        AnimeOpened o;
        for (const std::string& m : models) {
            o.cfg = pmk::AnimeAutoConfig(cfg, !m.empty());
            o.cfg.animeModel = m;
            std::string why;
            o.e = pmk::OpenEngine(o.cfg, why);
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
    if (sys->anime.sw.Paused() && !sys->anime.late.StepBack(now).empty()) {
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

// The film does not keep up on the engines route: made pictures and the anime model give way in the preset's order (step/film.h). The model: a
// cheaper ranked one when it opens, else the plain route, at the same output size; when nothing else opens, the model keeps running
void LateCheck(CodecSys* sys)
{
    LateSpeed(sys);
    if (Opening(sys) || !Eng(sys)) return;
    const double frameMs = PaceInterval(sys) / 1000.0, now = pm::MonoS();
    pm::step::LateFilm& late = sys->anime.late;
    late.Work(std::exchange(sys->anime.workMs, 0.0), frameMs);
    const std::string was = sys->anime.sw.Running();
    const auto gives = late.Judge(now, EngCfg(sys).smoother == pm::wire::kUnset ? PaceK(sys) : 1, [&](std::string_view type, int) { return type == pm::step::kAnimeStep && !was.empty(); });   // the user's own count stays
    if (const char* why = late.Kept()) Log(ADDON_LOG_INFO, "the film is late, %s", why);
    if (gives == pm::step::LateFilm::Gives::Pictures) Log(ADDON_LOG_WARNING, "%s: x%d from here", late.Counts().c_str(), PaceK(sys));
    if (gives != pm::step::LateFilm::Gives::Step) return;
    const pmk::AnimeCosts costs = pmk::AnimeCostsOf(EngCfg(sys));
    const int next = pm::AnimeSrStepDown(pm::policy::OrderOf(EngCfg(sys).preset).policy, pm::AnimeSrModelIndex(std::wstring(was.begin(), was.end())), unsigned(WorkW(sys)), unsigned(WorkH(sys)),
                                         unsigned(Eng(sys)->OutWidth()), unsigned(Eng(sys)->OutHeight()), 1000.0 / frameMs, costs.card, costs.learned.data());
    std::vector<std::string> tries;
    if (next >= 0) tries.push_back(AnimeModelId(next));
    tries.emplace_back();
    OpenBeside(sys, std::move(tries), [sys, was, next, said = late.Counts()](AnimeOpened o) {
        const double at = pm::MonoS();
        if (!o.e) {
            sys->anime.late.Refused(at);
            Log(ADDON_LOG_WARNING, "anime upscaler (Auto) %s: %s, but nothing else opened (%s): it keeps running", was.c_str(), said.c_str(), o.why.c_str());
            return;
        }
        const std::string model = o.cfg.animeModel;
        SwapEngine(sys, std::move(o.e), o.cfg);
        sys->anime.late.StepGiven(at);
        if (model.empty()) sys->anime.sw.Pause(); else sys->anime.sw.StepDown(model, at);
        Log(ADDON_LOG_WARNING, "anime upscaler (Auto) %s: %s: %s from here%s", was.c_str(), said.c_str(), model.empty() ? "the plain route" : ("the cheaper " + model).c_str(),
            !model.empty() ? "" : next >= 0 ? (" (the cheaper " + AnimeModelId(next) + " did not open: " + o.why + ")").c_str() : " (no cheaper model fits)");
    });
}

} // namespace pmkodi

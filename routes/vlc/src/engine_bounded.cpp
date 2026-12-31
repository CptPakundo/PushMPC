// pm_engine of the VLC module: its engine (engine_own.h) behind a bound (engines/bounded_engine.h). A driver that stands in a call holds the film for as long as the film can wait, once. From then on
// every call answers at once that there is no pair and nothing to make, the film goes on with its own pictures to its end, and the log, the app and the status text say why. The next film
// is refused that engine as long as the call stands: Auto takes the processor's in place of the graphics card's.
//   What the call may still read or write is the module's to say (PM_ENGINE_STUCK, pm_engine_keep): its pictures and surfaces.
#include "engine_own.h"
#include "../../../logic/settings/core_wire.h"
#include "../../../logic/status/live.h"
#include <cstdio>
#include <type_traits>
#include <utility>
#include <vector>

namespace {
struct Own { pm_own *p = nullptr; ~Own() { if (p) pm_own_close(p); } };
struct Kept { int r; char err[512]; Kept() : r(0), err{} {} };   // a constructor: GCC 10 takes no {} for an array with a value of its own
using Calls = pm::BoundedEngine<Own, Kept>;
constexpr int kNone = -1;
void SetErr(char *err, size_t n, const std::string &s) { if (err && n) std::snprintf(err, n, "%s", s.c_str()); }
}

struct pm_engine {
    std::shared_ptr<pm_told> to; std::unique_ptr<Calls> calls;
    pm_own *own = nullptr;   // the engine itself, for what cannot stand; null from a call on that was left
};

namespace {
template <class F> int Call(pm_engine *e, const char *what, char *err, size_t n, F f, bool opens = false)
{
    std::string why = "the engine does not answer";
    if (!e->own) { SetErr(err, n, why); return kNone; }
    const bool bounds = pm_own_bounds(e->own);
    if (bounds && !opens && !pm_own_later(e->own)) return f(e->own, err, n);   // no second thread for it
    const auto call = [f](Own &o, Kept &k) { k.err[0] = 0; k.r = f(o.p, k.err, sizeof(k.err)); };
    if (!(opens ? e->calls->Open(why, call) : e->calls->Do(what, why, call, bounds ? pm::step::CallTime::kMostMs : 0))) { SetErr(err, n, why); return PM_ENGINE_STUCK; }   // bounds: the module's own word comes first
    const Kept &k = e->calls->Has();
    if (k.err[0]) SetErr(err, n, k.err);
    return k.r;
}
template <class F> void Tell(pm_engine *e, const char *what, F f) { (void)Call(e, what, nullptr, 0, [f](pm_own *o, char *, size_t) { f(o); return 0; }); }
// which engine: that one, or none (why)
bool Open(pm_engine *e, const pm_engine_cfg &c, bool gpu, pm_engine_say say, void *user, std::string &why)
{
    const char *const name = gpu ? pm::kVulkanName : pm::kCpuName;
    const pm::live::Lack before = e->to ? e->to->lack : pm::live::Lack{};
    e->to = std::make_shared<pm_told>(); e->to->say = say; e->to->sayTo = user;
    if (!before.why.empty()) e->to->Lacks(before);
    if (Calls::Away(name, why)) { e->to->Lacks(pm::live::EngineAway()); return false; }
    auto own = std::make_unique<Own>(); Own *const at = own.get();
    auto calls = std::make_unique<Calls>(std::vector<std::string>{ name }, c.fps, [e](const std::string &call, bool ends) {
        if (e->own && ends) e->to->Film("the engine's end is left to itself (" + call + ")");
        else if (e->own) e->to->door.Through([&] {
            if (e->to->film) e->to->film(e->to->filmTo, ("the engine does not answer (" + call + "): the film goes on without added pictures").c_str());
            e->to->live->Left();
        });
        e->to->door.Shut(); e->own = nullptr;
    }, std::move(own));
    if (!calls->Open(why, [c, gpu, say, to = e->to](Own &o, Kept &k) { o.p = pm_own_open(&c, gpu, say != nullptr, to, k.err, sizeof(k.err)); })) { e->to->lack = pm::live::EngineAway(); return false; }
    if (!at->p) { why = calls->Has().err; return false; }
    e->calls = std::move(calls); e->own = at->p;
    return true;
}
}

extern "C" pm_engine *pm_engine_open(const pm_engine_cfg *cfg, char *err, size_t errsize) { return pm_engine_open_grain(cfg, nullptr, nullptr, err, errsize); }
extern "C" pm_engine *pm_engine_open_grain(const pm_engine_cfg *cfg, pm_engine_say say, void *user, char *err, size_t errsize)
{
    if (!cfg || cfg->width < 16 || cfg->height < 16 || cfg->bits < 8 || cfg->bits > 16) { SetErr(err, errsize, cfg ? "pm_engine: bad picture size" : "pm_engine: no configuration"); return nullptr; }
    pm_engine_cfg held = *cfg;   // the values the engine runs: a refused HUD Lock code or quality as its row's Auto (reopen, calibration reuse them)
    int hud = pm::wire::kUnset;
    std::string told, why;
    const std::string note = pm::wire::EngineCfgHeld(held.hud_lock, held.quality, hud);
    pm::wire::TellOnce(note.empty(), [&] { told = note + "; "; SetErr(err, errsize, note); });
    auto e = std::make_unique<pm_engine>();
    if (cfg->engine != PM_ENGINE_CPU) {
        if (Open(e.get(), held, true, say, user, why)) return e.release();
        if (cfg->engine == PM_ENGINE_GPU) { SetErr(err, errsize, "GPU engine: " + why); return nullptr; }
        SetErr(err, errsize, told + "GPU engine unavailable (" + why + "): CPU engine");
    }
    if (Open(e.get(), held, false, say, user, why)) return e.release();
    SetErr(err, errsize, why);
    return nullptr;
}
extern "C" int pm_engine_away(char *lack, size_t n)
{
    const bool away = pm::EnginesAway::Any();
    SetErr(lack, n, away ? pm::live::LackText(pm::live::EngineAway()) : ""); return away ? 1 : 0;
}
extern "C" void pm_engine_close(pm_engine *e)
{
    if (!e) return;
    if (e->own) pm_own_let(e->own);
    e->calls.reset();
    e->to->door.Shut(); e->to->live.reset();   // whatever a call that was left still has of it
    delete e;
}
extern "C" void pm_engine_keep(pm_engine *e, void (*release)(void *), void *its)
{
    std::shared_ptr<void> held(its, release);
    if (e->own) pm_own_keep(e->own, std::move(held)); else if (e->calls) e->calls->Keep(std::move(held));
}

// ---- pictures: the caller's memory is named in the call and stays the caller's
extern "C" int pm_engine_push(pm_engine *e, const pm_yuv *src, int contiguous, char *err, size_t n) { return Call(e, "push", err, n, [s = *src, contiguous](pm_own *o, char *w, size_t m) { return pm_own_push(o, &s, contiguous, w, m); }); }
extern "C" int pm_engine_push_dmabuf(pm_engine *e, const pm_dmabuf *src, int contiguous, char *err, size_t n) { return Call(e, "push", err, n, [s = *src, contiguous](pm_own *o, char *w, size_t m) { return pm_own_push_dmabuf(o, &s, contiguous, w, m); }); }
extern "C" int pm_engine_check_dup(pm_engine *e, const pm_yuv *src, int contiguous, char *err, size_t n) { return Call(e, "compare", err, n, [s = *src, contiguous](pm_own *o, char *w, size_t m) { return pm_own_check_dup(o, &s, contiguous, w, m); }); }
extern "C" int pm_engine_check_dup_dmabuf(pm_engine *e, const pm_dmabuf *src, int contiguous, char *err, size_t n) { return Call(e, "compare", err, n, [s = *src, contiguous](pm_own *o, char *w, size_t m) { return pm_own_check_dup_dmabuf(o, &s, contiguous, w, m); }); }
extern "C" int pm_engine_ahead(pm_engine *e, const pm_yuv *src, int follows, char *err, size_t n) { return Call(e, "take ahead", err, n, [s = *src, follows](pm_own *o, char *w, size_t m) { return pm_own_ahead(o, &s, follows, w, m); }); }
extern "C" int pm_engine_ahead_dmabuf(pm_engine *e, const pm_dmabuf *src, int follows, char *err, size_t n) { return Call(e, "take ahead", err, n, [s = *src, follows](pm_own *o, char *w, size_t m) { return pm_own_ahead_dmabuf(o, &s, follows, w, m); }); }
static int Gave(pm_engine *e, int r, bool made) { if (!r && e->calls) e->calls->Gave(made); return r; }
extern "C" int pm_engine_generate(pm_engine *e, float t, const pm_yuv_out *out) { return Gave(e, Call(e, "make a picture", nullptr, 0, [to = *out, t](pm_own *o, char *, size_t) { return pm_own_generate(o, t, &to); }), true); }
extern "C" int pm_engine_generate_dmabuf(pm_engine *e, float t, const pm_dmabuf *dst, char *err, size_t n) { return Gave(e, Call(e, "make a picture", err, n, [to = *dst, t](pm_own *o, char *w, size_t m) { return pm_own_generate_dmabuf(o, t, &to, w, m); }), true); }
extern "C" int pm_engine_real(pm_engine *e, const pm_yuv_out *out, char *err, size_t n) { return Gave(e, Call(e, "hand out a picture", err, n, [to = *out](pm_own *o, char *w, size_t m) { return pm_own_real(o, &to, w, m); }), false); }
extern "C" int pm_engine_real_dmabuf(pm_engine *e, const pm_dmabuf *dst, char *err, size_t n) { return Gave(e, Call(e, "hand out a picture", err, n, [to = *dst](pm_own *o, char *w, size_t m) { return pm_own_real_dmabuf(o, &to, w, m); }), false); }
extern "C" int pm_engine_tap_ok(pm_engine *e) { return Call(e, "look at a picture", nullptr, 0, [](pm_own *o, char *, size_t) { return pm_own_tap_ok(o); }) > 0; }
extern "C" int pm_engine_tap_dmabuf(pm_engine *e, const pm_dmabuf *src, int clip, uint32_t *words, size_t cap, int *cw, int *ch, char *err, size_t n)
{
    struct Seen { std::vector<uint32_t> words; int w = 0, h = 0; }; const auto seen = std::make_shared<Seen>(); seen->words.resize(cap);
    const int r = Call(e, "look at a picture", err, n, [s = *src, clip, seen](pm_own *o, char *w, size_t m) { return pm_own_tap_dmabuf(o, &s, clip, seen->words.data(), seen->words.size(), &seen->w, &seen->h, w, m); });
    if (r > 0) { std::copy_n(seen->words.data(), size_t(r), words); *cw = seen->w; *ch = seen->h; }
    return r;
}
extern "C" int pm_engine_dmabuf_ok(const pm_engine *e, const char **why)
{
    const int r = Call(const_cast<pm_engine *>(e), "open for surfaces", nullptr, 0, [](pm_own *o, char *, size_t) { return pm_own_dmabuf_ok(o, nullptr); });
    if (why && !e->own) *why = "the engine does not answer"; else if (why) (void)pm_own_dmabuf_ok(e->own, why);   // known now
    return r > 0;
}
extern "C" int pm_engine_off_card(pm_engine *e) { return pm_engine_left_on_card(e) && Call(e, "open", nullptr, 0, [](pm_own *o, char *, size_t) { return pm_own_off_card(o); }, true) > 0; }
extern "C" void pm_engine_failed(pm_engine *e, const char *why) { Tell(e, "a word to it", [w = std::string(why)](pm_own *o) { pm_own_failed(o, w.c_str()); }); }
extern "C" void pm_engine_forget(pm_engine *e) { Tell(e, "forget", [](pm_own *o) { pm_own_forget(o); }); }
extern "C" void pm_engine_ahead_drop(pm_engine *e, int all) { Tell(e, "a word to it", [all](pm_own *o) { pm_own_ahead_drop(o, all); }); }
extern "C" void pm_engine_set_dedup(pm_engine *e, int on) { Tell(e, "a word to it", [on](pm_own *o) { pm_own_set_dedup(o, on); }); }
extern "C" void pm_engine_plain(pm_engine *e, int on) { Tell(e, "a word to it", [on](pm_own *o) { pm_own_plain(o, on); }); }

// ---- the plan and the books
extern "C" int pm_engine_decide(pm_engine *e, int smoother, double src_fps, double display_hz, char *why, size_t n)
{
    if (e->own && !pm_own_opens(e->own, smoother)) return pm_own_decide(e->own, smoother, src_fps, display_hz, why, n);
    const int k = Call(e, "open", why, n, [=](pm_own *o, char *w, size_t m) { return pm_own_decide(o, smoother, src_fps, display_hz, w, m); }, true);
    return k > 0 ? k : 1;
}
extern "C" int pm_engine_pair(pm_engine *e, int64_t date_us, int first, double speed, char *why, size_t n) { SetErr(why, n, ""); return e->own ? pm_own_pair(e->own, date_us, first, speed, why, n) : 1; }
extern "C" int pm_engine_most(pm_engine *e) { return e->own ? pm_own_most(e->own) : 1; }
extern "C" int pm_engine_rests(const pm_engine *e) { return !e->own || pm_own_rests(e->own); }
extern "C" void pm_engine_came(pm_engine *e, const int64_t *due_us, const int64_t *there_us, int n, const pm_pair_work *work) { if (e->own) pm_own_came(e->own, due_us, there_us, n, work); }
extern "C" int pm_engine_have_pair(const pm_engine *e) { return e->own ? pm_own_have_pair(e->own) : 0; }
extern "C" int pm_engine_pair_is_cut(const pm_engine *e) { return e->own ? pm_own_pair_is_cut(e->own) : 0; }
extern "C" int pm_engine_last_dup(const pm_engine *e) { return e->own ? pm_own_last_dup(e->own) : 0; }
extern "C" int pm_engine_held_step(pm_engine *e, int repeat, int gap, int *span, int *shown) { if (e->own) return pm_own_held_step(e->own, repeat, gap, span, shown); *span = 1; *shown = 0; return PM_HELD_NEW; }
extern "C" int pm_engine_held_reset(pm_engine *e) { return e->own ? pm_own_held_reset(e->own) : 0; }
extern "C" int pm_engine_later(const pm_engine *e) { return e->own ? pm_own_later(e->own) : 0; }
extern "C" int pm_engine_cleaned(const pm_engine *e) { return e->own ? pm_own_cleaned(e->own) : 0; }
extern "C" int pm_engine_left_on_card(const pm_engine *e) { return e->own ? pm_own_left_on_card(e->own) : 0; }
extern "C" void pm_engine_ahead_date(pm_engine *e, int64_t date_us) { if (e->own) pm_own_ahead_date(e->own, date_us); }
extern "C" void pm_engine_set_fullscreen(pm_engine *e, int fullscreen) { if (e && e->own) pm_own_set_fullscreen(e->own, fullscreen); }
extern "C" void pm_engine_stats_get(const pm_engine *e, pm_engine_stats *out) { if (e->own) pm_own_stats_get(e->own, out); else *out = {}; }
extern "C" int pm_engine_threads(const pm_engine *e) { return e->own ? pm_own_threads(e->own) : 0; }
extern "C" const char *pm_engine_name(const pm_engine *e) { return e->own ? pm_own_name(e->own) : "an engine that does not answer"; }
extern "C" const char *pm_engine_hud(const pm_engine *e) { return e && e->own ? pm_own_hud(e->own) : ""; }
extern "C" void pm_engine_tell(pm_engine *e, pm_engine_say say, void *user) { e->to->film = say; e->to->filmTo = user; }
extern "C" int pm_engine_lack(const pm_engine *e, char *lack, size_t n) { const pm::live::Lack &l = e->to->lack; SetErr(lack, n, l.why.empty() ? "" : pm::live::LackText(l)); return l.why.empty() ? 0 : 1; }
extern "C" void pm_engine_lacks(pm_engine *e, const char *lack) { e->to->live->live.Lacks(pm::live::ReadLack(lack)); }

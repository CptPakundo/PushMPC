// engine_own.h: the module's engine (engine_portable.cpp) as its bound calls it (engine_bounded.cpp). The functions are pm_engine.h's, under pm_own_; what they do stands there.
//   On the engine's own thread, for a driver may stand in them: those of the first part. While none of them runs the engine lies still, so the second part, which reads and keeps its books, is
// called on the module's thread. The player is reached through pm_told alone, whose door shuts when a call was left.
#pragma once
#include "pm_engine.h"
#include "shown.h"
#include "../../../engines/bounded_engine.h"   // Door, and the engines' names
#include "../../../logic/status/lack.h"
#include <memory>
#include <optional>
#include <string>

struct pm_told {
    pm::Door door; std::optional<pm::Shown> live{ std::in_place };   // what plays, for the app and the status text
    pm::live::Lack lack;                                             // ... and what it heard last of what does not run
    pm_engine_say say = nullptr, film = nullptr; void *sayTo = nullptr, *filmTo = nullptr;   // pm_engine_open_grain's log, pm_engine_tell's
    void Log(const std::string &line) { door.Through([&] { if (say && !line.empty()) say(sayTo, line.c_str()); }); }
    void Film(const std::string &line) { door.Through([&] { if (film) film(filmTo, line.c_str()); }); }
    void Lacks(const pm::live::Lack &l) { door.Through([&] { lack = l; live->live.Lacks(l); }); }
    void Runs(const char *engine, int w, int h, double fps, int k) { door.Through([&] { live->Say(engine, w, h, fps, k); }); }
    void Stopped(const std::string &why) { door.Through([&] { live->Stopped(why); }); }
};

struct pm_own;
// ---- on the engine's thread
pm_own *pm_own_open(const pm_engine_cfg *cfg, bool gpu, bool wantsGrain, std::shared_ptr<pm_told> to, char *err, size_t n);   // cfg: held to what its rows allow; gpu: that engine or none, else the processor's
void pm_own_close(pm_own *e);
int pm_own_decide(pm_own *e, int smoother, double src_fps, double display_hz, char *why, size_t n);   // there where it opens an engine (pm_own_opens)
int pm_own_push(pm_own *e, const pm_yuv *src, int contiguous, char *err, size_t n);
int pm_own_push_dmabuf(pm_own *e, const pm_dmabuf *src, int contiguous, char *err, size_t n);
int pm_own_generate(pm_own *e, float t, const pm_yuv_out *out);
int pm_own_generate_dmabuf(pm_own *e, float t, const pm_dmabuf *dst, char *err, size_t n);
int pm_own_check_dup(pm_own *e, const pm_yuv *src, int contiguous, char *err, size_t n);
int pm_own_check_dup_dmabuf(pm_own *e, const pm_dmabuf *src, int contiguous, char *err, size_t n);
int pm_own_ahead(pm_own *e, const pm_yuv *src, int follows, char *err, size_t n);
int pm_own_ahead_dmabuf(pm_own *e, const pm_dmabuf *src, int follows, char *err, size_t n);
int pm_own_real(pm_own *e, const pm_yuv_out *out, char *err, size_t n);
int pm_own_real_dmabuf(pm_own *e, const pm_dmabuf *dst, char *err, size_t n);
int pm_own_tap_ok(pm_own *e);
int pm_own_tap_dmabuf(pm_own *e, const pm_dmabuf *src, int clip, uint32_t *words, size_t cap, int *cw, int *ch, char *err, size_t n);
int pm_own_dmabuf_ok(const pm_own *e, const char **why);
int pm_own_off_card(pm_own *e);
void pm_own_failed(pm_own *e, const char *why);
void pm_own_forget(pm_own *e);
void pm_own_ahead_drop(pm_own *e, int all);
void pm_own_set_dedup(pm_own *e, int on);
void pm_own_plain(pm_own *e, int on);
// ---- on the module's, while the engine lies still
bool pm_own_bounds(const pm_own *e);                 // Apple's runs: its module bounds each call by itself (pmeng.h wait_ms)
bool pm_own_opens(const pm_own *e, int smoother);    // the plan opens an engine: Apple's
void pm_own_let(pm_own *e);                          // ... whose end its module bounds too
void pm_own_keep(pm_own *e, std::shared_ptr<void> its);   // for a call of that module
int pm_own_pair(pm_own *e, int64_t date_us, int first, double speed, char *why, size_t n);
int pm_own_most(pm_own *e);
int pm_own_rests(const pm_own *e);
void pm_own_came(pm_own *e, const int64_t *due_us, const int64_t *there_us, int n, const pm_pair_work *work);
int pm_own_have_pair(const pm_own *e);
int pm_own_pair_is_cut(const pm_own *e);
int pm_own_last_dup(const pm_own *e);
int pm_own_held_step(pm_own *e, int repeat, int gap, int *span, int *shown);
int pm_own_held_reset(pm_own *e);
int pm_own_later(const pm_own *e);
int pm_own_cleaned(const pm_own *e);
int pm_own_left_on_card(const pm_own *e);
void pm_own_ahead_date(pm_own *e, int64_t date_us);
void pm_own_set_fullscreen(pm_own *e, int fullscreen);
void pm_own_stats_get(const pm_own *e, pm_engine_stats *out);
int pm_own_threads(const pm_own *e);
const char *pm_own_name(const pm_own *e);
const char *pm_own_hud(const pm_own *e);

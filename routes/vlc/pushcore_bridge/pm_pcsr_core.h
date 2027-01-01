// pm_pcsr_core.h: pushcore's upscaler as an OUTPUT upscaler (PushMPC's fork of VLC 3's Direct3D 11 video output,
// display/vlc3/.../pm_pcsr_d3d11.cpp), as pure D3D11 + bridge logic without VLC, so it runs on WARP with the stub core
// (pm_pcsr_test.cpp). The output owns the scaler and its window-size texture; this part decides, per picture, whether
// pushcore's picture is drawn into that texture instead of the scaler's own result.
//
// Two modes:
//   Auto  (the output's default): the scaler is the GPU driver's Super Resolution (RTX / Intel VSR), else NIS, for every
//         picture; pushcore runs only with the anime model, and only while ContentDetect measures the picture as drawn
//         animation (DrawnPolicy.animeUpscaler; Kodi's AnimeAutoSwitch: the first switch at once, then at most one per
//         30 s), and only on the NIS scaler: next to the driver's Super Resolution the anime model waits for the
//         phase-4 verdict, as in every player (PcsrAutoRefusal, content_detect.h). Rule: fidelity to the source. For anything else the driver's upscaler on the decoder's picture is closer
//         to the source than pushcore's (whose output takes one more 4:2:0 round trip and a bilinear step to the window).
//         The class is measured without pushcore (pm_pc_measure_open: ContentDetect alone on the output's device).
//   Anime (asked for, a pin): pushcore's anime model for every picture from the first one, on any content (pinned
//         values win: no wait for the drawn verdict, no switch on the measured class); pushcore's Video Super Resolution
//         only when no model is set or the GPU cannot run it. A pinned model that does not keep up keeps running (the
//         late pictures are drawn by the scaler one by one; the log says it is over the budget once per stream).
// Sharing: one pushcore per process, and one plan. PushMPC's filter in VLC's chain asks the bridge first (pm_pc_decide) and
// opens only when it has work (added pictures, grain removal); its open takes the core over. While it holds the core, its graph
// enlarges too: this part says what it can draw (Ask), Auto decides over there, the enlarged pictures come on the film's own
// (Sent, pm_enlarged.h), and nothing is measured, planned or opened here. While nobody holds it (no filter, or none with work) this
// part opens it, at x1. An instance that fails (taken over, or an open that did not work) is closed and tried again
// later with a capped exponential backoff (ShareBackoff); the scaler draws meanwhile. Nothing here gives the core up for the
// stream, except pushcore not keeping up (the late count) in Anime mode without a pinned model (its Video Super Resolution only).
// A bridge without those exports: the caller decides (it keeps its older check that the filter is absent).
// pm_pc_busy is lock-free and reads "free" while another instance is inside its open or update (before Acquire sets the
// owner). That is safe in VLC 3 because the filter's open and update and this Feed all run on the vout thread, one after
// the other; a caller with another threading would need the host's lock around the check and the open.
#pragma once
#include <windows.h>
#include <d3d11_1.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <string>
#include "pm_pushcore.h"
#include "pm_enlarged.h"
#include "pm_pcsr_draw.h"
#include "../../../logic/settings/settings_abi.h"   // PM_SMOOTHER_OFF
#include "../../../logic/settings/settings.h"
#include "win_anime_route.h"    // routes/kodi/src/engine: AnimeAutoSwitch (the measured class -> the anime model)
#include "../../../logic/auto/anime_sr.h"   // the models' ids and their index as the bridge takes it
#include "../../../logic/auto/step/playing.h"   // a late film: what gives way, the rule every host shares

namespace pmpc {

// ---------------------------------------------------------------------------------------------------- the backoff
// When to try the core again after it was lost (taken over, an open or a call failed): 2 s, then doubling up to 60 s. A new stream starts over.
class ShareBackoff {
public:
    static constexpr double kFirstS = 2.0, kMaxS = 60.0;
    void NewStream() { m_delay = 0; m_at = 0; }
    bool MayTry(double nowS) const { return nowS >= m_at; }
    void Lost(double nowS) { m_delay = m_delay <= 0 ? kFirstS : std::min(m_delay * 2, kMaxS); m_at = nowS + m_delay; }
    double Delay() const { return m_delay; }
    double At() const { return m_at; }
private:
    double m_delay = 0, m_at = 0;
};

// ---------------------------------------------------------------------------------------------------- the bridge
struct BridgeFns {
    pm_pc_open_d3d11_fn open = nullptr;
    pm_pc_push_d3d11_fn push = nullptr;
    pm_pc_poll_d3d11_fn pollTex = nullptr;   // not "poll": VLC's vlc_threads.h defines poll() as a macro
    pm_pc_close_fn close = nullptr;
    pm_pc_describe_fn describe = nullptr;
    pm_pc_update_fn update = nullptr;
    pm_pc_output_fn output = nullptr;
    pm_pc_busy_fn busy = nullptr;                   // optional (sharing)
    pm_pc_measure_open_fn measureOpen = nullptr;    // optional (Auto's measurement without the core)
    pm_pc_measure_push_fn measurePush = nullptr;
    pm_pc_hdr_fn hdr = nullptr;                     // optional (the output's SDR to HDR)
    bool Sharing() const { return busy != nullptr; }
    bool Measures() const { return measureOpen && measurePush; }
    // from a loaded pm_pushcore.dll (abi: what pm_pc_abi says, 2 without it)
    static BridgeFns From(HMODULE dll)
    {
        BridgeFns b;
        if (!dll) return b;
        auto sym = [dll](const char* n) { return reinterpret_cast<void*>(GetProcAddress(dll, n)); };
        b.open = reinterpret_cast<pm_pc_open_d3d11_fn>(sym("pm_pc_open_d3d11"));
        b.push = reinterpret_cast<pm_pc_push_d3d11_fn>(sym("pm_pc_push_d3d11"));
        b.pollTex = reinterpret_cast<pm_pc_poll_d3d11_fn>(sym("pm_pc_poll_d3d11"));
        b.close = reinterpret_cast<pm_pc_close_fn>(sym("pm_pc_close"));
        b.describe = reinterpret_cast<pm_pc_describe_fn>(sym("pm_pc_describe"));
        b.update = reinterpret_cast<pm_pc_update_fn>(sym("pm_pc_update"));
        b.output = reinterpret_cast<pm_pc_output_fn>(sym("pm_pc_output"));
        b.busy = reinterpret_cast<pm_pc_busy_fn>(sym("pm_pc_busy"));
        b.measureOpen = reinterpret_cast<pm_pc_measure_open_fn>(sym("pm_pc_measure_open"));
        b.measurePush = reinterpret_cast<pm_pc_measure_push_fn>(sym("pm_pc_measure_push"));
        b.hdr = reinterpret_cast<pm_pc_hdr_fn>(sym("pm_pc_hdr"));
        return b;
    }
};

inline int AnimeModelIndexOf(const std::string& id)
{
    return id.empty() ? -1 : pm::AnimeSrModelIndex(std::wstring(id.begin(), id.end()));
}

// Auto's anime upscaler in the output, by the rules every player shares (content_detect.h): "" when it may run, else
// why not. driverSr: the output's scaler is the driver's Super Resolution (RTX / Intel VSR; not NIS): it stays first
// at DVD size and below (srcH <= 576 lines; P305 = the MPC filter's P302 rule). The Auto
// preset needs no check here: this output upscaler runs pushcore at x1 (cfg.smoother 1), so no frame generation step can
// be lost; with frame generation VLC's filter takes the core over. transfer (H.273): HDR is allowed, pushcore feeds the model its SDR-like proxy.
inline std::string PcsrAutoRefusal(bool driverSr, int transfer, unsigned srcH)
{
    if (!pushmpc::content::AutoAnimeSrBesideVsr(driverSr, srcH))
        return "the driver's Super Resolution stays first at DVD size and below (" + std::to_string(srcH) + " lines)";
    if (!pushmpc::content::AutoAnimeSrTakesTransfer(pushmpc::content::AnimeSrFeed::PushcoreProxy, transfer))
        return "an HDR source (the anime models are made for SDR pictures): the driver's Super Resolution";
    return {};
}

// ---------------------------------------------------------------------------------------------------- the route
enum class PcsrMode { Auto, Anime };

class PcsrCore {
public:
    using LogFn = std::function<void(bool warn, const std::string&)>;
    struct Setup {
        ID3D11Device* dev = nullptr;
        HANDLE mutex = nullptr;        // the player's context lock (the bridge takes it itself)
        pm_pc_cfg cfg{};               // sr 1 with the output size, anime_model NONE, measure 0 (it measures here)
        PcsrMode mode = PcsrMode::Auto;
        std::string autoModel;         // the anime model Auto picked for this source ("" = none)
        double frameMs = 1000.0 / 23.976;
        bool tenBit = false;
        int targetRange = pm::YuvColour::kFull;   // of the R'G'B' in the scaler's texture, as its scaler writes it (D3D11_UpscalerFullRange)
        bool driverSr = false;         // the output's scaler is the driver's Super Resolution (not NIS)
        std::string preset;            // the user's Auto preset: when this film is late ("" = the default one)
    };
    // feed: the whole call (an open in it too); wait: from the push to the end of the drain (the bound is on this part)
    struct Stats { int opens = 0, openFails = 0, lost = 0, updates = 0; double openMsMax = 0, feedMsMax = 0, feedMsSum = 0; int feeds = 0;
                   double waitMsMax = 0, waitMsSum = 0; int waits = 0; };

    PcsrCore() = default;
    PcsrCore(const PcsrCore&) = delete;
    PcsrCore& operator=(const PcsrCore&) = delete;
    ~PcsrCore() { Ask(false); Close(); if (m_meas && m_b.close) m_b.close(m_meas); }

    // false with the reason: nothing of pushcore runs for this stream (Auto without measurement, no draw objects)
    bool Init(const BridgeFns& b, const Setup& s, LogFn log, std::string& why)
    {
        m_b = b; m_s = s; m_log = std::move(log);
        m_film = OfFilm(m_s.preset);
        m_s.cfg.sr = 1; m_s.cfg.measure = 0; m_s.cfg.held_frames = 0; m_s.cfg.deband = 0; m_s.cfg.held_wait = 0; m_s.cfg.real_out = 1;
        m_s.cfg.smoother = PM_SMOOTHER_OFF;   // x1: one picture out per picture
        m_s.cfg.film = NextFilm();   // pushcore comes and goes within it (Open, Close)
        if (!b.open || !b.push || !b.pollTex || !b.close || !b.output || !b.update) { why = "the bridge has no zero-copy path or no settings update"; return false; }
        if (!m_draw.Init(m_s.dev, why)) return false;
        if (b.Measures()) {
            char err[300] = "";
            m_meas = b.measureOpen(&m_s.cfg, m_s.dev, m_s.mutex, err, sizeof(err));
            if (!m_meas) { why = std::string("ContentDetect: ") + (err[0] ? err : "not measured"); if (m_s.mode == PcsrMode::Auto) return false; }
        } else if (m_s.mode == PcsrMode::Auto) {
            why = "the bridge cannot measure without pushcore (an older pm_pushcore.dll)"; return false;
        }
        if (m_s.mode == PcsrMode::Auto && m_s.autoModel.empty()) { why = "no anime model fits this source"; return false; }
        // a pin: the model is fixed for the stream, the switch is not armed (it follows the measured class: Auto only)
        m_pin = m_s.mode == PcsrMode::Anime ? pmk::AnimeModelPlain(m_s.autoModel) : std::string();
        m_sw.Arm(m_pin.empty() ? m_s.autoModel : std::string());
        return true;
    }

    // the next film in the same output (VLC keeps that for a film of the same size and colours): what runs goes on for it, under a number of its own
    void Film()
    {
        m_s.cfg.film = NextFilm(); m_film = OfFilm(m_s.preset);
        if (!m_pc) { if (m_s.mode == PcsrMode::Auto && !m_cannot) m_sw.Arm(m_s.autoModel); return; }
        char err[300] = "";
        m_last.film = m_s.cfg.film;
        if (m_b.update(m_pc, &m_last, err, sizeof(err)) < 0) Log(false, std::string("the next film: ") + err);   // taken over: the next picture finds it out
    }

    // the window is on a screen of another size (model: Auto's pick for that one): what is known of the film stays, so one measured as drawn goes on with the anime upscaler, and pushcore opens
    // for that size with the next picture
    void Screen(uint32_t w, uint32_t h, const std::string& model)
    {
        Close();
        m_s.cfg.out_width = w; m_s.cfg.out_height = h; m_s.autoModel = model;
        if (m_s.mode == PcsrMode::Anime) m_pin = pmk::AnimeModelPlain(model); else if (!m_film.off && !m_cannot) m_sw.Arm(model);
    }

    // the output draws enlarged pictures now (its scaler enlarges), or it does not: whoever makes this film's pictures on this device reads it there
    void Ask(bool draws)
    {
        const int model = m_pin.empty() ? -1 : AnimeModelIndexOf(m_pin);
        draws = draws && (m_s.mode == PcsrMode::Auto || model >= 0);   // pushcore's Video Super Resolution for every picture is this part's own
        const pm_enlarged_wish w = { draws ? m_s.cfg.out_width : 0, draws ? m_s.cfg.out_height : 0, model, m_s.driverSr ? 1u : 0u, uint32_t(m_s.cfg.film), 0, reinterpret_cast<uintptr_t>(this) };
        if (!m_s.dev || (w.width == m_wish.width && w.height == m_wish.height && w.model == m_wish.model && w.film == m_wish.film)) return;
        m_wish = w;
        Wish(m_s.dev, w);
    }
    // the picture to draw, each time it is drawn: true: an enlarged one came on it, and Draw takes that
    bool Sent(ID3D11Texture2D* tex)
    {
        m_sent = EnlargedOf(tex);
        if (m_sent && m_pc) Close();
        return m_sent != nullptr;
    }

    // the user's settings as they are now: another upscaler picked there keeps the anime one away from Auto (the output's scaler enlarges); the anime upscaler for every picture is
    // the user's word in the player itself, and the nearer one
    void User(const pm::Settings& s) { m_other = m_s.mode == PcsrMode::Auto && s.upscaler != pm::Upscaler::Auto && s.upscaler != pm::Upscaler::Anime; }
    bool Other() const { return m_other; }

    // a new picture (not a repeat of the last one) on which none came; after it, Got() says whether pushcore's picture of it is ready.
    // false: pushcore does not keep up here (Anime mode without a pinned model: its Video Super Resolution): the caller
    // ends this for the stream. A pinned model never returns false (pinned values win: it keeps running over the budget). speed: the player's playing speed
    bool Feed(ID3D11Texture2D* tex, unsigned slice, int64_t pts100, bool disc, double nowS, double speed = 1)
    {
        const double t0 = Ms();
        m_got = false;
        if (!m_pc && m_b.busy && m_b.busy()) {   // the filter's graph makes this film's pictures: whether it enlarges them too is that one plan's
            if (!std::exchange(m_heldSaid, true)) Log(false, "PushMPC's filter has the core, for added pictures or grain removal: its graph brings the anime upscaler's pictures where Auto takes it; the driver's Super Resolution or NIS enlarges every other");
            m_rested = true;
            return Done(t0);
        }
        disc |= std::exchange(m_rested, false);   // nothing was measured here meanwhile
        // a discontinuity (a new file, a seek, a resume: VLC's picture dates are the system clock's, so a new stream does
        // not step back): the backoff starts over (at most one extra try per such event; a held core stays busy)
        if (disc && m_havePts) m_film.back.NewStream();
        m_film.late.Speed(speed, nowS);
        if (disc) m_film.late.Seek(nowS);   // a flush, a seek: the warm-up again, as at another speed
        m_havePts = true; m_lastPts = pts100;
        // Auto after a late film: the anime upscaler is armed again once the rule lets it (it never gives up for the stream)
        if (m_film.off && m_s.mode == PcsrMode::Auto && !m_film.late.StepBack(nowS).empty()) {
            m_film.off = false;
            m_sw.Arm(m_s.autoModel);
            Log(false, "Auto tries pushcore's anime upscaler again");
        }
        char err[300] = "";
        // the measured class
        int cls = 0; bool cg = false;
        if (m_meas) {
            if (m_b.measurePush(m_meas, tex, slice, pts100, disc ? 1 : 0, err, sizeof(err)) != 0) {
                Log(true, std::string("ContentDetect stopped (") + err + ")");
                m_b.close(m_meas); m_meas = nullptr;
                if (m_s.mode == PcsrMode::Auto) m_sw.Disarm();
            } else Class(m_meas, cls, cg);
        } else if (m_pc) Class(m_pc, cls, cg);
        // the model wanted now (the switch's rate limit), and whether pushcore runs at all
        const bool switching = m_sw.Update(cls, cg, nowS);
        const std::string target = !m_pin.empty() ? m_pin : switching ? m_sw.Next() : m_sw.Running();
        const bool wantCore = m_s.mode == PcsrMode::Anime || (!target.empty() && !m_film.off && !m_cannot && !m_other);
        if (!wantCore) {
            if (m_pc) { Close(); Log(false, std::string(m_other ? "another upscaler is picked in PushMPC's settings" : "the picture is not measured as drawn") + ": the scaler (driver Super Resolution / NIS) from here"); }
            if (switching) m_sw.Commit(nowS);
            return Done(t0);
        }
        if (m_pc && m_model != target) Update(target, cls, cg, switching, nowS);
        else if (!m_pc && m_film.back.MayTry(nowS)) Open(target, cls, cg, switching, nowS);
        else if (m_pc && switching) m_sw.Commit(nowS);
        if (!m_pc) return Done(t0);
        // the picture to pushcore, and its upscaled one back within about a frame (the bridge waits outside the lock)
        m_want = pts100; m_pending = false;
        // the wait is bounded from the push (an open before it is not: it happens once per switch or retry)
        const double tw = Ms(), deadline = tw + std::clamp(1.5 * m_s.frameMs, 12.0, 50.0);
        // pushcore busy: its finished pictures are fetched first (pm_pc_push_on). One it does not take in the time there is counts as late, as one that does not come back in it
        const auto push = [&] { return m_b.push(m_pc, tex, slice, pts100, disc ? 1 : 0, err, sizeof(err)); };
        const auto fetch = [&] { return m_b.pollTex(m_pc, 1, Dest, Doneb, this, err, sizeof(err)) < 0 || Ms() >= deadline ? -1 : 0; };
        std::pair turn{ push, fetch }; using Turn = decltype(turn);
        if (pm_pc_push_on([](void* u) { return static_cast<Turn*>(u)->first(); }, [](void* u) { return static_cast<Turn*>(u)->second(); }, &turn) < 0) { Lost("pushcore refused a picture", err, nowS); return Done(t0); }
        for (;;) {
            const double left = deadline - Ms();
            if (left <= 0) break;
            if (m_b.pollTex(m_pc, uint32_t(std::min(2.0, std::max(1.0, left))), Dest, Doneb, this, err, sizeof(err)) < 0) { Lost("pushcore failed", err, nowS); return Done(t0); }
            if (m_got) break;
        }
        for (int guard = 0; guard < 64; ++guard)
            if (m_b.pollTex(m_pc, 0, Dest, Doneb, this, err, sizeof(err)) <= 0) break;
        m_pending = false;
        const double wms = Ms() - tw;
        m_stats.waits++; m_stats.waitMsSum += wms; m_stats.waitMsMax = std::max(m_stats.waitMsMax, wms);
        // late pictures: the scaler draws them; a film that stays late gives the model up (one picture out per picture: no count to give)
        m_film.late.Came(m_got, nowS, pts100);
        if (m_film.late.Look(nowS, 1, [](std::string_view type, int) { return type == pm::step::kAnimeStep; }) == pm::step::PlayingFilm::Gives::Step) {
            const std::string said = "the pictures from pushcore came too late: " + m_film.late.Counts();
            if (!m_pin.empty()) {
                // pinned values win: the pinned model keeps running (no close, no drop to the scaler); logged once per film
                if (!std::exchange(m_film.pinLateSaid, true)) {
                    Log(true, said + "; the pinned anime upscaler " + m_pin + " is over the budget here and keeps running "
                              "(your setting; the late pictures are drawn by the scaler)");
                }
                m_film.late.Refused(nowS);
                return Done(t0);
            }
            Close();
            if (m_s.mode == PcsrMode::Anime) { Log(true, said); Done(t0); return false; }
            m_sw.Disarm(); m_film.off = true; m_film.late.StepGiven(nowS);   // Auto: the scaler draws until the rule lets the model back; closed, nothing here can be timed, so that is at the film's next break
            Log(true, said + "; the scaler draws from here, Auto tries the anime upscaler again after a seek or a pause");
        }
        return Done(t0);
    }

    // the picture that was fed last is drawn once more (a pause): pushcore's, where it was not ready in its time
    void Fetch()
    {
        char err[300] = "";
        for (int guard = 0; m_pc && !Got() && guard < 64; ++guard) if (m_b.pollTex(m_pc, 0, Dest, Doneb, this, err, sizeof(err)) <= 0) break;
        m_pending = false;
    }

    // under the player's context lock, after Feed for the same picture: pushcore's picture into place of target
    bool Draw(ID3D11DeviceContext* ctx, ID3D11Texture2D* target, unsigned x, unsigned y, unsigned w, unsigned h)
    {
        if (!Got()) return false;
        std::string why;
        EnlargedLook p = { m_srvY.Get(), m_srvUV.Get(), m_ow, m_oh, m_s.tenBit ? 10 : 8, 0, 0 };
        pm::YuvColour as = pm::HandedOut(m_s.cfg.matrix, m_s.cfg.range, false);
        if (m_sent) { m_sent->Look(&p); as.matrix = p.matrix; as.range = p.range; }
        if (!m_draw.Draw(ctx, p.y, p.uv, p.bits > 8, as, target, x, y, w, h, why, m_s.targetRange)) {
            if (!m_drawWarned) { m_drawWarned = true; Log(true, "pushcore's picture cannot be drawn (" + why + "): the scaler draws"); }
            return false;
        }
        return true;
    }

    bool Got() const { return m_sent || (m_pc && m_got); }
    bool Running() const { return m_pc != nullptr; }
    const std::string& Model() const { return m_model; }
    const ShareBackoff& Backoff() const { return m_film.back; }
    const Stats& Stat() const { return m_stats; }
    unsigned OutW() const { return m_ow; }
    unsigned OutH() const { return m_oh; }
    ID3D11Texture2D* Picture() const { return m_dst.Get(); }
    bool MeasuresAlone() const { return m_meas != nullptr; }

private:
    static int NextFilm() { static std::atomic<int> films{ 0 }; return ++films; }
    void Log(bool warn, const std::string& s) { if (m_log) m_log(warn, s); }
    static double Ms()
    {
        LARGE_INTEGER f, c;
        QueryPerformanceFrequency(&f); QueryPerformanceCounter(&c);
        return double(c.QuadPart) * 1000.0 / double(f.QuadPart);
    }
    bool Done(double t0)
    {
        const double ms = Ms() - t0;
        m_stats.feeds++; m_stats.feedMsSum += ms; m_stats.feedMsMax = std::max(m_stats.feedMsMax, ms);
        return true;
    }
    void Class(pm_pc* pc, int& cls, bool& cg)
    {
        pm_pc_info i = {};
        i.struct_size = sizeof(i);
        if (m_b.output(pc, &i) == 0) { cls = i.measured_class; cg = i.measured_cg != 0; }
    }
    void Close()
    {
        if (m_pc) m_b.close(m_pc);
        m_pc = nullptr; m_got = m_pending = false; m_model.clear();
    }
    // the instance failed (taken over, refused): closed; tried again after the backoff (never given up for the stream)
    void Lost(const char* what, const char* err, double nowS)
    {
        Close();
        m_film.back.Lost(nowS);
        m_stats.lost++;
        char d[32]; snprintf(d, sizeof(d), "%.0f", m_film.back.Delay());
        Log(false, std::string(what) + " (" + (err && *err ? err : "no reason") + "): the scaler draws; pushcore again in " + d + " s");
    }
    bool CheckModel(const std::string& target)
    {
        pm_pc_info i = {};
        i.struct_size = sizeof(i);
        if (m_b.output(m_pc, &i) != 0) return false;
        return i.anime_model == AnimeModelIndexOf(target);
    }
    void Open(const std::string& target, int cls, bool cg, bool switching, double nowS)
    {
        pm_pc_cfg c = m_s.cfg;
        const int model = AnimeModelIndexOf(target);
        c.anime_model = model >= 0 ? model : PM_PC_ANIME_NONE;
        c.content_class = cls; c.content_cg = cg ? 1 : 0;
        c.measure = m_meas ? 0 : 1;    // without the measuring instance, pushcore's own (an older bridge, anime mode)
        char err[300] = "";
        int k = 1;
        const double t0 = Ms();
        m_pc = m_b.open(&c, m_s.dev, m_s.mutex, &k, err, sizeof(err)); m_last = c;
        const double ms = Ms() - t0;
        m_stats.openMsMax = std::max(m_stats.openMsMax, ms);
        pm_pc_info info{};
        info.struct_size = sizeof(info);
        std::string why;
        if (!m_pc) why = err[0] ? err : "pushcore refused the stream";
        else if (m_b.output(m_pc, &info) != 0) why = "pushcore does not say what runs";
        else if (k != 1 || !info.sr || (info.width & 1) || (info.height & 1) || info.width < 16 || info.height < 16) why = "pushcore does not run its upscaler at x1 here";
        else if (!Target(info.width, info.height, why)) {}
        if (!why.empty()) {
            m_stats.openFails++;
            if (m_pc) { m_b.close(m_pc); m_pc = nullptr; }
            m_film.back.Lost(nowS);
            Log(false, "pushcore not opened (" + why + "): the scaler draws; tried again later");
            return;
        }
        m_stats.opens++; m_heldSaid = false;
        m_film.late.NewGraph(pm::step::LateFilm::kWarmUp, false);
        if (model >= 0 && info.anime_model != model) {
            // the GPU cannot run that model: no anime upscaler this stream
            m_sw.Disarm();
            if (m_s.mode == PcsrMode::Auto) { Close(); m_cannot = true; Log(true, "pushcore cannot run the anime upscaler " + target + " on this GPU: the scaler"); return; }
            m_pin.clear();               // the pin cannot run here: Video Super Resolution (not asked again every picture)
            m_model.clear();
            Log(true, "pushcore cannot run the anime upscaler " + target + " on this GPU: its Video Super Resolution");
        } else {
            m_model = target;
            if (switching) m_sw.Commit(nowS);
        }
        char d[64]; snprintf(d, sizeof(d), "%ux%u, %.0f ms", m_ow, m_oh, ms);
        Log(false, std::string("pushcore's upscaler: ") + (m_model.empty() ? "Video Super Resolution" : m_model) + " (" + d + "); " + (m_b.describe ? m_b.describe(m_pc) : ""));
    }
    void Update(const std::string& target, int cls, bool cg, bool switching, double nowS)
    {
        pm_pc_cfg c = m_s.cfg;
        const int model = AnimeModelIndexOf(target);
        c.anime_model = model >= 0 ? model : PM_PC_ANIME_NONE;
        c.content_class = cls; c.content_cg = cg ? 1 : 0;
        char err[300] = "";
        const int r = m_b.update(m_pc, &c, err, sizeof(err)); if (r >= 0) m_last = c;
        if (r < 0) { Lost("pushcore's model not switched", err, nowS); return; }   // taken over, or the reload failed
        m_stats.updates++;
        if (r == 0) m_film.late.NewGraph(pm::step::LateFilm::kWarmUp, false);     // reloaded: the pictures in flight were dropped
        if (!CheckModel(target)) {
            m_sw.Disarm();
            Log(true, "pushcore cannot run the anime upscaler " + target + " on this GPU");
            if (m_s.mode == PcsrMode::Auto) { Close(); m_cannot = true; }
            else m_pin.clear();
            return;
        }
        m_model = target;
        if (switching) m_sw.Commit(nowS);
        Log(false, std::string("pushcore's upscaler: ") + (target.empty() ? "Video Super Resolution" : target) + " (measured class " + std::to_string(cls) + (cg ? ", CG" : "") + ")");
    }
    // the picture pushcore hands out (NV12 / P010 at its output size)
    bool Target(unsigned w, unsigned h, std::string& why)
    {
        if (m_dst && m_ow == w && m_oh == h) return true;
        m_dst.Reset(); m_srvY.Reset(); m_srvUV.Reset();
        D3D11_TEXTURE2D_DESC t = {};
        t.Width = w; t.Height = h; t.MipLevels = 1; t.ArraySize = 1;
        t.Format = m_s.tenBit ? DXGI_FORMAT_P010 : DXGI_FORMAT_NV12;
        t.SampleDesc.Count = 1; t.Usage = D3D11_USAGE_DEFAULT; t.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        D3D11_SHADER_RESOURCE_VIEW_DESC v = {};
        v.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D; v.Texture2D.MipLevels = 1;
        HRESULT hr = m_s.dev->CreateTexture2D(&t, nullptr, &m_dst);
        v.Format = m_s.tenBit ? DXGI_FORMAT_R16_UNORM : DXGI_FORMAT_R8_UNORM;
        if (SUCCEEDED(hr)) hr = m_s.dev->CreateShaderResourceView(m_dst.Get(), &v, &m_srvY);
        v.Format = m_s.tenBit ? DXGI_FORMAT_R16G16_UNORM : DXGI_FORMAT_R8G8_UNORM;
        if (SUCCEEDED(hr)) hr = m_s.dev->CreateShaderResourceView(m_dst.Get(), &v, &m_srvUV);
        if (FAILED(hr)) { why = std::string("cannot create the ") + (m_s.tenBit ? "P010" : "NV12") + " picture for pushcore's output"; m_dst.Reset(); return false; }
        m_ow = w; m_oh = h;
        m_tex.texture = m_dst.Get(); m_tex.slice = 0;
        return true;
    }
    static const pm_pc_tex* Dest(void* user, int64_t pts100)
    {
        auto* p = static_cast<PcsrCore*>(user);
        if (pts100 != p->m_want || p->m_got) return nullptr;   // an older picture (late, or before a seek): not wanted
        p->m_pending = true;
        return &p->m_tex;
    }
    static void Doneb(void* user, int64_t pts100)
    {
        auto* p = static_cast<PcsrCore*>(user);
        if (p->m_pending && pts100 == p->m_want) p->m_got = true;
        p->m_pending = false;
    }

    BridgeFns m_b;
    Setup m_s;
    LogFn m_log;
    PcsrDraw m_draw;
    pm_pc* m_pc = nullptr;             // pushcore's upscaler (only while it is wanted and the core was free)
    pm_pc* m_meas = nullptr;           // ContentDetect alone (pm_pc_measure_open)
    pm_enlarged_wish m_wish{};         // as it lies on the device
    Microsoft::WRL::ComPtr<Enlarged> m_sent;   // came on the picture that is shown
    bool m_rested = false;             // the filter had the core: no picture was measured here
    pm_pc_cfg m_last{};                // what m_pc was told last
    std::string m_model;               // the anime model m_pc runs ("" = its Video Super Resolution)
    pmk::AnimeAutoSwitch m_sw;
    Stats m_stats;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> m_dst;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> m_srvY, m_srvUV;
    pm_pc_tex m_tex{};
    unsigned m_ow = 0, m_oh = 0;
    int64_t m_want = INT64_MIN, m_lastPts = 0;
    bool m_havePts = false, m_pending = false, m_got = false, m_drawWarned = false;
    bool m_heldSaid = false;           // who holds the core was logged (once, until it is had again)
    bool m_other = false;              // the user picked another upscaler (User)
    bool m_cannot = false;             // Auto: its model cannot run on this card
    std::string m_pin;                 // Anime mode: the pinned model for every picture ("" = Video Super Resolution)
    // what the film that plays has done to all this; the next one begins with a new one
    struct OfFilm {
        pm::step::PlayingFilm late;    // pushcore late for a while -> Auto's scaler, the model again later; the user's preset
        ShareBackoff back;
        bool off = false;              // Auto: late, so without pushcore until late's StepBack
        bool pinLateSaid = false;      // the pinned model is over the budget and keeps running: said
        OfFilm() = default;
        explicit OfFilm(const std::string& preset) { late.Open("", preset, 0); }
    } m_film;
};

} // namespace pmpc

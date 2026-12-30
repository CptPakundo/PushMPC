// SPDX-License-Identifier: GPL-3.0-or-later
// PushMPC: pushcore's upscaler as the output upscaler of the Direct3D 11 video output fork (see pm_pcsr_d3d11.h). The
// decisions are in pm_pcsr_core.h (VLC-free); this is VLC's side: the checks, the options, the log.
#include <vlc_common.h>
#include <vlc_configuration.h>
#include <vlc_modules.h>
#include <vlc_variables.h>
#include "pm_pcsr_d3d11.h"
#undef min                      // windows.h's (the build force-includes winsock2.h): std::min / std::max below
#undef max
#include <new>
#include <wrl/client.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include "../../../../../src/vlc_owned.h"
#include "pm_bridge_d3d11.h"    // the bridge, loaded once; its output upscaler's logic (pm_pcsr_core.h: sharing, Auto's switch, draw)
#include "../../../../../../../logic/auto/anime_sr.h"   // the anime models and Auto's pick (PickAnimeSr)
#include "../../../../../../../logic/auto/learned_costs.h"   // what this PC measured of them
#include "../../../../../../../platform/gpu/adapter.h"
#include "../../../../../../../platform/store/cost_file.h"
#include "pm_hdr_d3d11.h"        // the film's watch: the user's upscaler, also as it changes in the film
#include "../../../../../../../platform/store/system_store.h"   // StoredSettings: the user's Auto preset, whose ranks the pick reads
#include "../../../../../../../engine/include/pushmpc/pm_data_root.h"   // pm::MlRuntimeDirA

using Microsoft::WRL::ComPtr;
using pmv::B;

namespace {

// ---------------------------------------------------------------------------------------------------- the checks
// An OLDER bridge only (no pm_pc_busy / pm_pc_decide): one pushcore per process, the last open takes it, and that filter
// opened pushcore even at x1; so the output runs pushcore only when PushMPC's frame generation filter cannot hold it
// (absent, or on a portable engine). With the current bridge the output and the filter share it (pm_pcsr_core.h).
bool FilterMayHoldPushcore(vlc_object_t *o, std::string &why)
{
    char *chain = VlcText(o, "video-filter");
    bool listed = false;
    if (chain) {
        const std::string s = chain;
        free(chain);
        for (size_t at = 0; at <= s.size();) {
            const size_t end = std::min(s.find(':', at), s.size());
            std::string t = s.substr(at, end - at);
            t = t.substr(0, t.find('{'));   // "name{options}"
            if (t == "pushmpc" || t == "pushmpc_out" || (t == "postproc" && module_exists("pushmpc")))
                listed = true;
            at = end + 1;
        }
    }
    if (!listed) return false;
    const int64_t engine = config_GetType("pushmpc-engine") ? var_InheritInteger(o, "pushmpc-engine") : 0;
    if (engine == 1 || engine == 3) return false;
    why = "PushMPC's frame generation filter is in VLC's chain and opens pushcore (one pushcore per player; with the "
          "filter's portable engine pushcore is the output's)";
    return true;
}

// pmml's runtime with the anime models: pm::MlRuntimeFolder's one order (as the Kodi add-on looks for it)
bool PmmlRuntime() { return !pm::MlRuntimeDirA(pm::AnimeSrMarks()).empty(); }

std::string Narrow(const wchar_t *s) { std::string r; for (; s && *s; ++s) r += char(*s); return r; }

} // namespace

struct pm_pcsr {
    pmpc::PcsrCore core;
    bool Other(const pm_watch *user) { core.User(PM_WatchSettings(user)); return core.Other(); }   // the user picked another upscaler; Upscaling: Off is the output's (PushUpscaleMode): then this is not made
    bool haveLast = false, again = false;   // again: the last picture is wanted once more, at another size
    mtime_t lastDate = 0;
};

pm_pcsr *PM_PcsrCreate(vlc_object_t *o, d3d11_device_t *d, const video_format_t *src, vlc_fourcc_t chroma,
                       unsigned dispW, unsigned dispH, HWND window, int mode, int driverSr, bool fullRange, pm_pcsr *running)
{
    std::string why;
    const bool anime = mode == PM_PCSR_ANIME;
    const unsigned w = src->i_visible_width, h = src->i_visible_height;
    const bool tenBit = chroma == VLC_CODEC_D3D11_OPAQUE_10B;
    const bool hdr = src->transfer == TRANSFER_FUNC_SMPTE_ST2084 || src->transfer == TRANSFER_FUNC_HLG;
    // the source: the decoder's own textures, HD / UHD matrices (the bridge's YUV output uses BT.709 / BT.2020)
    const pm_pc_cfg stream = pmv::StreamCfg(o, src, tenBit ? 10 : 8);
    const int matrix = stream.matrix;
    unsigned sw = dispW, sh = dispH;
    pmv::ScreenOf(window, sw, sh);
    double dar = h ? double(w) / h : 1.0;
    if (src->i_sar_num && src->i_sar_den) dar *= double(src->i_sar_num) / src->i_sar_den;
    // the output: the screen, the source's shape kept (the Kodi add-on's PlanWindowsAnime)
    unsigned ow = sw, oh = unsigned(std::lround(sw / dar));
    if (oh > sh) { oh = sh; ow = unsigned(std::lround(sh * dar)); }
    ow &= ~1u; oh &= ~1u;
    const double fps = src->i_frame_rate && src->i_frame_rate_base ? double(src->i_frame_rate) / src->i_frame_rate_base : 23.976;
    pm::AnimeSrPick pick; std::string preset;
    if (!is_d3d11_opaque(chroma)) why = "software-decoded pictures (the upscaler reads the decoder's textures)";
    else if (w < 16 || h < 16 || (w & 1) || (h & 1) || src->i_x_offset || src->i_y_offset) why = "a cropped or odd-sized picture";
    else if (matrix != 1 && matrix != 9) why = "an SD (BT.601) source: pushcore's bridge takes HD and UHD sources";
    else if (h > 1080) why = "the source is taller than 1080 lines";
    else if (!anime && !(why = pmpc::PcsrAutoRefusal(driverSr != 0, src->transfer == TRANSFER_FUNC_SMPTE_ST2084 ? 16 : hdr ? 18 : 1, h)).empty()) {}
    else if (ow <= w * 11 / 10 && oh <= h * 11 / 10) why = "the screen is not larger than the video";
    else if (!PmmlRuntime()) why = "the anime models are not installed (pmml)";
    else {
        // anime (pinned) with no model inside the share: the lightest one, over the budget (pinned values win)
        preset = pm::store::StoredSettings(pm::kRoutePcBridgeSr).preset;
        pm::GpuAdapter on; pm::AdapterOfDevice(d->d3ddevice, on);   // what this card took for the models, and its first estimates beside that
        pm::Costs c(pm::FirstCostsOf(on.name, on.family)); pm::learned::Load(pm::cost_file::Load(), { pm::learned::CardOf(on.name), pm::DriverText(on.driver) }, c);
        pick = pm::PickAnimeSrOrLightest(pm::policy::OrderOf(preset).policy, w, h, std::max(sw, w), std::max(sh, h), fps, false, c.card, c.animeSrLearned, -1, anime);
        if (pick.model < 0 && !anime) why = "no anime model fits this source in time";
    }
    if (why.empty()) pmv::LoadBridge(why);
    // an older bridge cannot share pushcore with the filter: the older rule (the filter absent or on a portable engine)
    if (why.empty() && !B.fns.Sharing()) FilterMayHoldPushcore(o, why);
    if (!why.empty()) {
        if (anime) msg_Warn(o, "PushMPC anime upscaler not used (%s)", why.c_str());
        else msg_Info(o, "PushMPC anime upscaler not used (%s)", why.c_str());
        delete running;
        return nullptr;
    }
    const std::string model = pick.model >= 0 ? pmk::AnimeModelPlain(Narrow(pm::AnimeSrModel(pick.model).id)) : std::string();
    if (running) {
        running->core.Screen(ow, oh, model); running->again = true;
        msg_Info(o, "PushMPC anime upscaler: the window is on another screen (%ux%u): to %ux%u from here", sw, sh, ow, oh);
        return running;
    }

    auto *p = new (std::nothrow) pm_pcsr();
    if (!p) return nullptr;
    pmpc::PcsrCore::Setup s;
    s.dev = d->d3ddevice;
    s.mutex = d->context_mutex != INVALID_HANDLE_VALUE ? d->context_mutex : nullptr;
    s.mode = anime ? pmpc::PcsrMode::Anime : pmpc::PcsrMode::Auto;
    s.autoModel = model;
    s.frameMs = 1000.0 / std::max(1.0, fps);
    s.tenBit = tenBit;
    s.targetRange = fullRange ? pm::YuvColour::kFull : pm::YuvColour::kLimited;
    s.preset = preset; s.driverSr = driverSr != 0;
    s.cfg = stream;
    s.cfg.sr = 1; s.cfg.out_width = ow; s.cfg.out_height = oh;
    vlc_object_t *lo = o;   // the output outlives this (destroyed with its scaler)
    auto log = [lo](bool warn, const std::string &line) {
        if (warn) msg_Warn(lo, "PushMPC anime upscaler: %s", line.c_str());
        else msg_Info(lo, "PushMPC anime upscaler: %s", line.c_str());
    };
    if (!p->core.Init(B.fns, s, log, why)) {
        if (anime) msg_Warn(o, "PushMPC anime upscaler not used (%s)", why.c_str());
        else msg_Info(o, "PushMPC anime upscaler not used (%s)", why.c_str());
        delete p;
        return nullptr;
    }
    if (anime)
        msg_Info(o, "PushMPC anime upscaler: pushcore's upscaler to %ux%u (screen %ux%u) for every picture from the first "
                 "one, on any content (your setting): %s; a picture that comes too late is the scaler's",
                 ow, oh, sw, sh, s.autoModel.empty() ? "Video Super Resolution (no anime model)"
                                                     : ("the anime upscaler " + s.autoModel + " (" + Narrow(pick.note.c_str()) + ")").c_str());
    else
        msg_Info(o, "PushMPC anime upscaler: Auto: the scaler for every picture; pushcore's anime upscaler %s to %ux%u "
                 "(screen %ux%u) while the picture is measured as drawn animation", s.autoModel.c_str(), ow, oh, sw, sh);
    return p;
}

void PM_PcsrDestroy(pm_pcsr *p)
{
    delete p;
}

void PM_PcsrAsk(pm_pcsr *p, bool draws) { p->core.Ask(draws); }
void PM_PcsrFilm(pm_pcsr *p) { p->core.Film(); }

int PM_PcsrFeed(vlc_object_t *o, pm_pcsr *p, d3d11_device_t *d, picture_sys_t *sys, mtime_t date, const pm_watch *user)
{
    // pictures of another device (VLC's shared-texture path) or without a texture: the scaler
    if (!sys || !sys->texture[KNOWN_DXGI_INDEX] || sys->context != d->d3dcontext) { p->core.Sent(nullptr); return VLC_SUCCESS; }
    if (p->core.Sent(sys->texture[KNOWN_DXGI_INDEX])) return VLC_SUCCESS;   // it came enlarged, from the filter's graph: that one is drawn
    if (p->haveLast && date == p->lastDate && !p->again) { p->core.Fetch(); return VLC_SUCCESS; }   // the same picture drawn again: pushcore's is kept
    const bool disc = !p->haveLast || date < p->lastDate || date - p->lastDate > CLOCK_FREQ / 2;
    const bool was = p->core.Other(), other = p->Other(user);
    if (other && !was) msg_Info(o, "PushMPC anime upscaler: another upscaler is picked in PushMPC's settings: it waits until that changes");
    if (other && !p->core.Running()) return VLC_SUCCESS;   // nothing is opened for it; one that runs is stopped by Feed
    p->haveLast = true; p->lastDate = date; p->again = false;
    if (!p->core.Feed(sys->texture[KNOWN_DXGI_INDEX], sys->slice_index, int64_t(date) * 10, disc, double(mdate()) / CLOCK_FREQ, var_InheritFloat(o, "rate"))) {
        const pmpc::PcsrCore::Stats &st = p->core.Stat();
        msg_Warn(o, "PushMPC anime upscaler: pushcore does not keep up here: NIS from here on (%d pictures, %.1f ms each on "
                 "average)", st.feeds, st.feeds ? st.feedMsSum / st.feeds : 0.0);
        return VLC_EGENERIC;
    }
    return VLC_SUCCESS;
}

int PM_PcsrDraw(vlc_object_t *o, pm_pcsr *p, d3d11_device_t *d, ID3D11Texture2D *target, const vout_display_place_t *place)
{
    (void)o;
    if (!place || place->x < 0 || place->y < 0 || !place->width || !place->height) return VLC_EGENERIC;
    return p->core.Draw(d->d3dcontext, target, unsigned(place->x), unsigned(place->y), place->width, place->height)
           ? VLC_SUCCESS : VLC_EGENERIC;
}

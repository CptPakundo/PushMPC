/*
 * PushMPC for VLC 3.0.x: frame generation in VLC's video output.
 *
 * Where it sits: VLC 3.0.x builds two filter chains in the video output.
 * Only the STATIC chain may output more pictures than it receives (extra pictures are linked through
 * picture->p_next and drained one per display), and VLC puts a filter there only by name: "postproc" (every 3.0.x),
 * "amf_frc" (3.0.22+) and the deinterlacer (src/video_output/video_output.c, ThreadChangeFilters). So the filter is a
 * submodule named "postproc" with a score above VLC's own postproc module (0): with video-filter=postproc in vlcrc (the
 * installer writes it; in the GUI: Tools > Effects and Filters > Video Effects > Advanced > "Post processing", or the
 * "postproc" box under Preferences > All > Video > Filters) VLC loads PushMPC there.
 *
 * What it does per source frame pair (prev, cur): the real frame prev at its own time, then k - 1 generated frames at
 * prev + j/k of the interval, from the engine behind pm_engine.h (PushFPS's portable core: motion both ways,
 * motion-compensated interpolation, PushFPS's scene-cut rule; a cut pair repeats the nearer real frame). One source
 * frame of latency, as every interpolator, and one more while film grain is taken out (grain.c). A seek or a timestamp gap restarts the pair.
 *
 * Output size cannot change here: VLC converts a static filter's output back to the source size (es_format_IsSimilar
 * -> filter_chain_AppendConverter), so upscaling is the display's job (Windows: d3d11-upscale-mode=super, i.e. RTX /
 * Intel Video Super Resolution in VLC's own Direct3D 11 output; the installer sets it). In VLC 3.0.24:
 * src/video_output/video_output.c:789 takes the target format from the decoder's (fmt_target), :820-824 appends a
 * converter back to it whenever the chains' output is not similar, and src/misc/es_format.c:400-404 (video_format_IsSimilar)
 * counts any other width / height as not similar; for hardware pictures (DX11) no converter scales them, so VLC would
 * remove every filter ("Failed to compensate for the format changes"). So this filter hands on pictures of the film's size alone. Where
 * PushMPC's own output shows the film, pushcore's graph enlarges it too (Auto's anime upscaler): the bridge hangs each enlarged picture on
 * the texture of the ordinary one, past the chain (../pushcore_bridge/pm_enlarged.h); here only the ring says that its textures take one.
 *
 * The measured content (ContentDetect) on the pushcore route: zero copy, the bridge measures VLC's textures on the GPU
 * (pm_pushcore.h, measure); else the content library on the CPU planes. A class change makes Auto decide again
 * (pm_pc_update, warm, at most once per 10 s): at the same multiplier it picks its frame generation method for drawn
 * pictures (PushMpcAuto.h: DLSS-G after PushFlow on animation). Once the picture is measured as drawn (DrawnPolicy
 * holdRepair: hand-drawn and drawn CG) the same update turns on pushcore's held-frame re-timing (and with it the
 * animation mode, the line-art and sign holds and the anime deband preset), at most once per 30 s, and the filter
 * switches to its lag mode (PcLagFilter): every picture, the real ones too, then comes from pushcore (real_out), up to
 * PM_PC_LATE_MOST source frames after its source frame was pushed (pushcore queues up to 12, PushCoreGpu.cpp kMaxQueued).
 * The decoded picture is not kept for that: the bridge copies it at the push, so no decoder surface is held (VP9's
 * pool is 6 surfaces, modules/codec/avcodec/directx_va.c:335,359-360); a copy of it in an output picture stands in
 * for any picture pushcore did not deliver. That the pictures still come out in time rests on VLC's vout: when the
 * static chain returns nothing it pops the next decoded picture at once (video_output.c ThreadDisplayPreparePicture,
 * :857-897), and the decoder runs up to file-caching (1000 ms by default) ahead of the display, so a lag of a dozen
 * source frames (500 ms at 24 fps) is read ahead; only the pictures popped are checked for lateness (:864-879).
 * Lag mode needs output pictures beyond VLC's pool of 4: the zero-copy ring (grown when it starts) or heap pictures
 * (pushmpc_out in the chain); without either, held frames stay off.
 *
 * Pictures: the vout's private pool holds 4 pictures, which caps a static filter at x4 (3 new + the source picture
 * itself). Heap pictures sent straight to a direct-rendering display crash some of them (VLC's OpenGL output with
 * persistent buffers, CI run-display.sh). VLC's own answer is in VoutVideoFilterStaticNewPicture: once the interactive
 * chain is not empty, static filters get heap pictures and the last interactive filter hands the display a pool
 * picture. So the plugin has a second, tiny filter "pushmpc_out" for the interactive chain: it copies each generated
 * picture into a display-pool picture (one memcpy) and passes everything else through. The installer writes
 * video-filter=postproc:pushmpc_out; without pushmpc_out the multiplier is capped at x4. The status text over the film is a
 * third part, the sub source "pushmpc_status" (sub_status.c): the installer writes it into sub-source.
 *
 * Hardware-decoded video on Linux (VA-API, VDPAU): the filter keeps the hardware format on both sides, so VLC never
 * has to convert back after the static chain (it cannot, for a filter that adds pictures). Real frames pass untouched;
 * the engine reads a download of each source surface, and generated frames are uploaded into PushMPC's own surface
 * pool on the decoder's device (pm_hw.c, with a round-trip check of the driver first; pass-through if it fails).
 *
 * Licence: GPL-3.0-or-later.
 */
#include "adapter.h"

#define HW_POOL (PM_K_MAX - 1 + PM_POOL_FRAMES)   /* surfaces: the generated frames of one source frame in flight, and a few */
#define ENGINE_GPU_OPTION 3      /* engine_values */

#ifndef PUSHMPC_VLC_VERSION
# define PUSHMPC_VLC_VERSION "0.6.0-dev"
#endif

/* Debian/Ubuntu's VLC 3.0.20+ (time64 transition build) looks up vlc_entry__3_0_0ft64; upstream, Flatpak, Windows and
 * macOS look up vlc_entry__3_0_0f. Same ABI on 64-bit targets: export both (the build passes the missing name). */
#ifdef PM_ALT_ENTRY
# define PM_STR2(x) #x
# define PM_STR(x) PM_STR2(x)
__asm__(".globl " PM_STR(PM_ALT_ENTRY) "\n\t.set " PM_STR(PM_ALT_ENTRY) ", vlc_entry__" PM_STR(MODULE_SYMBOL) "\n");
#endif

static int  Open(vlc_object_t *);
static void Close(vlc_object_t *);

/* the filter callbacks, for the Snap bootstrap */
int pm_filter_open(vlc_object_t *o) { return Open(o); }
void pm_filter_close(vlc_object_t *o) { Close(o); }
int pm_out_open(vlc_object_t *o) { return OpenOut(o); }
void pm_out_close(vlc_object_t *o) { CloseOut(o); }

static const int smoother_values[] = { PM_SMOOTHER_AUTO, PM_SMOOTHER_OFF, 2, 3, 4, 5, 6, 8, 10, 12, 16 };
static const char *const smoother_texts[] = { "Auto (display refresh, CPU budget)", "Off", "x2", "x3", "x4", "x5", "x6", "x8", "x10", "x12", "x16" };
static const int quality_values[] = { 0, 1 };
static const char *const quality_texts[] = { "Fast", "Balanced" };
static const int engine_values[] = { 0, 1, 2, 3 };
static const char *const engine_texts[] = { "Auto", "Portable on the CPU", "pushcore (Windows)", "Portable on the GPU (Vulkan)" };
static const int alloc_values[] = { 0, 1, 2 };
static const char *const alloc_texts[] = { "Auto (VLC's allocator)", "Pool only (at most x4)", "Heap (unsafe with some displays)" };
static const int hw_values[] = { 0, 1 };
static const char *const hw_texts[] = { "Auto (keep the hardware format)", "Convert (VLC's converter)" };
static const char *const hud_values[] = { "auto", "on", "off" };
static const char *const hud_texts[] = { "Auto", "On", "Off" };

vlc_module_begin()
    set_shortname("PushMPC")
    set_description("PushMPC frame generation (smoother motion in VLC)")
    set_category(CAT_VIDEO)
    set_subcategory(SUBCAT_VIDEO_VFILTER)
    add_integer(CFG "smoother", PM_SMOOTHER_AUTO, "Frame generation",
                "Auto picks the multiplier from the display refresh rate and what this computer can generate in time; "
                "Off passes frames through; x2..x16 force a multiplier.", false)
        change_integer_list(smoother_values, smoother_texts)
        change_safe()
    add_integer(CFG "quality", 1, "Motion search quality", "Fast searches on a quarter-size picture, Balanced on a "
                "half-size picture (PushFPS's own levels).", true)
        change_integer_list(quality_values, quality_texts)
        change_safe()
    add_float(CFG "display-hz", 0.0, "Display refresh rate (Hz)", "0 = detect (the primary display)", true)
        change_safe()
    add_integer_with_range(CFG "threads", 0, 0, 64, "Engine threads", "0 = all hardware threads (at most 16)", true)
    add_integer(CFG "engine", 0, "Engine", "Auto: pushcore on Windows when PushMPC's core is installed (NVIDIA VFG, "
                "DLSS-G, PushFlow, FSR FG, AMD FRC, with the scene-cut guard; HD and UHD sources), else the portable "
                "engine on the GPU (Vulkan; MoltenVK on macOS), else on the CPU.", true)
        change_integer_list(engine_values, engine_texts)
    add_bool(CFG "warp", false, "pushcore on WARP (tests)", NULL, true)
        change_private()
    add_bool(CFG "worker", true, "Generate on a worker thread", "Frames are made off VLC's video thread and each one "
             "has until its display time (needs pushmpc_out after postproc).", true)
    add_bool(CFG "hold-repair", true, "Held-drawing repair (animation)", "A part held between two of its drawings while the rest moves is laid in at its in-between position", false)
    add_bool(CFG "dedup", true, "Held frames (animation)", "Animation drawn on twos, threes or fours: a repeated frame "
             "waits for the next drawing, and the generated frames move evenly over the whole held span (portable "
             "engines).", true)
    add_string(CFG "hud-lock", "auto", "Steady logos and on-screen graphics", "HUD Lock: still overlays (channel logos, "
               "scoreboards, tickers) are taken from the real frame in every generated frame, so they do not wobble. Auto "
               "does it while such an overlay is found over a moving picture.", false)
        change_string_list(hud_values, hud_texts)
    add_bool(CFG "content", true, "Measure what the picture is", "Drawn animation or not (rendered 3D CG or hand-drawn), "
             "measured per shot from the decoded frames by PushMPC's content library next to the module, with PushMPC's "
             "image model when it is installed (else the hand-built cues); shown in VLC's log. Off: not measured.", true)
    add_bool(CFG "deinterlace", true, "Deinterlace interlaced video", "Video measured interlaced (field combing in the picture, "
             "never the flags) is deinterlaced here at double rate (YADIF, one picture per field) before frames are generated; "
             "VLC's own deinterlacer runs after PushMPC. Off: such video passes through unchanged.", false)
    add_bool(CFG "deinterlace-hw", false, "Deinterlace on the hardware copy path (not verified yet)", "VA-API / VDPAU decoding "
             "without zero copy: deinterlace the surface on the CPU and upload it back. Off (the default): interlaced video "
             "passes through there unchanged until this path has run on a real VA-API GPU.", true)
    add_integer(CFG "alloc", 0, "Output pictures", "Where generated pictures come from (diagnostics)", true)
        change_integer_list(alloc_values, alloc_texts)
    add_bool(CFG "zerocopy", true, "Zero copy with hardware decoding", "Windows, pushcore: Direct3D 11 pictures; macOS, Apple's interpolation: VideoToolbox pictures. Hardware-decoded "
             "pictures stay on the GPU (pushcore works on VLC's own D3D11 device); off = they are copied to the CPU "
             "and back, as before.", true)
    add_bool(CFG "zerocopy-ring", true, "Own output pictures with zero copy", "Generated pictures come from textures "
             "of the module's own (up to x16); off = VLC's 4-picture pool (at most x4).", true)
    add_integer(CFG "hw", 0, "Hardware-decoded video (Linux)", "Auto keeps VA-API / VDPAU pictures on the GPU: real frames "
                "pass untouched, generated frames go into PushMPC's own surfaces on the decoder's device, after a "
                "round-trip check of the driver (pass-through if it fails). Convert hands them to VLC's converter "
                "instead (VLC then often cannot show them).", true)
        change_integer_list(hw_values, hw_texts)

    add_submodule()
    /* the submodule's first shortcut is its name: "postproc", the name VLC 3 puts into the static chain */
    add_shortcut("postproc", "pushmpc")
    set_description("PushMPC frame generation (as postproc: tick 'Post processing' to switch it on)")
    set_capability("video filter", 100)
    set_callbacks(Open, Close)

    add_submodule()
    add_shortcut("pushmpc_out")
    set_description("PushMPC output stage (keep it after postproc; needed above x4)")
    set_capability("video filter", 0)
    set_callbacks(OpenOut, CloseOut)

    add_submodule()
    add_shortcut("pushmpc_status")
    set_description("PushMPC status text (shown as PushMPC's window says: off, briefly or always)")
    set_capability("sub source", 0)
    set_callbacks(OpenStatus, CloseStatus)
vlc_module_end()

/* PushMPC off: each picture as it came (nothing of ours runs but the question whether it is on again) */
static picture_t *PassOff(filter_t *f, picture_t *cur) { UserSetLook(f, (pm_store_watch *)f->p_sys); return cur; }
static void CloseOff(filter_t *f) { pm_store_watch_close((pm_store_watch *)f->p_sys); }
void LogLine(void *f, const char *line) { msg_Info((filter_t *)f, "PushMPC: %s", line); }

/* the format becomes that of the film that plays now, where that is known (pm_film.h). VLC makes the filters anew with each film of the same size, but with the format its video thread
 * began with; the rate of that one stays with the thread, to tell a rate of its own that a filter in front of this one has made */
#define BEGAN "pushmpc-film-rate"
enum { BT601 = 601, BT709 = 709, BT2020 = 2020 };   /* the matrix in the log */
static void TakeFilm(filter_t *f)
{
    video_format_t *fmt = &f->fmt_in.video, film, was = *fmt;
    const void *id;
    vlc_object_t *const thread = VideoThread(f);
    if (!thread || !PM_FilmOf(VLC_OBJECT(f), fmt, &film, &id)) return;
    if (!var_Type(thread, BEGAN)) var_Create(thread, BEGAN, VLC_VAR_INTEGER);
    const int64_t began = var_GetInteger(thread, BEGAN);
    was.i_frame_rate = (unsigned)(began >> 32); was.i_frame_rate_base = (unsigned)began;
    if (!began || !PM_SameRate(fmt, &was)) {   /* the thread is new, or began again: with this film */
        var_SetInteger(thread, BEGAN, (int64_t)film.i_frame_rate << 32 | film.i_frame_rate_base);
        was = film;
    }
    PM_TakeFilm(fmt, &was, &film);
}

void LackSay(filter_t *f, struct filter_sys_t *sys, const char *lack)
{
    const video_format_t *v = &f->fmt_in.video;
    if (!*lack) return;
    if (Eng(sys)) pm_engine_lacks(Eng(sys), lack);
    else if (sys->shown) pm_shown_lacks(sys->shown, lack);
    else sys->shown = pm_shown_open("", (int)v->i_visible_width, (int)v->i_visible_height, v->i_frame_rate && v->i_frame_rate_base ? (double)v->i_frame_rate / v->i_frame_rate_base : 0.0, 1, lack);
}

static int Open(vlc_object_t *obj)
{
    filter_t *f = (filter_t *)obj;
    const video_format_t *v = &f->fmt_in.video;
    int bits = 8, k = 0;            /* k: 0 until an engine said it */
    char why[800] = "";             /* pushcore's whole line: what it takes out and puts in stands at its end */
    TakeFilm(f);
    VlcFormat(&f->fmt_out.video, &f->fmt_in.video);
    f->fmt_out.i_codec = f->fmt_in.i_codec;
    /* the stored Enable, once, before every path (the zero-copy ones, pushcore, the portable engines) and every probe; Off still
     * loads (declining would let VLC's own postproc in) and passes the pictures through */
    if (!pm_store_enabled("vlc_portable")) {
        f->p_sys = (void *)pm_store_watch_open("vlc_portable");
        f->pf_video_filter = PassOff;
        msg_Info(f, "PushMPC %s: PushMPC is off (Enable = 0): the video passes through untouched", PUSHMPC_VLC_VERSION);
        return VLC_SUCCESS;
    }
    struct filter_sys_t *sys = calloc(1, sizeof(*sys));
    if (!sys) return VLC_ENOMEM;
    PicsOpen(sys, (int)OptInt(obj, CFG "alloc", 0));
#ifdef _WIN32
    k = PcOpenZeroCopy(f, sys, &bits, why, sizeof(why));
#endif
#ifdef __APPLE__
    k = CvpxOpen(f, sys, &bits, why, sizeof(why));
#endif
    const bool zc = PcZeroCopy(sys);
    /* Linux VA-API / VDPAU pictures: kept as they are on both sides (pm_hw.h); the converter route is the fallback */
    if (!zc && !CvpxOn(sys) && pm_hw_chroma(v->i_chroma, &bits) && OptInt(obj, CFG "hw", 0) == 0)
        IoSetHw(sys, pm_hw_new(obj, v, HW_POOL));   /* up to 16x: 15 generated frames of a source frame in flight, plus 3 */
    pm_hw *hw = Hw(sys);
    if (hw) {
        msg_Dbg(f, "PushMPC: %4.4s kept as it is (generated frames go into PushMPC's own surfaces)", (const char *)&v->i_chroma);
    } else if (!zc && !CvpxOn(sys) && !Supported(v->i_chroma, &bits)) {
        /* NV12 and hardware surfaces: convert in front of the engine with VLC's own converters (SetupDownload) */
        if (!SetupDownload(f, sys, &bits)) {
            msg_Dbg(f, "PushMPC: no converter from %4.4s", (const char *)&v->i_chroma);
            VlcFormat(&f->fmt_out.video, &f->fmt_in.video);
            f->fmt_out.i_codec = f->fmt_in.i_codec;
            free(sys);
            return VLC_EGENERIC;
        }
        msg_Dbg(f, "PushMPC: %4.4s converted to %4.4s in front of the engine", (const char *)&v->i_chroma,
                (const char *)&f->fmt_out.video.i_chroma);
    }
    char *sout = VlcText(f, "sout");
    sys->watched = !sout;
    free(sout);
    HeldSet(sys, OptInt(obj, CFG "dedup", 1) != 0);   /* held frames (portable engines; set on the engine at the first frame) */
    const int smoother = (int)OptInt(obj, CFG "smoother", PM_SMOOTHER_AUTO);
    const int quality = (int)OptInt(obj, CFG "quality", 1);
    const int threads = (int)OptInt(obj, CFG "threads", 0);
    const double hz = DisplayHz(obj);
    const double fps = (v->i_frame_rate && v->i_frame_rate_base) ? (double)v->i_frame_rate / v->i_frame_rate_base : 0.0;
    const int w = (int)v->i_visible_width, h = (int)v->i_visible_height;

    IoFormat(sys, bits, hw ? pm_hw_work_format(hw) : &f->fmt_out.video);
    const int engine = (int)OptInt(obj, CFG "engine", 0);
    if (!hw && !zc && !CvpxOn(sys) && (engine == 0 || engine == 2))   /* pushcore first; else the portable engines */
        k = PcOpen(f, sys, engine, smoother, bits, hz, why, sizeof(why));
    const bool grain = !PcOn(sys) && !CvpxOn(sys) && pm_engine_grain_asked();

    if (!PcOn(sys) && !CvpxOn(sys) && (smoother != PM_SMOOTHER_OFF || grain)) {
        /* the portable engines: the GPU one (Vulkan) when a device answers, else the CPU one; Auto then measures the
         * engine that runs */
        pm_engine_cfg c = { w, h, bits, threads, quality, engine == 1 ? PM_ENGINE_CPU : engine == ENGINE_GPU_OPTION ? PM_ENGINE_GPU : PM_ENGINE_AUTO,
                            HudLockMode(obj), !sys->watched, fps, hw && OptInt(obj, CFG "zerocopy", 1), GrainFew(f, sys) };
        char err[200] = "";
        pm_engine *eng = GrainEngine(f, grain, &c, err, sizeof(err));
        if (err[0]) msg_Dbg(f, "PushMPC: %s", err);
        if (!eng) {
            msg_Warn(f, "PushMPC: engine unavailable (%s): pass-through", err);
            if (!sys->pc.lack[0]) pm_engine_away(sys->pc.lack, sizeof(sys->pc.lack));
            k = 1;
        } else {
            char auto_why[256] = "";
            pm_engine_set_fullscreen(eng, var_InheritBool(f, "fullscreen") ? 1 : 0);   /* the vout's state now; Filter() follows toggles */
            k = pm_engine_decide(eng, smoother, fps, hz, auto_why, sizeof(auto_why));
            snprintf(why, sizeof(why), "%s; %s", pm_engine_name(eng), auto_why);
            msg_Info(f, "PushMPC: %s", pm_engine_hud(eng));
            pm_store_tell("vlc_portable", LogLine, f);
            pm_engine_tell(eng, LogLine, f);
            if (k <= 1) k = 1;
            if (k == 1 && !pm_engine_later(eng) && !pm_engine_left_on_card(eng)) { GrainLeft(f, sys, eng); eng = NULL; }   /* else it takes the grain out and adds nothing */
            IoSetEngine(sys, eng);
            GrainOpen(sys);
            HeldOpen(sys);   /* held frames from the start */
        }
    } else if (!PcOn(sys) && !CvpxOn(sys)) {   /* (the CVPX zero-copy path set k and why above) */
        k = 1;
        snprintf(why, sizeof(why), "Frame generation is off");
    }

    LackSay(f, sys, sys->pc.lack);

    /* x1 (Smoother off, Auto's x1, no engine): nothing to do, so the decoder's pictures pass through as they are; the
     * converter in front (SetupDownload) would only copy every hardware picture to the CPU and back */
    if (k <= 1 && !Eng(sys) && !PcOn(sys) && !CvpxOn(sys) && DownloadOn(sys)) {
        DownloadClose(sys);
        VlcFormat(&f->fmt_out.video, &f->fmt_in.video);
        f->fmt_out.i_codec = f->fmt_in.i_codec;
        msg_Info(f, "PushMPC: x1: %4.4s passes through untouched (no conversion)", (const char *)&v->i_chroma);
    }
    int k_open = k;
    if (Eng(sys) && k > 1) k_open = pm_engine_most(Eng(sys));   /* pools for a rate up to 20 % below the declared one (29.97 tag, 24p body), measured or in between */
    if (hw) {
        const bool grain_on = GrainOn(sys) || (Eng(sys) && pm_engine_left_on_card(Eng(sys)));   /* on, or it may be once the first picture says how the surfaces go in */
        if (k > 1 || grain_on) pm_hw_set_pool_size(hw, (HeldOn(sys) && Eng(sys) ? 2 + PM_HOLD : PM_POOL_FRAMES) * (k_open > k ? k_open : k) + 4 + (grain_on ? 2 : 0));   /* the job's pictures (a held span: up to (PM_HOLD + 1) x k), those queued for display, a spare; cleaned: the one held for its pair, and the one in work */
        else { pm_hw_release(hw); hw = NULL; IoSetHw(sys, NULL); }
    }
    PaceOpen(sys, k, k_open, smoother, fps, hz, var_InheritBool(f, "fullscreen") ? 1 : 0);
    PcLagStart(f, sys);   /* every picture pushcore's from the first one on (Neural Rendering) */
    if (f->fmt_out.video.i_frame_rate)
        f->fmt_out.video.i_frame_rate *= (unsigned)k;
    IoFormat(sys, bits, hw ? pm_hw_work_format(hw) : &f->fmt_out.video);
    if ((Eng(sys) || PcOn(sys)) && k > 1 && OptInt(obj, CFG "worker", 1)) WorkerStart(sys);
    if (!PcOn(sys)) sys->set = pm_store_watch_open("vlc_portable");
    f->p_sys = (void *)sys;
    f->pf_video_filter = Filter;
    f->pf_flush = Flush;
    msg_Info(f, "PushMPC %s: %4.4s %dx%d %d-bit BT.%d %.3f fps, display %.2f Hz -> x%d (%s)%s", PUSHMPC_VLC_VERSION,
             (const char *)&v->i_chroma, w, h, bits, v->space == COLOR_SPACE_BT601 ? BT601 : v->space == COLOR_SPACE_BT2020 ? BT2020 : BT709, fps, hz, k, why,
             (Eng(sys) || PcOn(sys) || CvpxOn(sys)) ? "" : " [pass-through]");
    return VLC_SUCCESS;
}

static void Close(vlc_object_t *obj)
{
    filter_t *f = (filter_t *)obj;
    struct filter_sys_t *sys = (struct filter_sys_t *)f->p_sys;
    if (f->pf_video_filter == PassOff) { CloseOff(f); return; }   /* PushMPC was off at Open: nothing was opened */
    pm_engine_stats st = { 0 };
    Flush(f);                   /* the worker is idle after this */
    pm_store_watch_close(sys->set);
    if (Eng(sys)) pm_engine_stats_get(Eng(sys), &st);
    IlClose(f, sys);
    WorkerStop(sys);
    const pm_frames n = FramesCounts(sys);
    const pm_pic_counts pics = PicsCounts(sys);
    uint64_t jobs, cancelled;
    WorkerCounts(sys, &jobs, &cancelled);
    msg_Info(f, "PushMPC: close, in=%" PRIu64 " out=%" PRIu64 " generated=%" PRIu64 " (pool %" PRIu64 ", heap %" PRIu64
             ", failed %" PRIu64 ") restarts=%" PRIu64 " cuts=%" PRIu64 " motion %.1f ms, frame %.1f ms, worker %s "
             "(jobs %" PRIu64 ", cut short %" PRIu64 ")",
             n.in, n.out, n.generated, pics.pool, pics.heap, pics.failed, n.restarts,
             st.cuts, st.me_ms, st.gen_ms, WorkerOn(sys) ? "on" : "off", jobs, cancelled);
    HeldCloseRepeats(f, sys);
    GrainClose(f, sys);
    pm_shown_close(sys->shown);
    ContentClose(f, sys);
    PcLagDrop(sys);
    PcCloseLag(f, sys);
    if (Eng(sys)) pm_engine_close(Eng(sys));
    PcClose(f, sys);
    HwClose(f, sys);
    DownloadClose(sys);
#ifdef __APPLE__
    CvpxClose(f, sys);
#endif
    free(sys);
}

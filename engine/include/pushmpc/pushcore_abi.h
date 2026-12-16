#pragma once
/* pushcore.dll: PushFPS's enhancement graph (RTX Video SR, NVIDIA VFG and the rest of the saved
 * chain) as a GPU-in, GPU-out service for a D3D11 video renderer (the MPC-VR fork).
 *
 * C ABI only: plain structs, opaque handles and COM pointers. No STL object, CRT heap block or
 * FILE* crosses this boundary (both sides link the static CRT, /MT).
 *
 * Threading: one PushCore is not thread-safe. Serialise all calls on one instance (the caller's
 * bridge holds a lock). pushcore records D3D11 work on the device's immediate context
 * (ingress copy, fence signals/waits), so the D3D11 device must be multithread-protected
 * (ID3D10Multithread::SetMultithreadProtected(TRUE), which MPC-VR and FFmpeg's D3D11VA set) when
 * other threads use the same context.
 *
 * Frame flow:
 *   pushcore_canSubmit -> pushcore_submit(texture, slice, pts)      (decoder thread, no CPU wait)
 *   pushcore_poll -> frames in presentation order, each with a D3D11 texture and a fence to wait
 *   caller: ID3D11DeviceContext4::Wait(frame.readyFence, frame.readyValue); draw frame.texture
 *   pushcore_presented(lease, context)  (signals the release fence on `context` after the draw)
 * Frames must be returned with pushcore_presented in the order poll handed them out.
 * A source frame can only be submitted once the outputs of the source frame two before it have
 * been returned (the graph has two real-frame slots, by design parity with PushFPS).
 */
#include <stdint.h>

#ifdef __cplusplus
struct ID3D11Device;
struct ID3D11DeviceContext;
struct ID3D11Texture2D;
struct ID3D11Fence;
extern "C" {
#else
typedef struct ID3D11Device ID3D11Device;
typedef struct ID3D11DeviceContext ID3D11DeviceContext;
typedef struct ID3D11Texture2D ID3D11Texture2D;
typedef struct ID3D11Fence ID3D11Fence;
#endif

#ifdef PUSHCORE_BUILD
#define PUSHCORE_API __declspec(dllexport)
#else
#define PUSHCORE_API
#endif

#define PUSHCORE_ABI_VERSION 3u  /* 2 (M2b): HDR fields in StreamInfo/OutputInfo, submit2 with the clock (FG admission),
                                    admission counters in Stats. 3: PushCoreSettings (PushMPC's own settings instead of a
                                    PushFPS chain session), shaderDir, per-stage NR / RTX Video HDR timings. A caller built
                                    for another version refuses this DLL and vice versa (the filter and the core ship together).
                                    Within 3, appended by structSize: PushCoreSubmitTiming.pairMultiplier (CAD-4a), size 2980.
                                    Within 3, appended: PushCoreGpuTiming.pairMultiplier (CAD-4b2, 72 bytes; no structSize, so the caller states its sample
                                    size: takeGpuTimingsSized, CAD-4b3; the ABI-3 takeGpuTimings writes 64-byte samples); then its busyMs and graphBusyMs (88 bytes). */

typedef struct PushCore PushCore; /* opaque */

/* Return codes */
#define PUSHCORE_OK 0
#define PUSHCORE_BUSY 1      /* not now: return outputs (presented) or poll first, then retry */
#define PUSHCORE_ERROR (-1)  /* see pushcore_lastError; the instance should be closed */
#define PUSHCORE_NEEDS_REBUILD 2 /* M2c, pushcore_applySettings: the new settings change the graph; call pushcore_reload */
#define PUSHCORE_DEVICE_LOST (-2) /* the D3D12 or the D3D11 device was removed/reset (TDR): close the instance;
                                     the caller's D3D11 device is probably gone too (lastError has the reason) */

/* Input formats (the D3D11 texture's DXGI format must match) */
#define PUSHCORE_INPUT_NV12 0u /* DXGI_FORMAT_NV12 */
#define PUSHCORE_INPUT_P010 1u /* DXGI_FORMAT_P010 (P016 is passed as P010) */

/* Config flags */
#define PUSHCORE_FLAG_EGRESS_COPY 1u /* force the fallback egress (one D3D12 copy per output into a shared ring) */
#define PUSHCORE_FLAG_NO_WARMUP   2u /* skip the warm-up frames pushcore_open runs through the graph (first-frame stalls) */
#define PUSHCORE_FLAG_NO_WARM_CACHE 4u /* do not keep the NGX core (and its D3D12 device) alive for the next instance */
/* Fast start (PushMPC 1.0). These two flags carry the values of their feature bits (FastStart's numbers in the shared
   registry), so they cannot collide with flags other branches add. */
#define PUSHCORE_FLAG_WARMUP_GPU_ONLY 8192u /* PUSHCORE_FEATURE_FAST_START: the warm-up never uses the D3D11 immediate context
                                            (it is busy on the caller's other threads, e.g. mpv's decoder): the ingress slots
                                            go into the graph as they are, so pushcore_open can run on a worker thread
                                            without the caller's context lock */
#define PUSHCORE_FLAG_QUICK_VSR 4096u /* PUSHCORE_FEATURE_QUICK_VSR, for the quick-start graph: when the settings upscale on
                                         an NVIDIA GPU and the driver's RTX Video Super Resolution answers a check through the
                                         D3D11 video processor (NVIDIA's stream extension; no NGX, ready in milliseconds),
                                         the source is scaled to the SR target size by it in the ingress and the graph's own
                                         SR stage is off; otherwise the given settings run unchanged (e.g. NVIDIA Image
                                         Scaling). PushCoreStats.quickVsr / OutputInfo.description say which. */
#define PUSHCORE_FLAG_QUICK_GRAPH (1u << 29) /* PUSHCORE_FEATURE_QUICK_GRAPH (set only when the core reports it; older cores
                                         ignore it): this instance is the quick-start graph. The held-frame (animation) route
                                         never arms on it (no re-timing queue look-ahead, no source repair, no hold compose
                                         of held drawings; Animation On included): its gate only measures, and the full
                                         graph takes that evidence at the handover (pushcore_routeHandover). The live flash /
                                         impact hold runs as on every graph. */

/* Egress modes (PushCoreOutputInfo.egressMode) */
#define PUSHCORE_EGRESS_DIRECT 0u /* graph output pool shared and opened in D3D11 (design option A) */
#define PUSHCORE_EGRESS_COPY 1u   /* fallback copy ring (design R2 fallback) */

/* Submit flags */
#define PUSHCORE_SUBMIT_DISCONTINUITY 1u /* first frame after open / seek / flush: real frame only, history reset */

/* Frame kinds */
#define PUSHCORE_FRAME_REAL 0u
#define PUSHCORE_FRAME_GENERATED 1u

typedef struct PushCoreConfig {
    uint32_t structSize;       /* sizeof(PushCoreConfig) */
    uint32_t abiVersion;       /* PUSHCORE_ABI_VERSION */
    const wchar_t* pushfpsDir; /* PushFPS folder (shaders, runtime, runtime_local). NULL = pushcore.dll's folder */
    const wchar_t* dataDir;    /* folder with chain-session.v1. NULL = <pushfpsDir>\runtime_local\user-data-2.0.0;
                                  L"" = built-in defaults */
    const wchar_t* runtimeDir; /* NVIDIA runtimes. NULL = PushFPS's own rule (<pushfpsDir>\runtime\experimental) */
    const wchar_t* logFile;    /* PushFPS engine log file. NULL = no file log */
    int32_t sr, fg;            /* overrides on the saved chain: -1 keep, 0 off, 1 on */
    int32_t multiplier;        /* -1 keep, else 2..8 (2..PUSHCORE_MAX_MULTIPLIER with PUSHCORE_FEATURE_VFG16) */
    int32_t vfgQuality;        /* -1 keep */
    uint32_t flags;            /* PUSHCORE_FLAG_* */
    /* ABI 3 */
    const wchar_t* shaderDir;  /* compiled shaders (*.dxil). NULL = <pushfpsDir>\shaders */
    const struct PushCoreSettings* settings; /* NULL = the saved PushFPS chain session in dataDir (as before ABI 3) */
} PushCoreConfig;

/* ABI 3: PushMPC's settings, already resolved (the caller decides "Auto"). pushcore builds PushFPS's EnhancementSettings
   from a fresh PushFPS install's defaults, then sets exactly the fields PushFPS's simple video page (WatchPage.qml:
   smoother / sharper / Neural Rendering / SDR to HDR) sets for its switches, plus these values. */
#define PUSHCORE_SETTINGS_PUSHMPC 0u    /* the values below */
#define PUSHCORE_SR_TARGET_1440P 0u     /* veyra::pipeline::SrTarget values */
#define PUSHCORE_SR_TARGET_4K 1u
#define PUSHCORE_SR_TARGET_5K 3u
typedef struct PushCoreSettings {
    uint32_t structSize;       /* sizeof(PushCoreSettings) */
    uint32_t source;           /* PUSHCORE_SETTINGS_PUSHMPC */
    int32_t sr;                /* 1 = RTX Video Super Resolution (on a source at the output size: its artifact reduction) */
    uint32_t srQuality;        /* 1..4 = RTX VSR quality (videoSrQuality, standard family) */
    uint32_t srTarget;         /* PUSHCORE_SR_TARGET_* */
    uint32_t multiplier;       /* 1 = no frame generation, 2..8 = NVIDIA VFG multiplier (2..16 with PUSHCORE_FEATURE_VFG16) */
    uint32_t vfgQuality;       /* 0 Low, 1 Medium, 2 High (NvVFX model) */
    int32_t nr;                /* 1 = DLSS 5 Neural Rendering (PushFPS "AI 画面增强", NR) */
    float nrTone, nrStructure; /* 0..1, PushFPS's look presets: 0.4/0.5 subtle, 0.7/0.8 balanced, 1/1 strong */
    int32_t videoHdr;          /* 1 = RTX Video HDR (SDR to HDR; only shown as HDR when StreamInfo.displayHdr) */
    /* Appended in the same ABI (read only when structSize covers them; a smaller struct gets the defaults below):
       pushcore_features() has PUSHCORE_FEATURE_SR_FAMILY and PUSHCORE_FEATURE_DEBAND. */
    uint32_t srFamily;         /* PUSHCORE_SR_FAMILY_*: RTX VSR model family; default standard. High bitrate and streaming
                                  are NVIDIA Video Effects VideoSuperRes (runtime\nvidia-vfg\nvVFXVideoSuperRes.dll + its
                                  nvngx_vsr.dll); without those files pushcore keeps the standard family and logs it.
                                  Only the standard family restores a source already at the target size. */
    int32_t deband;            /* 1 = PushMPC's deband pass on the source before the graph (8-bit SDR sources only;
                                  10-bit and HDR sources are left as they are); default 0 */
    uint32_t debandStrength;   /* PUSHCORE_DEBAND_*; default medium */
    /* Appended (PushMPC 0.6, pushcore_features() PUSHCORE_FEATURE_FG_METHODS; a smaller struct gets the defaults):
       the frame generation method, the upscaler, the scene-cut guard. */
    uint32_t fgBackend;        /* PUSHCORE_FG_*; default VFG. Unusable on this GPU or without its files: pushcore falls
                                  back along VFG -> DLSS-G -> PushFlow -> FSR FG -> none and reports what runs in
                                  PushCoreStats.fgBackend / PushCoreOutputInfo.description */
    uint32_t fgTier;           /* PushFlow: 0 Fast, 1 Balanced, 2 Quality (VFG uses vfgQuality); default 1 */
    uint32_t srMethod;         /* PUSHCORE_SR_METHOD_*; default RTX VSR (on a non-NVIDIA GPU it becomes FSR) */
    int32_t cutGuard;          /* 1 = the scene-cut guard for every frame generation method (default); 0 = VFG's own
                                  pair test only, as PushFPS */
    float activeArea[4];       /* x0, y0, x1, y1: the picture area the cut test looks at (fractions of the source);
                                  x1 <= x0 = find letterbox / pillarbox bars itself (default) */
    int32_t fgLite;            /* 1 = DLSS-G performance mode (NVIDIA's "FG Lite" runtime, RTX 50) when DLSS-G runs */
    /* Appended (PUSHCORE_FEATURE_HDR_PEAK): RTX Video HDR's peak luminance, cd/m2 (400..2000; 0 = PushFPS's 1000) */
    uint32_t videoHdrPeak;
    /* Appended (PUSHCORE_FEATURE_SUBTITLE_HOLD, PushFPS 4.5): PushFPS's Subtitle Hold. Text that stands still in the
       bottom subtitle band (the middle 62.5 % of the width, 400/2160 of the height, 4 % above the bottom edge) while the
       picture round it moves is taken out of what frame generation is given and laid back over what it makes, so
       burned-in subtitles do not warp or ghost. Only thin, contrasting bars that have stood still for several moving
       frames are masked, never the whole band. Soft subtitles are drawn by the player after the filter and never reach
       it. 1 = on; default 0 (a smaller struct). Runs with VFG, DLSS-G, PushFlow (not Predict), FSR FG and AMD FRC.
       2 = Auto (PUSHCORE_FEATURE_SUBTITLE_HOLD_AUTO): the pass detects on every frame but holds only while burned-in text
       is found (>= 0.4 % of the frame for ~1.5 s; off after ~5 s below 0.05 %); PushCoreStats.subtitleHoldState 4 =
       running, waiting for text (no part holding; 1 while any part holds). */
    int32_t subtitleHold;
    /* Appended (PUSHCORE_FEATURE_HELD_FRAMES): held-frame re-timing. 1 = a source frame that repeats the one before it
       (animation drawn on twos or threes) is not given to frame generation; the frames generated between the two
       distinct frames around it are spread over the whole held span, so the motion no longer moves in one step and
       holds in the next. Runs of more than three held frames (a still) are shown as they are. The outputs keep the
       source timestamps; pushcore takes up to 12 source frames ahead to wait for the next distinct one. With 1 (Auto) all
       of it (the queue, the planner, the hold compose, the source repair) waits until held drawings are found: until then,
       and again once they stop, only the held-frame test runs and frames go to frame generation as with 0 (with the
       live transient hold in holdFlags: through a queue of two frames of look-ahead that holds a whole-picture flash or
       inserted frame instead of blending it) (PushCoreStats.repairActive / the log's "held-frame route" lines tell).
       Frames waiting for look-ahead go as they are once the caller's stream clock (PushCoreSubmitTiming.streamNow100ns)
       reaches their presentation deadline, else after 250 ms without a new source frame. 2 = from the first frame (on an
       instance opened with PUSHCORE_FLAG_QUICK_GRAPH: once the full graph takes over), and the
       per-region source repair runs without waiting for held drawings to be found (Animation On). 3 =
       PUSHCORE_HELD_FLASH_ONLY (PUSHCORE_FEATURE_FLASH_ONLY; Animation Off): only the live flash / impact hold of holdFlags
       (PUSHCORE_HOLD_TRANSIENTS | PUSHCORE_HOLD_LIVE_TRANSIENTS) with its two frames of look-ahead; the route never arms
       (no re-timing, planner, source repair, sign hold or line art) and PushCoreStats.heldActive stays 0. Both live holds
       fire only on a near-still shot (the still gate, HoldPlan.h StillBefore). Default 0. */
    int32_t heldFrames;
    /* Appended (PUSHCORE_FEATURE_ANIME_SR): the anime upscaler that srMethod PUSHCORE_SR_METHOD_PMML runs
       (PUSHCORE_ANIME_SR_*; default ArtCNN C4F16 for a smaller struct). */
    uint32_t animeSrModel;
    /* Appended (PUSHCORE_FEATURE_ANIME_HOLD): how drawn animation is shown (with heldFrames != 0).
       animationMode: 0 Full (default: held drawings re-timed, every part moves at its own cadence), 1 Camera only (keep
       the drawn feel: what slides rigidly on ones - pans, scrolls, a cel slid over the background - stays smooth; what
       is redrawn shows each drawing for its own time, camera-warped, as drawn; no source repair), 2 Off (plain frame
       generation, no re-timing). holdFlags (PUSHCORE_HOLD_*): generated frames show the real frame where frame
       generation cannot be right; default 0 (a smaller struct). */
    int32_t animationMode;
    uint32_t holdFlags;
    /* Appended (PUSHCORE_FEATURE_HUD_LOCK): PushFPS's Live HUD Lock for video. Per pixel, over time: a pixel that has stayed
       the same for about a second (38 real frames) and has an edge, or sits beside one, is taken from the real frame in
       every generated frame instead of from frame generation, so a static logo, scoreboard, ticker box or caption does not
       warp or ghost while the picture under it moves. A pixel that changes is released on that same frame. Translucent
       overlays (the picture shows through) change with the picture and are not locked. Runs with the graph's frame
       generation (VFG, DLSS-G, PushFlow, FSR FG, AMD FRC, NVOF); not with XeFG or VPL. 1 = on; 2 = Auto: the lock learns
       and counts on every frame and composes only while a static overlay over a moving picture is found
       (PushCoreStats.hudLockState 4 = running, waiting for an overlay); default 0 (a smaller struct). */
    int32_t hudLock;
    /* Appended (pushcore_features2() PUSHCORE_FEATURE2_GRAIN): film-grain removal on the NV12 / P010 source before the graph.
       0 = off, 1 = on, 2 = Auto: both at the level the grain meter measures per shot (no evidence: unchanged picture). A
       source frame then goes on one submit later (its next frame is a merge input; after 250 ms without one, as it is); grainStrength = the factor on the measured grain level (0 or out of range = 0.5, 1.0 = the full
       measured level; logic/picture/grain.h). A smaller struct gets 0 / 0.5. */
    int32_t grainRemoval;
    float grainStrength;
    /* Appended (E-ABI, pushcore_features2() PUSHCORE_FEATURE2_EABI): the newer engine switches. A field is honoured only when
       pushcore_settingsExtent() covers it AND its PUSHCORE_EXT_* bit is set in extMask; extMask 0 (an older or zero-initialised
       caller) = every engine value as before this block (bit-identical). Natural units, no +1 encodings. */
    uint32_t extMask;          /* PUSHCORE_EXT_* */
    uint32_t vfgFlowRes;       /* EXT_VFG_FLOW: VFG Medium / mixed flow resolution 540 | 720 | 864 | 1080 (else 540) */
    uint32_t vfgHighFlowRes;   /* EXT_VFG_HIGH_FLOW: VFG High flow resolution 540 | 480 | 448 | 416 | 384 (else 540);
                                  on AMD's DirectML VFG the same fact is its flow resolution (one value, no own field) */
    uint32_t vfgMixed;         /* EXT_VFG_MIXED: bit 0 = VFG mixed tiers 3-5 allowed in vfgQuality (else clamped to 2);
                                  bit 1 unused since WIRE-A2b-4k (the fast fallback moved to vfgFast, its own bit) */
    uint32_t vsrStrength;      /* EXT_VSR_STRENGTH: RTX VSR model strength 0..100 % (else 100) */
    int32_t smartSr;           /* EXT_SMART_SR: 0 off, 1 on (RTX VSR on a real NVIDIA GPU only) */
    int32_t deblur;            /* EXT_DEBLUR: 0 off, 1..4 RTX VSR deblur tier at the source size (RTX VSR on a real NVIDIA
                                  GPU, no upscale needed; when an upscale is needed the asked SR runs) */
    uint32_t fsrSharpness;     /* EXT_FSR_RCAS: FSR RCAS 0..100 % (else 0 = off) */
    uint32_t nisSharpness;     /* EXT_NIS_SHARP: NIS sharpness 0..100 % (else 25) */
    uint32_t fgGuards;         /* EXT_FG_GUARDS: bit 0 anti-flicker, bit 1 border guard (else both off) */
    uint32_t hudProtect;       /* EXT_HUD_PROTECT: the engine's HUD protect 0 Off, 1 Center, 2 Regions (else Off) */
    int32_t videoDenoise;      /* EXT_VIDEO_DENOISE: the engine's video denoise 0 off, 1 on (its defaults) */
    uint32_t implPick;         /* EXT_IMPL_PICK: which implementation runs a feature both engine sources carry, 4 bits per slot
                                  (PUSHCORE_IMPL_*_SHIFT); 0 = Auto (the shipped pick), n = the slot's n-th provider in
                                  schema/auto/types.json order (logic/settings/eabi_rules.h kImplSlots); out of range = Auto; with hudLock /
                                  subtitleHold on Auto (2) a Veyra pick = Auto (only PushFPS's pass has the measured gate).
                                  A Veyra HUD pick reports Veyra's state in hudLockState (pixels 0); a Veyra subtitle pick
                                  reports subtitleHoldState 0 (the engine gives no state for it) and subtitleHoldPixels
                                  PUSHCORE_PIXELS_NOT_AVAILABLE (Veyra's pass gives no count). pushcore_features2() IMPL_PICK */
    uint32_t vfgFast;          /* EXT_VFG_FAST: the VFG fast model (the per-pair lighter model under load; one feature, both askers):
                                  0 Off (never loaded), 1 On (as asked by either the per-pair default or Veyra's rule); without the
                                  bit the core's default (the per-pair asker). Was extReserved[0]: sizeof and every offset unchanged */
    uint32_t budgetShare;      /* EXT_BUDGET_SHARE: the share of a source frame interval the graph and the core's own stages beside it may take at
                                  p95 (the hold compose, the source repair), 1..10000 of 10000 (else PUSHCORE_BUDGET_SHARE_DEFAULT): the Auto
                                  preset's share the host plans with; live, no rebuild. Was extReserved[0]: every offset unchanged */
    uint32_t extReserved[1];   /* zero */
    /* Appended (pushcore_features2() PUSHCORE_FEATURE2_NR_DIALS): every Neural Rendering value the engine takes, honoured
       only with PUSHCORE_EXT_NR_DIALS in extMask (and nr on); without the bit the engine defaults as before this block
       (bit-identical). A value outside the engine's range falls back to the engine default (logged), never a failed graph. */
    float nrIntensity;         /* 0..1 (else 1) */
    float nrSkin;              /* -1 (off) or 0..2 (else -1) */
    float nrResidualTotal;     /* 0..5 (else 1) */
    uint32_t nrStyle;          /* 0..2 (else 0) */
    uint32_t nrAutoMask;       /* 0..1 (else 0) */
    uint32_t nrTemporal;       /* 0 off, 1 on: the engine's motion-reprojected residual stabilization (else off) */
    uint32_t nrSize;           /* the engine's NR size policy: PUSHCORE_NR_SIZE_* or 125..200 (manual percent + 100) (else Realtime) */
    uint32_t nrModel;          /* 0 = model B (performance), 1 = model A (else B) */
    /* Appended (PUSHCORE_EXT_NR_HDR_PROTECT, its own bit: Auto presets and Custom alike): NVIDIA NR's HDR highlight protection
       (the engine's NrModel.hdrHighlightProtection; ignored by AMD NR and the residual stack). 0 off, 1 on (else the engine default) */
    uint32_t nrHdrProtect;
    /* Appended (PUSHCORE_EXT_HDR_CURVE): Veyra's HDR output curve on HDR output. hdrCurve = Veyra's preset id (empty, "standard"
       or an unknown id = off; unknown logged); hdrCurvePeakNits = the display peak the preset is rescaled to (the user's Display
       peak, else the display's reading; 0 = unknown: the presets' 1000-nit reference) */
    char hdrCurve[16];
    uint32_t hdrCurvePeakNits;
    /* Appended (PUSHCORE_EXT_FLOW_*): the engine's optical-flow dials, read by the engine only while a stage uses flow (DLAA, NR
       motion / temporal, temporal SR, flow-motion FG, border guard). flowQuality 0 Performance, 1 Balanced, 2 Quality (else 1);
       nvidiaFlowGrid 1 | 2 | 4 (NVIDIA optical flow only; else 4); amdFlowHalfRes 0 off, 1 on (FidelityFX / GpuDis flow; else off) */
    uint32_t flowQuality;
    uint32_t nvidiaFlowGrid;
    uint32_t amdFlowHalfRes;
    /* Appended (PUSHCORE_EXT_SDR_CURVE, pushcore_features2() PUSHCORE_FEATURE2_SDR_CURVE): PushMPC's SDR to HDR curve drawn by the core: an SDR
       picture leaves as HDR10 (R10G10B10A2, PQ BT.2020; PushCoreOutputInfo says so). The host sends the curve's numbers (logic/hdr/sdr_curve.h);
       a change of them is live, the bit itself is part of the graph. Ignored on HDR output */
    float sdrCurveWhite;       /* paper white, cd/m2 */
    float sdrCurveGain;        /* the highlights' extra light, in paper whites (0: none) */
    float sdrCurveGamma;       /* the SDR picture's decode power */
    float sdrCurveAverage;     /* the bright-scene limiter's frame average, cd/m2 (0: no limiter) */
} PushCoreSettings;
#define PUSHCORE_EXT_VFG_FLOW 1u
#define PUSHCORE_EXT_VFG_HIGH_FLOW 2u
#define PUSHCORE_EXT_VFG_MIXED 4u
#define PUSHCORE_EXT_VSR_STRENGTH 8u
#define PUSHCORE_EXT_SMART_SR 16u
#define PUSHCORE_EXT_DEBLUR 32u
#define PUSHCORE_EXT_FSR_RCAS 64u
#define PUSHCORE_EXT_NIS_SHARP 128u
#define PUSHCORE_EXT_FG_GUARDS 256u
#define PUSHCORE_EXT_HUD_PROTECT 512u
#define PUSHCORE_EXT_VIDEO_DENOISE 1024u
#define PUSHCORE_EXT_NR_DIALS 2048u
#define PUSHCORE_EXT_NR_HDR_PROTECT 4096u
#define PUSHCORE_EXT_IMPL_PICK 8192u
#define PUSHCORE_EXT_HDR_CURVE 16384u
#define PUSHCORE_EXT_FLOW_QUALITY 32768u
#define PUSHCORE_EXT_FLOW_GRID 65536u
#define PUSHCORE_EXT_FLOW_HALF 131072u
#define PUSHCORE_EXT_VFG_FAST 262144u
#define PUSHCORE_EXT_BUDGET_SHARE 524288u
#define PUSHCORE_EXT_SDR_CURVE 1048576u
#define PUSHCORE_EXT_ALL 2097151u
#define PUSHCORE_BUDGET_SHARE_ONE 10000u       /* budgetShare's unit: the whole source frame interval */
#define PUSHCORE_BUDGET_SHARE_DEFAULT 8500u    /* = the shipped presets' share (tests/contract/to_core.cpp ties them) */
#define PUSHCORE_IMPL_HUD_SHIFT 0u        /* hud.lock: PushFPS / Veyra / Veyra dynamic */
#define PUSHCORE_IMPL_SUBTITLE_SHIFT 4u   /* subtitle.hold: PushFPS overlay / Veyra */
#define PUSHCORE_IMPL_RIFE_SHIFT 8u       /* fg.method PushFlow: PushFlow / Veyra RifeDml */
#define PUSHCORE_IMPL_NIS_SHIFT 12u       /* upscale.method NIS: PushFPS / Veyra */
#define PUSHCORE_NR_SIZE_REALTIME 0u /* the engine's pipeline::NrSizePolicy numbering (static_assert in PushCoreGpu.cpp) */
#define PUSHCORE_NR_SIZE_NATIVE 1u
#define PUSHCORE_NR_SIZE_AUTO 6u
#define PUSHCORE_GRAIN_STRENGTH_DEFAULT 0.5f   /* = pm::grain::kStrengthDefault (tests/contract/grain.cpp ties them) */
#define PUSHCORE_HELD_FLASH_ONLY 3
#define PUSHCORE_ANIM_FULL 0
#define PUSHCORE_ANIM_CAMERA_ONLY 1
#define PUSHCORE_ANIM_OFF 2
#define PUSHCORE_HOLD_TRANSIENTS 1u      /* flashes and impact frames shown as drawn (nearest real frame, whole picture) */
#define PUSHCORE_HOLD_LINE_ART 2u        /* line contrast of generated frames matched to the drawing; doubled lines replaced */
#define PUSHCORE_HOLD_SIGNS 4u           /* typeset signs (text drawn into the picture) held with the Subtitle Hold pass */
#define PUSHCORE_HOLD_SIGNS_STRICT 32u   /* with PUSHCORE_HOLD_SIGNS: the strict text gate (strokes, a moving surround);
                                            without it the first gate (dense strokes). Set per measured class
                                            (content_detect.h SignGateFor); a core without the choice runs its own */
#define PUSHCORE_HOLD_FILM_TIME 16u      /* P9: drawn parts of 24p-grid shots in 29.97 video switch at film time (Camera only;
                                            off by default until the verdict) */
#define PUSHCORE_HOLD_LIVE_TRANSIENTS 8u /* flash / impact hold on every video, live action too */
#define PUSHCORE_HOLD_UNEXPLAINED 64u    /* P55: objects no motion explains (smears, appearing objects) held on animation
                                            (Pop-in protection). Its own bit: before P55 PUSHCORE_HOLD_TRANSIENTS carried it,
                                            so Flash protection Off dropped it too */
#define PUSHCORE_SETTINGS_SIZE_BASE 44u  /* sizeof(PushCoreSettings) up to videoHdr (the first ABI 3 layout) */
#define PUSHCORE_SETTINGS_SIZE_V2 56u    /* ... up to debandStrength (before the frame generation methods) */
#define PUSHCORE_SETTINGS_SIZE_HUD_LOCK 120u /* ... up to hudLock (before the grain removal fields) */
#define PUSHCORE_SETTINGS_SIZE_GRAIN 128u    /* ... up to grainStrength (= offset of extMask, the E-ABI block) */
#define PUSHCORE_SETTINGS_SIZE_EABI 192u     /* ... up to extReserved */
#define PUSHCORE_SETTINGS_SIZE_NR 224u       /* ... up to nrModel (the NR dials) */
#define PUSHCORE_SETTINGS_SIZE_NR_HDR 228u   /* ... up to nrHdrProtect */
#define PUSHCORE_SETTINGS_SIZE_HDR_CURVE 248u /* ... up to hdrCurvePeakNits */
#define PUSHCORE_SETTINGS_SIZE_FLOW 260u      /* ... up to amdFlowHalfRes */
#define PUSHCORE_SETTINGS_SIZE_SDR_CURVE 276u /* ... up to sdrCurveAverage */
#define PUSHCORE_FG_VFG 0u         /* NVIDIA Video Effects frame generation (RTX 40/50; RTX 30 through VfgAmpereCompat) */
#define PUSHCORE_FG_DLSSG 1u       /* NVIDIA DLSS frame generation, FidelityFX optical flow (RTX 40/50; RTX 30 unlocked) */
#define PUSHCORE_FG_PUSHFLOW 2u    /* PushFlow (RIFE on DirectML), any DirectX 12 GPU, up to 4x (PUSHCORE_MAX_MULTIPLIER with PUSHCORE_FEATURE_PUSHFLOW16) */
#define PUSHCORE_FG_FSR 3u         /* AMD FSR 3.1 frame generation (any DirectX 12 GPU; FSR 4 ML on RX 9000), 2x */
#define PUSHCORE_FG_AMDFRC 4u      /* AMD AMF frame rate conversion (AMD driver), 2x */
#define PUSHCORE_FG_NVOF 5u        /* PUSHCORE_FEATURE_NVOF_FG: NVIDIA's optical-flow hardware (NVOFA: Turing except TU117, and
                                      later) as the motion of FSR 3.1's frame interpolation and warp, 2x: the flow costs no
                                      shader time (GTX 16 / RTX 20 where VFG does not run and PushFlow is too slow) */
#define PUSHCORE_FG_XEFG 6u        /* PUSHCORE_FEATURE_XEFG: Intel XeSS frame generation on a headless swap chain (Intel Arc / Xe; other
                                      GPUs only when forced, unlock XessFg), at the output size after the upscaler, the graph's optical
                                      flow as its motion; 2x..4x, up to 8x through the identity-gated MFG unlock of the pinned build */
#define PUSHCORE_FG_VPL 7u         /* PUSHCORE_FEATURE_VPL_FI: Intel VPL AI frame interpolation (Intel Arc / Xe with the driver's VPL
                                      runtime) after the graph, on a D3D11 device beside it; multipliers as the runtime accepts
                                      (Query, up to 4); fallback VPL -> PushFlow -> FSR FG */
#define PUSHCORE_FG_HELIXFG 8u     /* PUSHCORE_FEATURE_HELIXSR: HelixSR's frame generation (community, FidelityFX-based, 2x-6x) as a
                                      direct DLSS-G provider on GPUs without DLSS-G / VFG (GTX, Radeon, Intel); Setup fetches it */
#define PUSHCORE_FG_NONE 255u      /* (reported only) no frame generation could start */
#define PUSHCORE_SR_METHOD_RTX 0u  /* RTX Video Super Resolution (srQuality / srFamily) */
#define PUSHCORE_SR_METHOD_FSR 1u  /* AMD FSR upscaler (FSR 4.1 / INT8 where the driver offers it, else FSR 3.1) */
#define PUSHCORE_SR_METHOD_NIS 2u  /* NVIDIA Image Scaling (shaders, any GPU) */
#define PUSHCORE_SR_METHOD_XESS 3u /* PUSHCORE_FEATURE_XESS_SR: Intel XeSS SR (libxess.dll: XMX on Arc, DP4a elsewhere), temporal, in
                                      FSR's slot of the graph (the same flow motion); srQuality 1..4 = Performance / Balanced /
                                      Quality / Ultra Quality; not started: FSR */
#define PUSHCORE_SR_METHOD_IVSR 4u /* PUSHCORE_FEATURE_IVSR: Intel Video Super Resolution (the driver's video processor with Intel's VPE
                                      extension) before the graph, on a D3D11 device beside it; Intel GPUs only, else FSR */
#define PUSHCORE_SR_METHOD_ZLUDA_VSR 5u /* PUSHCORE_FEATURE_ZLUDA_VSR: RTX VSR on AMD RX 7000 / 9000 through ZLUDA (a worker process;
                                      unlock ZludaVsr, self-tested). On those cards PUSHCORE_SR_METHOD_RTX runs it too when
                                      PUSHCORE_CAP_ZLUDA_VSR is available; elsewhere it is FSR (AMD) or RTX VSR (NVIDIA) */
#define PUSHCORE_SR_METHOD_PLAIN 7u /* reported only (PushCoreStats.srMethod, never a setting): RTX VSR was asked for, the NGX passes
                                      refused 8-bit textures and Video Effects was unavailable or failed to run, so the graph resizes
                                      plainly (route-C refusal ladder; from the first frame or from the frame the fallback failed) */
#define PUSHCORE_SR_METHOD_DLSS 8u /* pushcore_features2() PUSHCORE_FEATURE2_DLSS_SR: NVIDIA DLSS Super Resolution (nvngx_dlss.dll in the
                                      runtime, RTX cards), temporal in the graph's DLSS slot (the same flow motion, depth and reset rule
                                      as FSR / XeSS); srQuality picks the model (PUSHCORE_DLSS_SR_MODEL_*; 0 / out of range = the SDK model for the scale: M up to 2.5x, L above).
                                      PUSHCORE_CAP_DLSS_SR off (not an RTX card, or the file missing): RTX VSR, as asked for RTX */
#define PUSHCORE_DLSS_SR_MODEL_K 1u /* DLSS 4 (preset K) */
#define PUSHCORE_DLSS_SR_MODEL_M 2u /* DLSS 4.5 (preset M; nvngx_dlss.dll 310.5+) */
#define PUSHCORE_DLSS_SR_MODEL_L 3u /* DLSS 4.5 Ultra Performance (preset L; 310.5+) */
#define PUSHCORE_SR_METHOD_NONE 255u /* reported only (PushCoreStats.srMethod): no upscaler runs (SR off, or no SR stage described, e.g. same size) */
#define PUSHCORE_SR_METHOD_PMML 6u /* PUSHCORE_FEATURE_ANIME_SR: an anime upscaler (ArtCNN / CuNNy / AnimeSR, settings.animeSrModel)
                                      through pmml (ONNX Runtime: TensorRT-RTX on RTX, DirectML on any DirectX 12 GPU) in
                                      the graph's RTX VSR slot; not available or stopped: RTX VSR on NVIDIA, else FSR */
#define PUSHCORE_ANIME_SR_ARTCNN_C4F16 0u     /* ArtCNN (MIT) 2x luma: real time at 1080p on most GPUs */
#define PUSHCORE_ANIME_SR_ARTCNN_C4F16_DS 1u  /* ... denoise + sharpen (low bitrate sources) */
#define PUSHCORE_ANIME_SR_ARTCNN_C4F16_DN 2u  /* ... denoise (grainy sources) */
#define PUSHCORE_ANIME_SR_ARTCNN_C4F32 3u
#define PUSHCORE_ANIME_SR_ARTCNN_C4F32_DS 4u
#define PUSHCORE_ANIME_SR_ARTCNN_C4F32_DN 5u
#define PUSHCORE_ANIME_SR_ARTCNN_R8F64 6u     /* heavy: DVD-class (480p / 576p) sources only */
#define PUSHCORE_ANIME_SR_CUNNY_FAST 7u       /* CuNNy (LGPL-3.0, a separate replaceable component) 2x luma */
#define PUSHCORE_ANIME_SR_CUNNY_4X16 8u       /* ... 2x RGB */
#define PUSHCORE_ANIME_SR_CUNNY_8X32 9u
#define PUSHCORE_ANIME_SR_ANIMESR_V2 10u      /* AnimeSR v2 (Apache-2.0) 4x recurrent: DVD-class sources only */
#define PUSHCORE_ANIME_SR_COUNT 11u
#define PUSHCORE_SR_FAMILY_STANDARD 0u      /* RTX Video SDK (NGX), tiers 1..4 = videoSrQuality 1..4 */
#define PUSHCORE_SR_FAMILY_HIGH_BITRATE 1u  /* VFX VideoSuperRes, keeps detail (no compression clean-up): 16..19 */
#define PUSHCORE_SR_FAMILY_STREAMING 2u     /* VFX VideoSuperRes, cleans hardest (Ampere+): tiers 1-2 -> 21, 3-4 -> 23 */
#define PUSHCORE_DEBAND_LOW 0u
#define PUSHCORE_DEBAND_MEDIUM 1u
#define PUSHCORE_DEBAND_HIGH 2u
#define PUSHCORE_DEBAND_ANIME 3u   /* anime round 5 (PUSHCORE_FEATURE_ANIME_HOLD cores): wider radius for flat fills, less grain */

typedef struct PushCoreStreamInfo {
    uint32_t structSize;       /* sizeof(PushCoreStreamInfo) */
    uint32_t width, height;    /* visible size (the texture may be larger: decoder padding) */
    uint32_t format;           /* PUSHCORE_INPUT_* */
    int32_t fpsNum, fpsDen;    /* nominal source rate, 0 = unknown */
    /* FFmpeg enum values: AVColorRange (0 unspecified, 1 limited, 2 full), AVColorSpace,
       AVColorPrimaries, AVColorTransferCharacteristic (2 = unspecified). */
    int32_t range, matrix, primaries, transfer;
    /* ABI 2: static HDR metadata of a PQ/HLG source (cd/m2, 0 = absent) and the presenter's mode */
    float masteringPeakNits, maxCllNits, maxFallNits;
    uint32_t displayHdr;       /* 1 = the renderer's swap chain presents HDR10 (PQ, BT.2020): PushFPS's rule
                                  useHdrPreview(hdrInput, displayHdr) then decides HDR10 output; 0 = SDR presenter */
    /* 4:2:0 chroma siting, FFmpeg AVChromaLocation (0 unspecified = left, the MPEG-2 / H.264 / HEVC default; 1 left,
       2 center, 3 topleft, 4 top, 5 bottomleft, 6 bottom). Read only when structSize covers it. */
    int32_t chromaLocation;
} PushCoreStreamInfo;
#define PUSHCORE_STREAM_INFO_SIZE_BASE 56u  /* sizeof(PushCoreStreamInfo) up to displayHdr (accepted: chromaLocation = 0) */

typedef struct PushCoreOutputInfo {
    uint32_t width, height;    /* output (work) size, e.g. 3840x2080 */
    uint32_t dxgiFormat;       /* DXGI_FORMAT of the output textures (28 = R8G8B8A8_UNORM for SDR) */
    uint32_t multiplier;       /* outputs per source frame in steady state (1 = no frame generation) */
    uint32_t egressMode;       /* PUSHCORE_EGRESS_* actually in use */
    uint64_t adapterLuid;      /* adapter of both devices */
    char description[512];     /* UTF-8, e.g. "source 1920x1040 NV12 -> output 3840x2080; SR on ...; FG on NVIDIA-VFG 4X" */
    /* ABI 2 */
    uint32_t hdrInput;         /* 1 = PQ/HLG source on PushFPS's HDR path */
    uint32_t hdrOutput;        /* 1 = HDR10 output (R10G10B10A2, PQ, BT.2020): present with
                                  DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020; 0 = SDR (sRGB-encoded RGB8, tone-mapped
                                  by PushFPS when hdrInput): present with DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709 */
    uint32_t generation;       /* PASS-4 (was reserved0, same offset): the output info's change counter: 0 = never
                                  resolved, >= 1 after open; +1 only when anything in the output info a host must re-read
                                  changed (PASS-6/7): hdrMetaRewritten, hdr10Metadata or multiplier differ from the last published (resolved at open,
                                  pushcore_setSettings, a live settings apply, a failed HDR curve pass; one lock). A
                                  setSettings that changes the HDR curve bumps it, a following applySettings with nothing
                                  else changed does not. Hosts compare it (inequality) on their frame path and re-read the
                                  output info on a change; after an open / reload they read it anyway */
    uint32_t hdrMetaRewritten; /* PASS-2 (was the reserved, always-0 hdrCurveNotApplied, same offset): 1 = the HDR curve
                                  changed the picture: hosts REPLACE the whole static block (mastering + CLL/FALL) with
                                  hdr10Metadata and drop HDR10+ / Dolby Vision (logic/hdr/side_trace.h OutputSideRule);
                                  0 = the source's own side data stands */
    struct {                   /* the output's HDR10 static metadata (the core's one resolve) on every HDR output: the
                                  source's own values (0 = absent) with the curve off, Veyra's clamped values with it on;
                                  same layout as DXGI_HDR_METADATA_HDR10 */
        uint16_t redPrimary[2], greenPrimary[2], bluePrimary[2], whitePoint[2];
        uint32_t maxMasteringLuminance, minMasteringLuminance;
        uint16_t maxContentLightLevel, maxFrameAverageLightLevel;
    } hdr10Metadata;
} PushCoreOutputInfo;

typedef struct PushCoreFrame {
    ID3D11Texture2D* texture;  /* borrowed, valid until pushcore_presented(lease) */
    ID3D11Fence* readyFence;   /* borrowed; the caller's context waits on it before reading texture */
    uint64_t readyValue;
    int64_t pts100ns;          /* presentation time; real frames keep the submitted pts */
    uint64_t sourceIndex;      /* 0-based index of the submitted source frame this output belongs to */
    uint64_t lease;            /* token for pushcore_presented */
    uint32_t kind;             /* PUSHCORE_FRAME_* */
    uint32_t subframe;         /* 0 for real, 1..multiplier-1 for generated */
    uint32_t width, height;
} PushCoreFrame;

/* One stage of one source frame on the GPU. stage: its row in pushcore's stage table (StageCost.h kStages; rows are only ever added at the
   end); queue: 0 the graph's D3D12 queue, 1 the host's D3D11 context; times: QPC in 100 ns. */
typedef struct PushCoreStageSpan {
    uint32_t stage, queue;
    int64_t begin100ns, end100ns;
} PushCoreStageSpan;
#define PUSHCORE_STAGE_SPANS 32u

typedef struct PushCoreStats {
    uint32_t structSize;       /* sizeof(PushCoreStats) */
    uint64_t submitted, outputs, real, generated;
    uint64_t skippedGenerated; /* generated frames the graph did not produce (budget, failure) */
    uint64_t busy;             /* submit calls answered PUSHCORE_BUSY */
    uint64_t leasesOut;        /* frames handed out and not yet returned */
    uint64_t pendingFrames;    /* frames submitted to the GPU and not yet handed out */
    double submitCpuMs;        /* total CPU time inside pushcore_submit */
    /* ABI 2: frame generation admission (PushFPS's deadline rule for files), per source pair */
    uint64_t fgFull;           /* every generated frame of the pair evaluated */
    uint64_t fgReduced;        /* only the midpoint (2X group): the full group would miss its deadline */
    uint64_t fgSkipped;        /* no generated frame: not even the midpoint fits (history kept) */
    /* M2c (additive, same ABI version: .ax and pushcore.dll ship together): measured GPU cost per source frame
       (the graph's own work, from the frame's closed time account), median; < 0 = no sample. "Recent" = the last 3 s, "window" = the
       last 20 s (the last few samples are kept beyond that). */
    double fullCostRecentMs, reducedCostRecentMs;
    double fullCostWindowMs, reducedCostWindowMs;
    uint32_t fullCostRecentN, reducedCostRecentN;
    /* Appended (copied only as far as structSize reaches): PushMPC's deband pass (D3D11, before the graph), GPU ms per
       source frame from D3D11 timestamps, median of the last 64 frames; < 0 = not measured. debandActive = the pass runs
       on this stream (asked for, 8-bit SDR, supported by the device). */
    double debandMs;
    uint32_t debandActive;
    uint32_t debandReserved;
    /* Appended (PUSHCORE_FEATURE_FG_METHODS): what runs */
    uint32_t fgBackend;        /* PUSHCORE_FG_* in use (PUSHCORE_FG_NONE when frame generation could not start) */
    uint32_t fgFallback;       /* 1 = the asked-for method did not start and pushcore fell back (fgNote says why) */
    uint32_t srMethod;         /* PUSHCORE_SR_METHOD_* in use */
    uint32_t cutGuardActive;   /* 1 = the scene-cut guard runs for the frame generation in use */
    char fgNote[160];          /* UTF-8, e.g. "VFG did not start (failed backend 5): DLSS-G", "4x asked; 2x, the most AMD-FRC makes" */
    /* Appended (PUSHCORE_FEATURE_CUT_COUNT): scene cuts the guard held since open, cumulative over reloads; read back
       from the GPU a few frames after the decision (a caller watching it for changes sees a cut late, not never) */
    uint64_t cutGuardCuts;
    /* Appended (PUSHCORE_FEATURE_SUBTITLE_HOLD): PushFPS's EnhanceGraph::subtitleHoldState(): 0 not asked for, 1 running,
       2 asked for and unavailable (failed to start), 3 asked for and not part of this graph (no frame generation, or a
       method without it), 4 Auto: running and detecting, no part holding (band gate found no burned-in text, sign part off; 1 while any part holds); subtitleHoldPixels = pixels of the band it held in the frame sampled last,
       PUSHCORE_PIXELS_NOT_AVAILABLE while Veyra's subtitle hold runs (an explicit Veyra pick: it gives no count) */
    uint32_t subtitleHoldState;
    uint32_t subtitleHoldPixels;
    /* Appended (PUSHCORE_FEATURE_HELD_FRAMES): held-frame re-timing (PushCoreSettings.heldFrames) */
    uint32_t heldActive;          /* 1 = the held-frame test runs on this graph (asked for, frame generation on) */
    uint32_t heldRatioPermille;   /* held frames among the last heldTested (up to 240) source frames, per mille */
    uint32_t heldTested;
    uint32_t heldGraphMultiplier; /* the graph's built multiplier (the largest per-span multiplier) */
    uint64_t heldFrames;          /* source frames found held since open */
    uint64_t heldDropped;         /* held frames covered by a re-timed span (not given to the graph) */
    uint64_t heldSpans;           /* re-timed spans */
    /* Appended (PUSHCORE_FEATURE_HELD_FRAMES): per-region re-timing by source repair: held parts of a frame between two of
       their drawings get the span stream's in-between (a second VFG effect at the source size) before the graph */
    uint32_t repairActive;        /* 1 = the source repair runs (VFG, animation found or heldFrames 2) */
    uint32_t repairReserved;
    uint64_t repairedFrames;      /* source frames repaired */
    uint64_t repairedParts;       /* parts laid in (one span-stream frame each) */
    /* Appended (PUSHCORE_FEATURE_QUICK_VSR): 1 = this instance upscales with the driver's RTX VSR through the D3D11 video
       processor (PUSHCORE_FLAG_QUICK_VSR took effect) */
    uint32_t quickVsr;
    uint32_t quickVsrReserved;
    /* Appended (PUSHCORE_FEATURE_ANIME_SR) */
    uint32_t animeSrModel;        /* PUSHCORE_ANIME_SR_* running (srMethod PMML), ~0u = none */
    float animeSrMs;              /* its last frame: readback + model + upload, CPU wall time */
    /* Appended (PUSHCORE_FEATURE_ANIME_HOLD): the hold compose on generated frames */
    uint32_t holdActive;          /* 1 = hold plans are made for this stream */
    uint32_t animClass;           /* the picture's class from its cadence (diagnostic only: nothing is stored per show and Auto uses the filter's ContentDetect class): 0 not known yet, 1 feature
                                     (moving parts mostly on ones), 2 TV limited (twos / threes); + 16 once final (after ~2 minutes), provisional before */
    uint64_t holdPairs;           /* source pairs with a hold */
    uint64_t holdFrames;          /* generated frames composed */
    uint64_t holdFlashes;         /* flash / impact pairs held whole */
    /* Appended (PUSHCORE_FEATURE_HUD_LOCK): Live HUD Lock (PushCoreSettings.hudLock). hudLockState: 0 not asked for,
       1 running and composing, 2 asked for and unavailable (failed to start), 3 asked for and not part of this graph (no
       frame generation, or XeFG / VPL), 4 Auto: running and counting, not composing (no static overlay found).
       hudLockPixels: pixels the lock takes from the real frame in the frame sampled last (sampled every 4 real frames,
       counted whether or not it composes); hudLockMovingPixels: pixels of that frame that changed from the one before. */
    uint32_t hudLockState;
    uint32_t hudLockPixels;
    uint32_t hudLockMovingPixels;
    uint32_t implRun;          /* EXT_IMPL_PICK: the implementation each slot's graph is described with, PushCoreSettings.implPick's
                                  encoding (4 bits per slot, provider + 1; 0 = the slot is not in this graph); was hudLockReserved */
    /* Appended (round 6; present when the returned structSize >= PUSHCORE_STATS_SIZE_ROUTE_COST; an older core returns a
       smaller structSize and leaves these as the caller set them): the GPU work of the held-frame route that is not part
       of the graph's stage costs above, measured on this stream (ms per event over the last 20 s; < 0 = not measured).
       repair: the source repair's span-stream work per repaired frame (D3D12 timestamps); compose: the hold compose per
       composed pair (D3D11 timestamps); test: the held-frame / flash test per tested source frame (D3D11 timestamps, both
       compares). repairShare / composeShare: the share of the source frames given to the graph in the last 3 s that were
       repaired / had their pair composed (0..1). fullCostRecentP95Ms: p95 of the full groups' cost (as fullCostRecentMs,
       the last 3 s). routeArmed: 1 = the held-frame route is armed now (Animation On, or Auto with held drawings found; never on the
       quick-start graph). */
    double fullCostRecentP95Ms;
    double repairMsP50, repairMsP95;
    double composeMsP50, composeMsP95;
    double testMsP50, testMsP95;
    float repairShare, composeShare;
    uint32_t routeArmed;
    uint32_t routeCostReserved;
    /* Appended (the stage block; present when the returned structSize >= PUSHCORE_STATS_SIZE_STAGE_COST; an older core
       returns a smaller structSize and leaves these as the caller set them): GPU ms per event of each stage on this stream
       over the last 20 s, p50 / p95, < 0 = not measured. Measured only, for diagnostics and cost studies: nothing decides
       from them (admission and Auto keep the costs above). The graph's stages per source frame (D3D12 timestamps): colour,
       upscaler, optical flow, the frame generation group and its first frame, RTX Video HDR, and "unstaged" = the graph's
       execution span minus those stages (queue waits such as a frame generation hand-off, and passes outside the marked
       stages). The held-frame route's D3D11 passes: the held-frame test and the flash test per tested frame (testMs above is
       their sum on a frame that runs both), and the hold compose per composed pair that carried line art / a whole (flash)
       hold / a masked hold (a pair counts in each it carried). stageSamples: source frames with a graph sample in the
       window. With PUSHMPC_STAGE_TIMING=1 pushcore also logs the "stage cost" line every 5 s (one at each close always). */
    double colorMsP50, colorMsP95, srMsP50, srMsP95, flowMsP50, flowMsP95;
    double fgBatchMsP50, fgBatchMsP95, fg1MsP50, fg1MsP95, videoHdrMsP50, videoHdrMsP95, unstagedMsP50, unstagedMsP95;
    double heldTestMsP50, heldTestMsP95, flashTestMsP50, flashTestMsP95;
    double composeLineMsP50, composeLineMsP95, composeFlashMsP50, composeFlashMsP95, composeMaskMsP50, composeMaskMsP95;
    uint32_t stageSamples;
    uint32_t stageReserved;
    /* Appended (P492, the VFG fast model block; present when the returned structSize >= PUSHCORE_STATS_SIZE_VFG_FAST; an older
       core returns a smaller structSize and leaves these as the caller set them): vfgFastLoaded 1 = this graph runs VFG and the
       engine loaded its per-pair fast model, so submit fgLevel 3 runs a pair on it (the full multiplier, a lower cost); 0 = no
       fast model (any other route, VFG Low, the engine declined it): level 3 is then the full group. fgFast: source pairs
       admitted on the fast model since open (also counted in fgFull). */
    uint32_t vfgFastLoaded;
    uint32_t vfgFastReserved;
    uint64_t fgFast;
    /* Appended (P663, the live multiplier block; present when the returned structSize >= PUSHCORE_STATS_SIZE_LIVE_MULT; an older
       core returns a smaller structSize and leaves it as the caller set it): liveMultiplierMax = the graph's built multiplier when
       this graph can change its multiplier live (no rebuild) for every k from 2 up to it, else 0; a live change to k is possible
       exactly when 2 <= k <= liveMultiplierMax (the core's own rule, liveMultiplierOk, is the one owner). */
    uint32_t liveMultiplierMax;
    uint32_t srLost;   /* the same block: 1 << PUSHCORE_CAP_* of the upscaler the running graph lost since it was built (it stopped while it played: the picture is
                          the plain resize), said from the next scene cut or seek on; 0 = none, and from every core before this word had its meaning */
    /* Appended (the span block; present when the returned structSize >= PUSHCORE_STATS_SIZE_SPANS; an older core returns a smaller structSize
       and leaves it as the caller set it): when each stage of the newest finished source frame ran, in one time for both queues. Measured
       only, nothing decides from it. spanFrame: the source frame (0-based, PushCoreFrame.sourceIndex); spanSubmit100ns: when it was submitted;
       spanSeen100ns: when the last of its results was read (every span lies between the two). spans: by begin; a span inside another one
       on the same queue is a part of it (fg1 and fgNext in fgBatch). The HDR curve's span covers the outputs of one poll and stands with the
       first one's frame. spanClockErrorMs: per queue, how far its clock's tie to QPC can be off (< 0 = not known): the graph's is
       calibrated (the largest step between two calibrations), the host's is bounded by the CPU times around its spans and by the fences that
       order them with the graph's; spanClockTied 1 = the
       graph's offset fits those bounds and is used for both. spanFrames: frames measured since open; spanOutside: their spans that began before the
       CPU issued them or ended after it saw the result by more than that error: 0, or the clocks are wrong. */
    uint64_t spanFrame;
    int64_t spanSubmit100ns, spanSeen100ns;
    double spanClockErrorMs[2];
    uint64_t spanFrames, spanOutside;
    uint32_t spanClockTied;
    uint32_t spanCount;
    PushCoreStageSpan spans[PUSHCORE_STAGE_SPANS];
    /* Appended (the account block; present when the returned structSize >= PUSHCORE_STATS_SIZE_ACCOUNT): the closed time account (QPC 100 ns)
       summed over every source frame whose GPU work was measured since open, shown in the span block or not. accountBusy: the union of
       each frame's work over both queues: every command list the graph submitted for it, its stages (they reach over the work of other
       runtimes between two lists) and the host queue's timed passes; accountGraphBusy: the graph's lists and stages alone; accountSpan:
       first begin to last end, so span - busy is waiting. */
    uint64_t accountFrames;
    int64_t accountSpan100ns, accountBusy100ns, accountGraphBusy100ns;
} PushCoreStats;
#define PUSHCORE_STATS_SIZE_M2C 144u        /* sizeof(PushCoreStats) before the deband fields (x64) */
#define PUSHCORE_STATS_SIZE_HUD_LOCK 480u   /* sizeof(PushCoreStats) up to implRun (x64): before the route block */
#define PUSHCORE_STATS_SIZE_ROUTE_COST 552u /* sizeof(PushCoreStats) up to routeCostReserved (x64): before the stage block */
#define PUSHCORE_STATS_SIZE_STAGE_COST 752u /* sizeof(PushCoreStats) up to stageReserved (x64): before the VFG fast block */
#define PUSHCORE_STATS_SIZE_VFG_FAST 768u   /* sizeof(PushCoreStats) up to fgFast (x64, P492): before the live multiplier block */
#define PUSHCORE_STATS_SIZE_LIVE_MULT 776u  /* sizeof(PushCoreStats) up to liveMultiplierReserved (x64, P663): before the span block */
#define PUSHCORE_STATS_SIZE_SPANS 1608u     /* sizeof(PushCoreStats) up to the span block's end (x64): before the account block */
#define PUSHCORE_STATS_SIZE_ACCOUNT 1640u   /* sizeof(PushCoreStats) with the account block (x64) */

/* Per-source-frame GPU timestamp sample (D3D12 queue timestamps; ms, < 0 = not measured). */
typedef struct PushCoreGpuTiming {
    uint64_t sourceFrameId;    /* graph source frame id (1-based submit sequence) */
    double colorMs, srMs, fgBatchMs, fg1Ms, graphMs;
    double nrMs, videoHdrMs;   /* ABI 3: Neural Rendering (NR, all layers) and RTX Video HDR */
    uint32_t pairMultiplier;   /* CAD-4b2 (appended within ABI 3; only takeGpuTimingsSized hands it out): the k its pair ran at, 0 = not known */
    uint32_t pairReserved;
    double busyMs, graphBusyMs; /* appended: this source frame's closed time account (PushCoreStats' account block, one frame of it): all our GPU work,
                                   and the graph's alone; < 0 = not measured. The sample is handed out once its account is closed. */
} PushCoreGpuTiming;
#define PUSHCORE_GPU_TIMING_SIZE_ABI3 64u /* the sample the ABI-3 takeGpuTimings writes: PushCoreGpuTiming up to videoHdrMs (x64) */

PUSHCORE_API uint32_t pushcore_abiVersion(void);
/* Creates the D3D12 device on `device`'s adapter, the interop fences, the graph (PushFPS playback
   configuration) and the egress. Slow (model load, tens of seconds the first time): call it from a
   worker thread. Returns NULL on failure; the reason is copied into errorBuffer (UTF-8). */
PUSHCORE_API PushCore* pushcore_open(const PushCoreConfig* config, const PushCoreStreamInfo* stream,
                                     ID3D11Device* device, char* errorBuffer, uint32_t errorBufferSize);
/* True when a new source frame can be submitted without PUSHCORE_BUSY. */
PUSHCORE_API int pushcore_canSubmit(PushCore* core);
/* Copies `texture`[arraySlice] (NV12/P010, on the open device) into the ingress ring on the
   immediate context, signals the shared fence and submits the frame to the graph. No CPU wait on
   the GPU. The caller may reuse or release its texture as soon as this returns. */
PUSHCORE_API int pushcore_submit(PushCore* core, ID3D11Texture2D* texture, uint32_t arraySlice,
                                 int64_t pts100ns, uint32_t flags);
/* ABI 2: as submit, with the presentation clock and the frame generation level the renderer wants for this pair
   (fgLevel; PushFPS's reduced groups when the full group cannot be presented in time). streamNow100ns = the
   renderer's stream time when called (INT64_MIN = clock not running: always the full group). */
typedef struct PushCoreSubmitTiming {
    uint32_t structSize;       /* sizeof(PushCoreSubmitTiming) */
    int64_t streamNow100ns;
    int64_t presentLead100ns; /* extra lead the presenter needs before a frame's time (draw + present), 100 ns */
    int32_t fgLevel;           /* 0 = full group, 1 = the 2X midpoint only (reduced group), 2 = no generated frame,
                                  3 (P477/P492) = the full group on the VFG fast model when PushCoreStats.vfgFastLoaded, else the full group;
                                  the renderer sets it from the late generated frames it observes */
    /* Filter route (additive; read only when structSize covers it, see pushcore_features PUSHCORE_FEATURE_DV_P5;
       callers built before it pass the smaller size and keep their behaviour):
       Dolby Vision profile 5 (IPT-PQ-C2) base layer of THIS source frame, as PushFPS's own player converts it
       (veyra::pipeline::DolbyVisionP5, built from the frame's RPU like DolbyVisionRpu.h buildDolbyVisionP5):
       per-component reshaping curve on {1, sqrt(x), x}, the RPU's ycc_to_rgb, and rgb_to_lms folded with the fixed
       HPE LMS->BT.2020 matrix. Applied on the GPU by the graph's YUV pass; the stream must be opened as PQ BT.2020.
       dvP5Active 0 = an ordinary frame. */
    uint32_t dvP5Active;
    float dvP5YccToRgb[9];
    float dvP5LmsToRgb[9];
    float dvP5Curve[9];        /* [component][term] */
    /* Appended (PUSHCORE_FEATURE_DV_P5_EXACT): the exact reshaping of THIS frame (piece-wise polynomial and MMR), in
       veyra::pipeline::DolbyVisionP5::exactCurve's layout ([component][59][4], see FramePacket.h); dvP5Exact 0 = the
       {1, sqrt(x), x} projection above */
    uint32_t dvP5Exact;
    float dvP5ExactCurve[3 * 59 * 4];
    /* Appended (CAD-4a; read only when structSize >= PUSHCORE_SUBMIT_TIMING_SIZE_PAIR_K, callers built before it send a smaller
       size and keep their behaviour): pairMultiplier = the frame generation multiplier per source frame for THIS frame's pair
       (the pair ENDING at this frame: the frames generated between the previous source frame and this one, measured in CAD-4a2);
       0 = none: the graph's running multiplier.
       The core runs it only when the graph can change its multiplier live (PushCoreStats.liveMultiplierMax: 2 <= k <= it), else
       the running one; pairs already queued keep the multiplier they were given with; a change keeps the cost windows per k */
    uint32_t pairMultiplier;
    uint32_t pairMultiplierReserved;
} PushCoreSubmitTiming;
#define PUSHCORE_SUBMIT_TIMING_SIZE_PAIR_K 2980u /* structSize covering pairMultiplier (x64; the struct before it was 2976) */
#define PUSHCORE_SUBMIT_TIMING_SIZE_V3 144u /* sizeof(PushCoreSubmitTiming) before the exact reshaping (x64) */
#define PUSHCORE_SUBMIT_TIMING_SIZE_V2 32u /* sizeof(PushCoreSubmitTiming) before the Dolby Vision block (x64) */
#define PUSHCORE_FEATURE_DV_P5 1u  /* pushcore_features(): submit2 applies the Dolby Vision profile 5 block above */
#define PUSHCORE_FEATURE_SR_FAMILY 2u  /* PushCoreSettings.srFamily is honoured */
#define PUSHCORE_FEATURE_DEBAND 4u     /* PushCoreSettings.deband / debandStrength and PushCoreStats.debandMs */
#define PUSHCORE_FEATURE_CUT_HOLD 8u   /* VFG scene-cut guard: adaptive GPU cut test, the pair's first real frame held */
#define PUSHCORE_FEATURE_CUT_COUNT 32u  /* PushCoreStats.cutGuardCuts */
#define PUSHCORE_FEATURE_HDR_PEAK 64u   /* PushCoreSettings.videoHdrPeak */
#define PUSHCORE_FEATURE_DV_P5_EXACT 128u /* PushCoreSubmitTiming.dvP5Exact / dvP5ExactCurve */
#define PUSHCORE_FEATURE_SUBTITLE_HOLD 256u /* PushCoreSettings.subtitleHold, PushCoreStats.subtitleHoldState/Pixels */
#define PUSHCORE_PIXELS_NOT_AVAILABLE 0xFFFFFFFFu /* PushCoreStats.subtitleHoldPixels: the running pass gives no count */
#define PUSHCORE_FEATURE_NVOF_FG 1024u /* PushCoreSettings.fgBackend = PUSHCORE_FG_NVOF, PUSHCORE_CAP_NVOF_FG */
#define PUSHCORE_FEATURE_HELD_FRAMES 2048u /* PushCoreSettings.heldFrames, PushCoreStats.held* */
#define PUSHCORE_FEATURE_ANIME_SR (1u << 18) /* srMethod PUSHCORE_SR_METHOD_PMML, PushCoreSettings.animeSrModel, PushCoreStats.animeSr*, PUSHCORE_CAP_ANIME_SR */
#define PUSHCORE_FEATURE_ANIME_HOLD (1u << 19) /* PushCoreSettings.animationMode / holdFlags, PushCoreStats.hold* / animClass */
#define PUSHCORE_FEATURE_VFG16 65536u /* NVIDIA VFG up to PUSHCORE_MAX_MULTIPLIER (16x; above 8x in the SDK timestep mode); older cores stop at 8x */
#define PUSHCORE_MAX_MULTIPLIER 16u
#define PUSHCORE_FEATURE_PUSHFLOW16 16384u /* PushFlow up to PUSHCORE_MAX_MULTIPLIER (flow once above 4x: one network run per pair, every subframe rebuilt from its grids); older cores stop at 4x */
#define PUSHCORE_FEATURE_HELIXSR (1u << 26) /* PUSHCORE_FG_HELIXFG, PUSHCORE_CAP_HELIX_FG / PUSHCORE_CAP_HLX_FSR4 */
#define PUSHCORE_FEATURE_TURING_DLSSG (1u << 17) /* PUSHCORE_FG_DLSSG on RTX 20 through the community port (Setup fetches it;
                                                    self-tested on the first DLSS-G open, unlock TuringDlssg); PUSHCORE_CAP_DLSSG says
                                                    whether it is usable on this card */
#define PUSHCORE_FEATURE_HUD_LOCK (1u << 27) /* PushCoreSettings.hudLock (0 / 1 / 2 Auto), PushCoreStats.hudLock* */
#define PUSHCORE_FEATURE_DRAIN (1u << 28)    /* pushcore_drain: a reload that drops nothing (the queued frames and outputs out first) */
#define PUSHCORE_FEATURE_QUICK_GRAPH (1u << 29) /* PUSHCORE_FLAG_QUICK_GRAPH and pushcore_routeHandover (the route waits for the full graph) */
#define PUSHCORE_FEATURE_ROUTE_STATE (1u << 30) /* pushcore_routeState / pushcore_routeAdopt (the gate across a reopen, one
                                                   instance alive at a time) and pushcore_routeReset (a new file) */
#define PUSHCORE_FEATURE_FLASH_ONLY (1u << 31) /* PushCoreSettings.heldFrames = PUSHCORE_HELD_FLASH_ONLY (Animation Off keeps
                                                  the live flash / impact hold, still shots only) */
/* pushcore_features() bits IN USE (one bit space; a branch adding a feature takes a free bit and updates this list):
   0-14, 16-31 (15 = 32768 is free). Taken last: DRAIN 1 << 28, QUICK_GRAPH 1 << 29, ROUTE_STATE 1 << 30, FLASH_ONLY 1 << 31.
   The PUSHCORE_FLAG_* values that carry their feature's value (WARMUP_GPU_ONLY 8192,
   QUICK_VSR 4096, QUICK_GRAPH 1 << 29) share this space; the older flags are 1, 2 and 4. */
#define PUSHCORE_FEATURE_SUBTITLE_HOLD_AUTO 512u /* PushCoreSettings.subtitleHold = 2: held only while burned-in text is found */
#define PUSHCORE_FEATURE_XEFG (1u << 20)    /* fgBackend = PUSHCORE_FG_XEFG, PUSHCORE_CAP_XEFG, PUSHCORE_SELFTEST_XEFG */
#define PUSHCORE_FEATURE_VPL_FI (1u << 21)  /* fgBackend = PUSHCORE_FG_VPL, PUSHCORE_CAP_VPL_FI, PUSHCORE_SELFTEST_VPL_FI */
#define PUSHCORE_FEATURE_XESS_SR (1u << 22) /* srMethod = PUSHCORE_SR_METHOD_XESS, PUSHCORE_CAP_XESS_SR, PUSHCORE_SELFTEST_XESS_SR */
#define PUSHCORE_FEATURE_IVSR (1u << 23)    /* srMethod = PUSHCORE_SR_METHOD_IVSR, PUSHCORE_CAP_IVSR, PUSHCORE_SELFTEST_IVSR */
#define PUSHCORE_FEATURE_ZLUDA_VSR (1u << 24) /* PUSHCORE_SR_METHOD_ZLUDA_VSR, PUSHCORE_CAP_ZLUDA_VSR, PUSHCORE_SELFTEST_ZLUDA_VSR (Vendor-AMD, G11) */
#define PUSHCORE_FEATURE_AMDGPU_EP (1u << 25) /* PushFlow on pmml takes AMD's AMDGPUExecutionProvider from Windows ML's EP catalog
                                                 (eps\amdgpu\ep.json written by Setup's pmml_winml_ep.exe; Vendor-AMD, G11) */
#define PUSHCORE_FEATURE_FG_METHODS 16u /* PushCoreSettings.fgBackend/fgTier/srMethod/cutGuard/activeArea/fgLite, the guard
                                           for every backend, non-NVIDIA GPUs, pushcore_capabilities, pushcore_pushFlowBench */
#define PUSHCORE_FEATURE_QUICK_VSR 4096u /* PUSHCORE_FLAG_QUICK_VSR and PushCoreStats.quickVsr (fast start, Route B) */
#define PUSHCORE_FEATURE_FAST_START 8192u /* pushcore_prewarm / prewarm2 / prewarmRelease and PUSHCORE_FLAG_WARMUP_GPU_ONLY */
PUSHCORE_API uint32_t pushcore_features(void); /* additive export; absent in older builds (= 0) */
/* The SECOND feature word (pushcore_features() has no free bit left but 15, promised to the NR dials). Additive export;
   absent in older builds (= 0). Bits in use: 0-3. */
#define PUSHCORE_FEATURE2_GRAIN 1u /* PushCoreSettings.grainRemoval / grainStrength */
#define PUSHCORE_FEATURE2_EABI 2u  /* PushCoreSettings.extMask block (PUSHCORE_EXT_*) and pushcore_settingsExtent() */
#define PUSHCORE_FEATURE2_NR_DIALS 4u /* PushCoreSettings.nrIntensity .. nrModel (PUSHCORE_EXT_NR_DIALS) */
#define PUSHCORE_FEATURE2_IMPL_PICK 8u /* PushCoreSettings.implPick (PUSHCORE_EXT_IMPL_PICK): an older core runs Auto's picks */
#define PUSHCORE_FEATURE2_DLSS_SR 16u /* srMethod PUSHCORE_SR_METHOD_DLSS, PUSHCORE_CAP_DLSS_SR */
#define PUSHCORE_FEATURE2_SDR_CURVE 32u /* PushCoreSettings.sdrCurveWhite .. sdrCurveAverage (PUSHCORE_EXT_SDR_CURVE) */
PUSHCORE_API uint32_t pushcore_features2(void);
/* Additive export (GetProcAddress; absent in older builds = nothing past PUSHCORE_SETTINGS_SIZE_GRAIN is read): the largest
   PushCoreSettings size this core reads; a field is honoured iff offsetof(field) + sizeof(field) <= this value. */
PUSHCORE_API uint32_t pushcore_settingsExtent(void);
/* Additive export (GetProcAddress; absent = the core has no HDR curve stage): the ids of Veyra's HDR curve presets this core
   applies (PushCoreSettings.hdrCurve), comma-separated, in Veyra's order, "Off" not listed. Writes a NUL-terminated list when
   `size` holds it (else ""); returns the size it needs, NUL included. */
PUSHCORE_API uint32_t pushcore_hdrCurvePresets(char* out, uint32_t size);

/* What this GPU and the installed runtime can run (PUSHCORE_FEATURE_FG_METHODS). No instance and no D3D12 device needed;
   only file and adapter checks. rootDir = the runtime root (as PushCoreConfig.pushfpsDir). */
#define PUSHCORE_FAMILY_UNKNOWN 0u
#define PUSHCORE_FAMILY_RTX50 1u
#define PUSHCORE_FAMILY_RTX40 2u
#define PUSHCORE_FAMILY_RTX30 3u
#define PUSHCORE_FAMILY_RTX20 4u
#define PUSHCORE_FAMILY_GTX 5u       /* NVIDIA without tensor cores (GTX 16 / 10 and older) */
#define PUSHCORE_FAMILY_RDNA4 6u     /* RX 9000 */
#define PUSHCORE_FAMILY_RDNA3 7u     /* RX 7000 */
#define PUSHCORE_FAMILY_RDNA2 8u     /* RX 6000 */
#define PUSHCORE_FAMILY_RDNA1 9u     /* RX 5000 */
#define PUSHCORE_FAMILY_AMD_OTHER 10u
#define PUSHCORE_FAMILY_INTEL 11u
#define PUSHCORE_FAMILY_OTHER 12u
#define PUSHCORE_CAP_VFG 0u          /* bit numbers of PushCoreCaps.available, index of PushCoreCaps.reason */
#define PUSHCORE_CAP_DLSSG 1u
#define PUSHCORE_CAP_PUSHFLOW 2u
#define PUSHCORE_CAP_FSR_FG 3u
#define PUSHCORE_CAP_FSR4_FG 4u
#define PUSHCORE_CAP_AMDFRC 5u
#define PUSHCORE_CAP_RTX_VSR 6u
#define PUSHCORE_CAP_VSR_FAMILIES 7u /* high bitrate / streaming styles */
#define PUSHCORE_CAP_FSR_SR 8u
#define PUSHCORE_CAP_NIS 9u
#define PUSHCORE_CAP_RTX_HDR 10u     /* RTX Video HDR */
#define PUSHCORE_CAP_NR 11u          /* DLSS 5 Neural Rendering: NVIDIA's NR runtimes, or the AMD ones (RX 9000 lmxxf, RX 7000 RedDuke) */
#define PUSHCORE_CAP_DLSSG_LITE 12u
#define PUSHCORE_CAP_NVOF_FG 13u     /* PUSHCORE_FG_NVOF: NVOFA + this build's NVOF support + the FidelityFX files */
#define PUSHCORE_CAP_XEFG 14u        /* PUSHCORE_FG_XEFG: Intel GPU (else forced on), the pinned Intel-signed libxess_fg.dll + libxell.dll,
                                        the self-test passed on this adapter + driver (SelfTest\XessFg) */
#define PUSHCORE_CAP_VPL_FI 15u      /* PUSHCORE_FG_VPL: Intel GPU + this build links libvpl + the self-test passed (SelfTest\VplFi); when
                                        available, reason[] holds "gate passed ..." (the default-on gate) or "candidate ..." */
#define PUSHCORE_CAP_XESS_SR 16u     /* PUSHCORE_SR_METHOD_XESS: Intel GPU (else forced on), the pinned Intel-signed libxess.dll, this
                                        build's provider slot, the self-test passed (SelfTest\XessSr); available: reason[] = "ms4k=.." */
#define PUSHCORE_CAP_IVSR 17u        /* PUSHCORE_SR_METHOD_IVSR: Intel GPU + the self-test passed (SelfTest\IntelVsr); when available,
                                        reason[] holds the measured cost ("ms4k=..") */
#define PUSHCORE_CAP_ZLUDA_VSR 18u   /* PUSHCORE_SR_METHOD_ZLUDA_VSR: AMD RX 7000 / 9000, HIP + ZLUDA + nvngx_vsr.dll + the worker, self-test passed */
/* Self-test id (one global bit space with the pushcore_selfTest export of PUSHCORE_FEATURE_XEFG / XESS_SR; report key
   "zludavsr", registered in PushCoreGpu.cpp, calls pushmpc::zludaVsrSelfTestNow): the ZludaVsr self-test, synchronously */
#define PUSHCORE_SELFTEST_ZLUDA_VSR 32u
#define PUSHCORE_CAP_HELIX_FG 19u    /* PUSHCORE_FG_HELIXFG: the HelixSR files + its self-test pending or passed (unlock HelixFg) */
#define PUSHCORE_CAP_HLX_FSR4 20u    /* FSR upscaling runs HelixSR's HLX FSR 4 (AMD's FSR 4 network as compute shaders) here: RX 5000 and
                                        older Radeons (Full), GTX 16 / 10 (Lite), after its self-test (unlock HlxFsr4); else FSR 3.1 */
#define PUSHCORE_CAP_ANIME_SR 21u     /* PUSHCORE_FEATURE_ANIME_SR: pmml's runtime (TensorRT-RTX or DirectML) + the anime models */
#define PUSHCORE_SELFTEST_ANIME_SR 256u /* self-test id: the chosen anime upscaler on a synthetic picture (pushmpc::animeSrSelfTest) */
#define PUSHCORE_CAP_DLSS_SR 22u     /* PUSHCORE_SR_METHOD_DLSS: an NVIDIA RTX card + nvngx_dlss.dll in the runtime */
#define PUSHCORE_CAP_COUNT 23u       /* highest index + 1 (22 = PUSHCORE_CAP_DLSS_SR); PushCoreCaps.reason[] has this many rows */
typedef struct PushCoreCaps {
    uint32_t structSize;       /* sizeof(PushCoreCaps) */
    uint32_t vendorId, deviceId;
    uint32_t family;           /* PUSHCORE_FAMILY_* */
    uint64_t adapterLuid;
    uint64_t dedicatedVideoMemory;
    uint32_t available;        /* bit PUSHCORE_CAP_* set = the GPU can run it and its files are installed */
    uint32_t hardware;         /* bit set = the GPU can run it (files aside) */
    char adapter[128];         /* UTF-8 adapter name */
    char reason[PUSHCORE_CAP_COUNT][96]; /* UTF-8: why a capability is not available (empty when it is) */
    char nrRuntime[48];        /* the Neural Rendering runtime that would run ("NVIDIA 310.8.0", "lmxxf (RX 9000)", ...) */
} PushCoreCaps;
/* adapterLuid 0 = the first hardware adapter in DXGI's high-performance order */
PUSHCORE_API int pushcore_capabilities(uint64_t adapterLuid, const wchar_t* rootDir, PushCoreCaps* out);

/* PushFlow's speed on this GPU (a port of PushFPS's PushFlowBench): per tier (Fast, Balanced, Quality) the GPU time of
   the first generated frame of a pair (pack + network + rebuild) and of each further one (time-only pack + network +
   rebuild), at the given output size, from D3D12 timestamps on synthetic frames. Several seconds of full GPU load:
   run it once per card and keep the result (the filter stores it in HKCU\Software\PushMPC\Learned). */
typedef struct PushCoreFlowBench {
    uint32_t structSize;       /* sizeof(PushCoreFlowBench) */
    uint32_t width, height;    /* in: the frame size to measure (the output size PushFlow would run at) */
    uint32_t pairs;            /* in: measured pairs per tier (0 = 12) */
    uint32_t tierMask;         /* in: bit per tier to measure (0 = all three) */
    double firstMsP50[3], firstMsP95[3]; /* out, per tier; < 0 = the tier did not run */
    double nextMsP50[3], nextMsP95[3];
    double initMs[3];
    char adapter[128];         /* out */
    char note[256];            /* out: model / precision per tier, or why it failed */
    /* Appended (PUSHCORE_FEATURE_PUSHFLOW16; written only when structSize covers it): per tier the GPU time of a frame
       rebuilt from the grids alone, as flow once makes every frame of a pair above 4x but the first; < 0 = not measured
       (the model has no grids, or the tier did not run) */
    double rebuildMsP50[3], rebuildMsP95[3];
} PushCoreFlowBench;
PUSHCORE_API int pushcore_pushFlowBench(uint64_t adapterLuid, const wchar_t* rootDir, PushCoreFlowBench* io);
/* Fast start (PushMPC 1.0, additive export, found with GetProcAddress): prepares, on a background thread, what every open on
   this adapter needs first and the first open in a process pays for: the D3D12 device and, on NVIDIA, CUDA with the
   device's primary context (VFG). Returns at once. The references are dropped when the next pushcore_open succeeds, or
   after 30 s. adapterLuid 0 = the first hardware adapter in DXGI's high-performance order. */
PUSHCORE_API int pushcore_prewarm(uint64_t adapterLuid);
typedef int (*PushCorePrewarmFn)(uint64_t);
/* As pushcore_prewarm, plus the NGX core when these settings need one (RTX VSR, Neural Rendering, RTX Video HDR; not for DLSS-G):
   it is initialised on the prewarm thread, outside the graph lock, and kept in the process-wide cache under the key the
   graph builds; the next graph that needs it waits for it instead of initialising a second one. config gives the runtime
   root (pushfpsDir / runtimeDir) exactly as pushcore_open gets it. Additive export (GetProcAddress). */
PUSHCORE_API int pushcore_prewarm2(const PushCoreConfig* config, const PushCoreSettings* settings, uint64_t adapterLuid);
typedef int (*PushCorePrewarm2Fn)(const PushCoreConfig*, const PushCoreSettings*, uint64_t);
/* Drops what pushcore_prewarm holds at once (its thread then ends): the filter calls it when it is destroyed, so nothing
   of PushMPC stays active once no player uses it. */
PUSHCORE_API int pushcore_prewarmRelease(void);
typedef int (*PushCorePrewarmReleaseFn)(void);
/* Vendor self-tests (additive export; PUSHCORE_FEATURE_XEFG / VPL_FI / XESS_SR / IVSR). which = PUSHCORE_SELFTEST_* bits (one
   global bit space for every method that has a self-test); flags = PUSHCORE_SELFTEST_FLAG_*. adapterLuid 0 = the first hardware
   adapter (FLAG_WARP: Windows' software adapter, for CI); rootDir = the runtime root (NULL = pushcore's folder). report = one
   JSON object (UTF-8): "adapter", "driver", "features", per asked-for test "<key>": its verdict line ("pass; ..." / "fail: ..."
   / "unavailable: ...") and "<key>.<name>" fields with its numbers. Keys: xefg, xesssr, ivsr, vplfi, bridge, zludavsr, animesr. PUSHCORE_OK =
   every asked-for test passed. FLAG_RECORD writes each hardware result into HKCU\Software\PushMPC\SelfTest\<unlock name>
   (keyed vendor:device:driver), which pushcore_capabilities reads; capabilities also runs a missing test itself (Auto). */
#define PUSHCORE_SELFTEST_XEFG 1u
#define PUSHCORE_SELFTEST_XESS_SR 2u
#define PUSHCORE_SELFTEST_IVSR 4u
#define PUSHCORE_SELFTEST_VPL_FI 8u
#define PUSHCORE_SELFTEST_BRIDGE 16u   /* the D3D11 <-> D3D12 bridge round trip (pixels compared) */
#define PUSHCORE_SELFTEST_FSR_SR 512u  /* "fsrsr": the FSR upscaler in the upscaler probe, single-frame and temporal (numbers) */
#define PUSHCORE_SELFTEST_FLAG_WARP 1u
#define PUSHCORE_SELFTEST_FLAG_RECORD 2u
PUSHCORE_API int pushcore_selfTest(uint64_t adapterLuid, const wchar_t* rootDir, uint32_t which, uint32_t flags, char* report, uint32_t reportSize);
typedef int (*PushCoreSelfTestFn)(uint64_t, const wchar_t*, uint32_t, uint32_t, char*, uint32_t);
typedef int (*PushCoreCapabilitiesFn)(uint64_t, const wchar_t*, PushCoreCaps*);
typedef int (*PushCoreFlowBenchFn)(uint64_t, const wchar_t*, PushCoreFlowBench*);
PUSHCORE_API int pushcore_submit2(PushCore* core, ID3D11Texture2D* texture, uint32_t arraySlice,
                                  int64_t pts100ns, uint32_t flags, const PushCoreSubmitTiming* timing);
/* Hands out up to `capacity` finished frames in presentation order. Waits up to timeoutMs (0 = none)
   for at least one. Never reads pixels back. */
PUSHCORE_API int pushcore_poll(PushCore* core, PushCoreFrame* frames, uint32_t capacity, uint32_t* count,
                               uint32_t timeoutMs);
/* Returns a frame. With `context` non-NULL pushcore signals its release fence on that context
   (call right after recording the draw that read the texture); NULL = the frame was not drawn. */
PUSHCORE_API int pushcore_presented(PushCore* core, uint64_t lease, ID3D11DeviceContext* context);
/* Re-reads the saved chain session and rebuilds the graph. All leases must be returned first
   (else PUSHCORE_BUSY). The next submit must carry PUSHCORE_SUBMIT_DISCONTINUITY. */
PUSHCORE_API int pushcore_reload(PushCore* core);
PUSHCORE_API int pushcore_applySettings(PushCore* core); /* M2c: see PushCoreApi::applySettings */
PUSHCORE_API int pushcore_setSettings(PushCore* core, const PushCoreSettings* settings); /* ABI 3: see PushCoreApi */
PUSHCORE_API int pushcore_importChainSession(const wchar_t* dataDir, PushCoreSettings* out, char* errorBuffer, uint32_t errorBufferSize);
/* Drops everything queued (seek/flush). All leases must be returned first (else PUSHCORE_BUSY). */
PUSHCORE_API int pushcore_flush(PushCore* core);
/* PUSHCORE_FEATURE_DRAIN (an additive export: GetProcAddress "pushcore_drain"; not in PushCoreApi). A reload drops what
   pushcore still holds: the queued source frames (the held-frame route's look-ahead, the flash test's two frames) and
   the outputs not handed out yet. on = 1 before a reload: the queued frames go to the graph now, as they are; no new
   source frame is taken (canSubmit 0, submit PUSHCORE_BUSY) until the reload, a flush, a close or on = 0. Returns
   PUSHCORE_OK once nothing is left to hand out (PushCoreStats.pendingFrames 0: the reload then drops nothing),
   PUSHCORE_BUSY while outputs are still to come (poll and present them, then call again). on = 0: the drain ends
   without a reload (source frames are taken again); PUSHCORE_OK. */
PUSHCORE_API int pushcore_drain(PushCore* core, uint32_t on);
typedef int (*PushCoreDrainFn)(PushCore* core, uint32_t on);
/* TEST ONLY (an additive export: GetProcAddress "pushcore_testOptions"; not in PushCoreApi, no host calls it): what a test run switches off or pins,
   for the process, handed over before the first open. Options NULL, or a structSize below this one: PUSHCORE_ERROR, nothing taken. */
#define PUSHCORE_TEST_NO_BUDGET 1u     /* the source repair admits every span, the hold compose sheds no extra */
#define PUSHCORE_TEST_NO_IDLE 2u       /* a gap between two submits is no pause (a loaded PC changes no plan); the caller ends the stream with pushcore_drain */
#define PUSHCORE_TEST_NO_VETOES 4u     /* every wholly held frame is planned whole on its own pair, also across a cut */
#define PUSHCORE_TEST_NO_LAY_IN 8u     /* the source repair plans and lays nothing in */
#define PUSHCORE_TEST_GRAIN_LEVELS 16u /* the grain merge takes grainLevels (noise deviations in 10-bit codes, bands 64-192..704-940) instead of the meter's */
typedef struct PushCoreTestOptions { uint32_t structSize, flags; double grainLevels[6]; } PushCoreTestOptions;
PUSHCORE_API int pushcore_testOptions(const PushCoreTestOptions* options);
typedef int (*PushCoreTestOptionsFn)(const PushCoreTestOptions* options);
/* PUSHCORE_FEATURE_QUICK_GRAPH (an additive export: GetProcAddress "pushcore_routeHandover"; not in PushCoreApi). The
   held-frame route at the quick-start handover. quick = the instance opened with PUSHCORE_FLAG_QUICK_GRAPH; both
   instances must come from this DLL, and the caller serialises the call with every other call on both (as always).
   full non-NULL, before full's first submit: full takes quick's route gate (Animation Auto's evidence of held drawings:
   its window, its open run, its open / closed state), so the full graph re-times from its first frame when the evidence
   already says so, instead of measuring again (48 frames at least). From there it is full's own gate: a flush keeps it,
   as the gate always has (only its open run breaks); a new instance starts empty. full NULL: no full graph comes (it did not open, or it
   refused its first frame): quick stops being the quick graph, and its route arms by its own evidence from here (the
   source repair stays off on it until a rebuild). PUSHCORE_OK; PUSHCORE_ERROR for a NULL quick or quick == full. */
PUSHCORE_API int pushcore_routeHandover(PushCore* quick, PushCore* full);
typedef int (*PushCoreRouteHandoverFn)(PushCore* quick, PushCore* full);
/* PUSHCORE_FEATURE_ROUTE_STATE (additive exports, GetProcAddress; not in PushCoreApi).
   pushcore_routeState: the route gate's state (what pushcore_routeHandover carries) into the host's buffer, so a host
   that closes an instance before it opens the next one for THE SAME FILE (PushMPC's mpv: the content re-decide reopens
   the quick graph) can hand it on with one instance alive at a time. A versioned, size-checked blob of at most
   PUSHCORE_ROUTE_STATE_MAX bytes; *size = its length. PUSHCORE_OK, or PUSHCORE_ERROR when capacity is too small
   (*size says how much is needed) or an argument is NULL.
   pushcore_routeAdopt: before the instance's first submit, it takes such a blob as its gate (as pushcore_routeHandover
   would). PUSHCORE_OK; PUSHCORE_ERROR for a blob it does not understand (another version, another window, damaged):
   the gate is then unchanged (it measures afresh).
   pushcore_routeReset: A NEW FILE on this instance (a warm instance reused through pushcore_flush): the route's
   measurements of the file before (the gate's evidence, the partial-repair evidence, the held share) start from zero,
   so every decision comes from this video. A seek is pushcore_flush alone: the gate keeps its evidence (its open run
   breaks). Hosts call it only when they know a new file began; PUSHCORE_OK. */
#define PUSHCORE_ROUTE_STATE_MAX 256u
PUSHCORE_API int pushcore_routeState(PushCore* core, void* buffer, uint32_t capacity, uint32_t* size);
PUSHCORE_API int pushcore_routeAdopt(PushCore* core, const void* buffer, uint32_t size);
/* Seamless swap, NVIDIA native video upscaler hand-over (additive exports, GetProcAddress; not in PushCoreApi). The caller
   serialises them with every other call on the instance (as always).
   pushcore_release_video_sr: the OLD (parked, no longer submitting) instance releases its native NGX video upscaler after a
   wait on its own queue. 1 released, 0 nothing to release, < 0 error.
   pushcore_upgrade_video_sr: the NEW instance, running Video Effects because the native upscaler's create key was taken,
   creates the native one on a worker (its own command list) and switches at the next frame boundary once one check
   evaluation succeeds. 1 scheduled, 0 not applicable, < 0 failed (stays on Video Effects). Non-blocking. */
PUSHCORE_API int pushcore_release_video_sr(PushCore* core);
PUSHCORE_API int pushcore_upgrade_video_sr(PushCore* core);
typedef int (*PushCoreVideoSrHandoverFn)(PushCore* core);
/* P273 (additive export): call with 1 right before the seamless swap's pushcore_open and with 0 right after it, on the
   same thread. The new instance then creates no native NGX video upscaler when a running instance on the device holds one
   on the same texture format: it runs the plain resize until pushcore_release_video_sr on the old instance (hands the live
   feature over, returns 1) and pushcore_upgrade_video_sr on the new one (adopts it, returns 1; with nothing handed over it
   creates one live on a worker). */
PUSHCORE_API int pushcore_video_sr_share_next_open(int on);
typedef int (*PushCoreVideoSrShareFn)(int on);
/* P290 (additive export): call with 1 right before the seamless swap's pushcore_open and with 0 right after it, on the same
   thread. That open's warm-up runs light next to the playing graph: the seed group only, no frame-generation groups (they
   run after the handover's reset). Env PUSHMPC_SWAP_WARMUP=reduced (frame-generation groups midpoint only) or =full (as
   a cold start) picks the other warm-ups. Cold starts, plain reloads and quick starts are unchanged. */
PUSHCORE_API int pushcore_swap_next_open(int on);
PUSHCORE_API int pushcore_routeReset(PushCore* core);
typedef int (*PushCoreRouteStateFn)(PushCore* core, void* buffer, uint32_t capacity, uint32_t* size);
typedef int (*PushCoreRouteAdoptFn)(PushCore* core, const void* buffer, uint32_t size);
typedef int (*PushCoreRouteResetFn)(PushCore* core);
PUSHCORE_API int pushcore_outputInfo(PushCore* core, PushCoreOutputInfo* info);
PUSHCORE_API int pushcore_stats(PushCore* core, PushCoreStats* stats);
/* Drains collected GPU timestamp samples (oldest first). takeGpuTimings: PUSHCORE_GPU_TIMING_SIZE_ABI3-byte samples (callers built
   before CAD-4b3); takeGpuTimingsSized: sampleSize-byte samples (sizeof(PushCoreGpuTiming) as the caller knows it, at least 64). */
PUSHCORE_API int pushcore_takeGpuTimings(PushCore* core, PushCoreGpuTiming* samples, uint32_t capacity, uint32_t* count);
PUSHCORE_API int pushcore_takeGpuTimingsSized(PushCore* core, void* samples, uint32_t sampleSize, uint32_t capacity, uint32_t* count);
/* Last error, UTF-8, owned by the instance, valid until the next call on it. */
PUSHCORE_API const char* pushcore_lastError(PushCore* core);
/* Waits for the GPU, releases everything. All leases are invalid afterwards. */
PUSHCORE_API void pushcore_close(PushCore* core);

/* One GetProcAddress for loaders: pushcore_getApi(PUSHCORE_ABI_VERSION). */
typedef struct PushCoreApi {
    uint32_t structSize, abiVersion;
    uint32_t (*abiVersionFn)(void);
    PushCore* (*open)(const PushCoreConfig*, const PushCoreStreamInfo*, ID3D11Device*, char*, uint32_t);
    int (*canSubmit)(PushCore*);
    int (*submit)(PushCore*, ID3D11Texture2D*, uint32_t, int64_t, uint32_t);
    int (*poll)(PushCore*, PushCoreFrame*, uint32_t, uint32_t*, uint32_t);
    int (*presented)(PushCore*, uint64_t, ID3D11DeviceContext*);
    int (*reload)(PushCore*);
    int (*flush)(PushCore*);
    int (*outputInfo)(PushCore*, PushCoreOutputInfo*);
    int (*stats)(PushCore*, PushCoreStats*);
    int (*takeGpuTimingsAbi3)(PushCore*, PushCoreGpuTiming*, uint32_t, uint32_t*);   /* 64-byte samples (renamed CAD-4b3: callers use takeGpuTimingsSized) */
    const char* (*lastError)(PushCore*);
    void (*close)(PushCore*);
    int (*submit2)(PushCore*, ID3D11Texture2D*, uint32_t, int64_t, uint32_t, const PushCoreSubmitTiming*); /* ABI 2 */
    /* M2c (additive; check structSize): re-reads the saved settings and applies them to the running graph when
       PushFPS itself would (EnhanceGraph::applySettings: colour, sharpening and other live parameters), without a
       rebuild, a drain or a history reset; frames may stay leased. PUSHCORE_OK = applied (or nothing on the GPU
       changed), PUSHCORE_NEEDS_REBUILD = use reload. */
    int (*applySettings)(PushCore*);
    /* ABI 3: replaces the PushCoreSettings the next applySettings / reload uses (copied; NULL = back to the chain
       session in dataDir). Nothing changes on the GPU until then. */
    int (*setSettings)(PushCore*, const PushCoreSettings*);
    /* ABI 3: reads a PushFPS chain session (chain-session.v1 in dataDir, read-only, with PushFPS's own store) and maps
       its active configuration onto PushCoreSettings (sr/srQuality/srTarget/multiplier (0 = frame generation off)/
       vfgQuality/nr/nrTone/nrStructure/videoHdr). No instance needed. PUSHCORE_OK or PUSHCORE_ERROR + errorBuffer. */
    int (*importChainSession)(const wchar_t* dataDir, PushCoreSettings* out, char* errorBuffer, uint32_t errorBufferSize);
    int (*takeGpuTimingsSized)(PushCore*, void*, uint32_t sampleSize, uint32_t capacity, uint32_t*); /* CAD-4b3 (appended; check structSize) */
} PushCoreApi;
typedef const PushCoreApi* (*PushCoreGetApiFn)(uint32_t abiVersion);
PUSHCORE_API const PushCoreApi* pushcore_getApi(uint32_t abiVersion);

#ifdef __cplusplus
}
#endif

#ifdef __cplusplus
#include <cstddef>
namespace pushmpc::eabi {
// The E-ABI wire layout: the extMask bits whose field lies inside the caller's struct (a caller with a partial block gets
// nothing past its size). What the bits resolve to is a rule: logic/settings/eabi_rules.h.
inline uint32_t ClampMask(uint32_t mask, uint32_t structSize) {
    struct Bit { uint32_t bit; size_t end; };
    static const Bit bits[] = {
        {PUSHCORE_EXT_VFG_FLOW, offsetof(PushCoreSettings, vfgFlowRes) + 4}, {PUSHCORE_EXT_VFG_HIGH_FLOW, offsetof(PushCoreSettings, vfgHighFlowRes) + 4},
        {PUSHCORE_EXT_VFG_MIXED, offsetof(PushCoreSettings, vfgMixed) + 4}, {PUSHCORE_EXT_VSR_STRENGTH, offsetof(PushCoreSettings, vsrStrength) + 4},
        {PUSHCORE_EXT_SMART_SR, offsetof(PushCoreSettings, smartSr) + 4}, {PUSHCORE_EXT_DEBLUR, offsetof(PushCoreSettings, deblur) + 4},
        {PUSHCORE_EXT_FSR_RCAS, offsetof(PushCoreSettings, fsrSharpness) + 4}, {PUSHCORE_EXT_NIS_SHARP, offsetof(PushCoreSettings, nisSharpness) + 4},
        {PUSHCORE_EXT_FG_GUARDS, offsetof(PushCoreSettings, fgGuards) + 4}, {PUSHCORE_EXT_HUD_PROTECT, offsetof(PushCoreSettings, hudProtect) + 4},
        {PUSHCORE_EXT_VIDEO_DENOISE, offsetof(PushCoreSettings, videoDenoise) + 4},
        {PUSHCORE_EXT_IMPL_PICK, offsetof(PushCoreSettings, implPick) + 4}, {PUSHCORE_EXT_NR_DIALS, offsetof(PushCoreSettings, nrModel) + 4},
        {PUSHCORE_EXT_NR_HDR_PROTECT, offsetof(PushCoreSettings, nrHdrProtect) + 4}, {PUSHCORE_EXT_HDR_CURVE, offsetof(PushCoreSettings, hdrCurvePeakNits) + 4},
        {PUSHCORE_EXT_FLOW_QUALITY, offsetof(PushCoreSettings, flowQuality) + 4}, {PUSHCORE_EXT_FLOW_GRID, offsetof(PushCoreSettings, nvidiaFlowGrid) + 4},
        {PUSHCORE_EXT_FLOW_HALF, offsetof(PushCoreSettings, amdFlowHalfRes) + 4}, {PUSHCORE_EXT_VFG_FAST, offsetof(PushCoreSettings, vfgFast) + 4},
        {PUSHCORE_EXT_BUDGET_SHARE, offsetof(PushCoreSettings, budgetShare) + 4},
        {PUSHCORE_EXT_SDR_CURVE, offsetof(PushCoreSettings, sdrCurveAverage) + 4}};
    if (structSize < offsetof(PushCoreSettings, extMask) + 4) return 0;
    uint32_t out = 0;
    for (const Bit& b : bits) if ((mask & b.bit) && b.end <= structSize) out |= b.bit;
    return out;
}
}  // namespace pushmpc::eabi
#endif

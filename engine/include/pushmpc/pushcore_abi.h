#pragma once
/* pushcore.dll: PushFPS's enhancement graph (RTX Video SR, NVIDIA VFG and the rest of the saved
 * chain) as a GPU-in, GPU-out service for a D3D11 video renderer (the MPC-VR fork).
 *
 * C ABI only: plain structs, opaque handles and COM pointers. No STL object, CRT heap block or
 * FILE* crosses this boundary (both sides link the static CRT, /MT).
 *
 * Threading: one PushCore is not thread-safe. Serialise all calls on one instance (the caller's
 * bridge holds a lock). pushcore records D3D11 work on the device's immediate context
 * (ingress copy, fence signals/waits). When other threads use the same context, the D3D11 device must be
 * multithread-protected (ID3D10Multithread::SetMultithreadProtected(TRUE), which MPC-VR and FFmpeg's D3D11VA set),
 * or pushcore gets the lock those threads take round it (PushCoreConfig.lockPlayer). It then takes it itself, round
 * its own recordings alone: never while it waits, builds or runs the graph. The caller does not hold that lock when
 * it calls pushcore, whose work may stand on another thread that needs it.
 *
 * Frame flow:
 *   canSubmit -> submit(texture, slice, pts)      (decoder thread, no CPU wait)
 *   poll -> frames in presentation order, each with a D3D11 texture and a fence to wait
 *   caller: ID3D11DeviceContext4::Wait(frame.readyFence, frame.readyValue); draw frame.texture
 *   presented(lease, context)  (after the draw; `context` is the device's immediate one, where the release fence is signalled. NULL: not drawn)
 * Frames must be returned with presented in the order poll handed them out.
 * A source frame can only be submitted once the outputs of the source frame two before it have
 * been returned (the graph has two real-frame slots, by design parity with PushFPS).
 */
#include <stdint.h>
#include "abi_rules.h"   /* pmAgree, pmTake, pmGive, pmGiveAt */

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

/* The two numbers of this interface (the filter, the hosts and the core are updated one by one). A side speaks every number from
   PUSHCORE_OLDEST to PUSHCORE_NOW; a pair works at the lower NOW when that is in both ranges, else it is not used, in words (abi_rules.h
   pmAgree, platform/core/loader.h). NOW goes up by one with every addition, OLDEST only when something is taken away or changes meaning.
   For ever: the one export pushcore_getApi, and the first 8 bytes of every struct here. Every struct starts with structSize, the caller's
   size, and grows at its end only; the core reads no more of it (pmTake: the rest is 0) and writes no more into it (pmGive: the caller zeroes
   its struct first). An array states its element size in the call. A null function = this core does not have it.
   1: the table up to selfTest. 2: the functions up to testOptions. 3: ending. 4: account, accountNote; the settings' srExtra and areas.
   5: PUSHCORE_EXT_GRAIN_BACK; testOptions takes grainLikeness, score. 6: the timing sample's subtitleMs, subtitleInFgMs.
   7: the config's lockPlayer, unlockPlayer, playerLock (PUSHCORE_LOCKS_ITSELF: from that number on; a caller holds its lock round every call of an older core).
   8: the settings' colourVision, the output info's recoloured. 9: the submit timing's ahead, filmTime100ns; takeGuardPairs. */
#define PUSHCORE_NOW 9u
#define PUSHCORE_LOCKS_ITSELF 7u
#define PUSHCORE_RECOLOURS 8u   /* from that number on a core has Colour vision assist */
#define PUSHCORE_OLDEST 1u

typedef struct PushCore PushCore; /* opaque */

/* Return codes */
#define PUSHCORE_OK 0
#define PUSHCORE_BUSY 1      /* not now: return outputs (presented) or poll first, then retry */
#define PUSHCORE_ERROR (-1)  /* see lastError; the instance should be closed */
#define PUSHCORE_NEEDS_REBUILD 2 /* applySettings: the new settings change the graph; call reload */
#define PUSHCORE_DEVICE_LOST (-2) /* the D3D12 or the D3D11 device was removed/reset (TDR): close the instance;
                                     the caller's D3D11 device is probably gone too (lastError has the reason) */

/* Input formats (the D3D11 texture's DXGI format must match) */
#define PUSHCORE_INPUT_NV12 0u /* DXGI_FORMAT_NV12 */
#define PUSHCORE_INPUT_P010 1u /* DXGI_FORMAT_P010; a P016 texture is refused */

/* Config flags */
#define PUSHCORE_FLAG_EGRESS_COPY 1u /* force the fallback egress (one D3D12 copy per output into a shared ring) */
#define PUSHCORE_FLAG_NO_WARMUP   2u /* skip the warm-up frames open runs through the graph (first-frame stalls) */
#define PUSHCORE_FLAG_NO_WARM_CACHE 4u /* do not keep the NGX core (and its D3D12 device) alive for the next instance */
/* Fast start */
#define PUSHCORE_FLAG_WARMUP_GPU_ONLY 8192u /* the warm-up never uses the D3D11 immediate context
                                            (it is busy on the caller's other threads, e.g. mpv's decoder): the ingress slots
                                            go into the graph as they are, so open can run on a worker thread
                                            without the caller's context lock */
#define PUSHCORE_FLAG_QUICK_VSR 4096u /* for the quick-start graph: when the settings upscale on
                                         an NVIDIA GPU and the driver's RTX Video Super Resolution answers a check through the
                                         D3D11 video processor (NVIDIA's stream extension; no NGX, ready in milliseconds),
                                         the source is scaled to the SR target size by it in the ingress and the graph's own
                                         SR stage is off; otherwise the given settings run unchanged (e.g. NVIDIA Image
                                         Scaling). PushCoreStats.quickVsr / OutputInfo.description say which. */
#define PUSHCORE_FLAG_QUICK_GRAPH (1u << 29) /* this instance is the quick-start graph. The held-frame (animation) route
                                         never arms on it (no re-timing queue look-ahead, no source repair, no hold compose
                                         of held drawings; Animation On included): its gate only measures, and the full
                                         graph takes that evidence at the handover (routeHandover). The live flash /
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
    uint32_t callerNow;        /* the caller's PUSHCORE_NOW */
    const wchar_t* pushfpsDir; /* PushFPS folder (shaders, runtime, runtime_local). NULL = pushcore.dll's folder */
    const wchar_t* dataDir;    /* folder with chain-session.v1. NULL = <pushfpsDir>\runtime_local\user-data-2.0.0;
                                  L"" = built-in defaults */
    const wchar_t* runtimeDir; /* NVIDIA runtimes. NULL = PushFPS's own rule (<pushfpsDir>\runtime\experimental) */
    const wchar_t* logFile;    /* PushFPS engine log file. NULL = no file log */
    int32_t sr, fg;            /* overrides on the saved chain: -1 keep, 0 off, 1 on */
    int32_t multiplier;        /* -1 keep, else 2..PUSHCORE_MAX_MULTIPLIER */
    int32_t vfgQuality;        /* -1 keep */
    uint32_t flags;            /* PUSHCORE_FLAG_* */
    const wchar_t* shaderDir;  /* compiled shaders (*.dxil). NULL = those beside pushcore.dll, else <pushfpsDir>\shaders */
    const struct PushCoreSettings* settings; /* NULL = the saved PushFPS chain session in dataDir */
    /* the player's lock on the device's immediate context, called with playerLock from whichever thread is at work in the core; both or
       neither. It need not nest. Used until close: what they reach lives as long */
    void (*lockPlayer)(void* playerLock);
    void (*unlockPlayer)(void* playerLock);
    void* playerLock;
} PushCoreConfig;

/* PushMPC's settings, already resolved (the caller decides "Auto"). pushcore builds PushFPS's EnhancementSettings
   from a fresh PushFPS install's defaults, then sets exactly the fields PushFPS's simple video page (WatchPage.qml:
   smoother / sharper / Neural Rendering / SDR to HDR) sets for its switches, plus these values. */
#define PUSHCORE_SETTINGS_PUSHMPC 0u    /* the values below */
#define PUSHCORE_SR_TARGET_1440P 0u     /* veyra::pipeline::SrTarget values */
#define PUSHCORE_SR_TARGET_4K 1u
#define PUSHCORE_SR_TARGET_5K 3u
#define PUSHCORE_AREAS 4u               /* the most boxes of PushCoreSettings.areas */
typedef struct PushCoreSettings {
    uint32_t structSize;       /* sizeof(PushCoreSettings) */
    uint32_t source;           /* PUSHCORE_SETTINGS_PUSHMPC */
    int32_t sr;                /* 1 = RTX Video Super Resolution (on a source at the output size: its artifact reduction) */
    uint32_t srQuality;        /* 1..4 = RTX VSR quality (videoSrQuality, standard family) */
    uint32_t srTarget;         /* PUSHCORE_SR_TARGET_* */
    uint32_t multiplier;       /* 1 = no frame generation, 2..16 = NVIDIA VFG multiplier */
    uint32_t vfgQuality;       /* 0 Low, 1 Medium, 2 High (NvVFX model) */
    int32_t nr;                /* 1 = DLSS 5 Neural Rendering (PushFPS "AI 画面增强", NR) */
    float nrTone, nrStructure; /* 0..1, PushFPS's look presets: 0.4/0.5 subtle, 0.7/0.8 balanced, 1/1 strong */
    int32_t videoHdr;          /* 1 = RTX Video HDR (SDR to HDR; only shown as HDR when StreamInfo.displayHdr) */
    uint32_t srFamily;         /* PUSHCORE_SR_FAMILY_*: RTX VSR model family; default standard. High bitrate and streaming
                                  are NVIDIA Video Effects VideoSuperRes (runtime\nvidia-vfg\nvVFXVideoSuperRes.dll + its
                                  nvngx_vsr.dll); without those files pushcore keeps the standard family and logs it.
                                  Only the standard family restores a source already at the target size. */
    int32_t deband;            /* 1 = PushMPC's deband pass on the source before the graph (8-bit SDR sources only;
                                  10-bit and HDR sources are left as they are); default 0 */
    uint32_t debandStrength;   /* PUSHCORE_DEBAND_*; default medium */
    /* The frame generation method, the upscaler, the scene-cut guard. */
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
    /* RTX Video HDR's peak luminance, cd/m2 (400..2000; 0 = PushFPS's 1000) */
    uint32_t videoHdrPeak;
    /* PushFPS's Subtitle Hold. Text that stands still in the
       bottom subtitle band (the middle 62.5 % of the width, 400/2160 of the height, 4 % above the bottom edge) while the
       picture round it moves is taken out of what frame generation is given and laid back over what it makes, so
       burned-in subtitles do not warp or ghost. Only thin, contrasting bars that have stood still for several moving
       frames are masked, never the whole band. Soft subtitles are drawn by the player after the filter and never reach
       it. 1 = on; default 0. Runs with VFG, DLSS-G, PushFlow (not Predict), FSR FG and AMD FRC.
       2 = Auto: the pass detects on every frame but holds only while burned-in text
       is found (>= 0.4 % of the frame for ~1.5 s; off after ~5 s below 0.05 %); PushCoreStats.subtitleHoldState 4 =
       running, waiting for text (no part holding; 1 while any part holds). */
    int32_t subtitleHold;
    /* held-frame re-timing. 1 = a source frame that repeats the one before it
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
       PUSHCORE_HELD_FLASH_ONLY (Animation Off): only the live flash / impact hold of holdFlags
       (PUSHCORE_HOLD_TRANSIENTS | PUSHCORE_HOLD_LIVE_TRANSIENTS) with its two frames of look-ahead; the route never arms
       (no re-timing, planner, source repair, sign hold or line art) and PushCoreStats.heldActive stays 0. Both live holds
       fire only on a near-still shot (the still gate, HoldPlan.h StillBefore). Default 0. */
    int32_t heldFrames;
    /* the anime upscaler that srMethod PUSHCORE_SR_METHOD_PMML runs
       (PUSHCORE_ANIME_SR_*; default ArtCNN C4F16). */
    uint32_t animeSrModel;
    /* how drawn animation is shown (with heldFrames != 0).
       animationMode: 0 Full (default: held drawings re-timed, every part moves at its own cadence), 1 Camera only (keep
       the drawn feel: what slides rigidly on ones - pans, scrolls, a cel slid over the background - stays smooth; what
       is redrawn shows each drawing for its own time, camera-warped, as drawn; no source repair), 2 Off (plain frame
       generation, no re-timing). holdFlags (PUSHCORE_HOLD_*): generated frames show the real frame where frame
       generation cannot be right; default 0. */
    int32_t animationMode;
    uint32_t holdFlags;
    /* PushFPS's Live HUD Lock for video. Per pixel, over time: a pixel that has stayed
       the same for about a second (38 real frames) and has an edge, or sits beside one, is taken from the real frame in
       every generated frame instead of from frame generation, so a static logo, scoreboard, ticker box or caption does not
       warp or ghost while the picture under it moves. A pixel that changes is released on that same frame. Translucent
       overlays (the picture shows through) change with the picture and are not locked. Runs with the graph's frame
       generation (VFG, DLSS-G, PushFlow, FSR FG, AMD FRC, NVOF); not with XeFG or VPL. 1 = on; 2 = Auto: the lock learns
       and counts on every frame and composes only while a static overlay over a moving picture is found
       (PushCoreStats.hudLockState 4 = running, waiting for an overlay); default 0. */
    int32_t hudLock;
    /* film-grain removal on the NV12 / P010 source before the graph.
       0 = off, 1 = on, 2 = Auto: both at the level the grain meter measures of the film (no evidence: unchanged picture). A
       source frame then goes on one submit later (its next frame is a merge input; after 250 ms without one, as it is); grainStrength = the factor on the measured grain level (0 or out of range = 0.5, 1.0 = the full
       measured level; logic/picture/grain.h). */
    int32_t grainRemoval;
    float grainStrength;
    /* The newer engine switches. A field is honoured only when its PUSHCORE_EXT_* bit is set in extMask; extMask 0 (a zero-initialised caller)
       = every engine value as without this block (bit-identical). Natural units, no +1 encodings. */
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
    uint32_t hudProtect;       /* EXT_HUD_PROTECT: the engine's HUD protect 0 Off, 1 Center (else Off) */
    int32_t videoDenoise;      /* EXT_VIDEO_DENOISE: the engine's video denoise 0 off, 1 on (its defaults) */
    uint32_t implPick;         /* EXT_IMPL_PICK: which implementation runs a feature with more than one, 4 bits per slot
                                  (PUSHCORE_IMPL_*_SHIFT); 0 = Auto (the shipped pick), n = the slot's n-th provider in
                                  schema/auto/types.json order (logic/settings/eabi_rules.h kImplSlots); out of range = Auto; with hudLock /
                                  subtitleHold on Auto (2) a Veyra pick = Auto (only PushFPS's pass has the measured gate).
                                  A Veyra HUD pick reports Veyra's state in hudLockState (pixels 0); a Veyra subtitle pick
                                  reports subtitleHoldState 0 (the engine gives no state for it) and subtitleHoldPixels
                                  PUSHCORE_PIXELS_NOT_AVAILABLE (Veyra's pass gives no count). */
    uint32_t vfgFast;          /* EXT_VFG_FAST: the VFG fast model (the per-pair lighter model under load; one feature, both askers):
                                  0 Off (never loaded), 1 On (as asked by either the per-pair default or Veyra's rule); without the
                                  bit the core's default (the per-pair asker) */
    uint32_t budgetShare;      /* EXT_BUDGET_SHARE: the share of a source frame interval the graph and the core's own stages beside it may take at
                                  p95 (the hold compose, the source repair), 1..10000 of 10000 (else PUSHCORE_BUDGET_SHARE_DEFAULT): the Auto
                                  preset's share the host plans with; live, no rebuild */
    uint32_t colorGrade;       /* EXT_COLOR_GRADE: the colour grade of the source picture, four figures of 8 bits in percent, 100 = unchanged
                                  (PUSHCORE_COLOR_*_SHIFT): brightness 50..200 (the picture's light), contrast, saturation and warmth 0..200;
                                  a figure out of range = 100. All 100 = no colour stage in the graph. A change of the figures is live */
    /* every Neural Rendering value the engine takes, honoured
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
    /* (PUSHCORE_EXT_NR_HDR_PROTECT, its own bit: Auto presets and Custom alike): NVIDIA NR's HDR highlight protection
       (the engine's NrModel.hdrHighlightProtection; ignored by AMD NR and the residual stack). 0 off, 1 on (else the engine default) */
    uint32_t nrHdrProtect;
    /* (PUSHCORE_EXT_HDR_CURVE): Veyra's HDR output curve on HDR output. hdrCurve = Veyra's preset id (empty, "standard"
       or an unknown id = off; unknown logged); hdrCurvePeakNits = the display peak the preset is rescaled to (the user's Display
       peak, else the display's reading; 0 = unknown: the presets' 1000-nit reference) */
    char hdrCurve[16];
    uint32_t hdrCurvePeakNits;
    /* (PUSHCORE_EXT_FLOW_*): the engine's optical-flow dials, read by the engine only while a stage uses flow (DLAA, NR
       motion / temporal, temporal SR, flow-motion FG, border guard). flowQuality 0 Performance, 1 Balanced, 2 Quality (else 1);
       nvidiaFlowGrid 1 | 2 | 4 (NVIDIA optical flow only; else 4); amdFlowHalfRes 0 off, 1 on (FidelityFX / GpuDis flow; else off) */
    uint32_t flowQuality;
    uint32_t nvidiaFlowGrid;
    uint32_t amdFlowHalfRes;
    /* (PUSHCORE_EXT_SDR_CURVE): PushMPC's SDR to HDR curve drawn by the core: an SDR
       picture leaves as HDR10 (R10G10B10A2, PQ BT.2020; PushCoreOutputInfo says so). The host sends the curve's numbers (logic/hdr/sdr_curve.h);
       a change of them is live, the bit itself is part of the graph. Ignored on HDR output */
    float sdrCurveWhite;       /* paper white, cd/m2 */
    float sdrCurveGain;        /* the highlights' extra light, in paper whites (0: none) */
    float sdrCurveGamma;       /* the SDR picture's decode power */
    float sdrCurveAverage;     /* the bright-scene limiter's frame average, cd/m2 (0: no limiter) */
    /* (PUSHCORE_EXT_SR_EXTRA): more than one step from the source to srTarget, which stays the OUTPUT: PUSHCORE_SR_EXTRA_* bits; when each
       runs and the size in between or above is logic/auto/sizes.h (SrWayOf, Between, Above). Part of the graph */
    uint32_t srExtra;
    /* (PUSHCORE_EXT_AREAS): up to 4 boxes generated frames fill from the real picture before them (logic/picture/areas.h): left, top, right,
       bottom in 1000ths of the film picture; right <= left or bottom <= top = no box. A moved box is live, the bit itself is part of the graph */
    uint16_t areas[PUSHCORE_AREAS][4];
    /* (PUSHCORE_EXT_COLOUR_VISION): Colour vision assist, the last step over every picture handed out: which colour the viewer sees weakly in the low
       byte (1 red, 2 green, 3 blue), its strength in the next one (25..100 percent): logic/picture/colour_vision.h WordOf. Live */
    uint32_t colourVision;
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
#define PUSHCORE_EXT_COLOR_GRADE 2097152u
#define PUSHCORE_EXT_SR_EXTRA 4194304u
#define PUSHCORE_EXT_AREAS 8388608u
/* no field: while grainRemoval takes grain out, new grain as strong and as fine as what was taken goes over the finished picture
   (logic/picture/grain_back.h). Live */
#define PUSHCORE_EXT_GRAIN_BACK 16777216u
#define PUSHCORE_EXT_COLOUR_VISION 33554432u
#define PUSHCORE_EXT_ALL 67108863u
#define PUSHCORE_SR_EXTRA_TWO_STEPS 1u
#define PUSHCORE_SR_EXTRA_ABOVE 2u          /* supersampling */
#define PUSHCORE_COLOR_BRIGHTNESS_SHIFT 0u
#define PUSHCORE_COLOR_CONTRAST_SHIFT 8u
#define PUSHCORE_COLOR_SATURATION_SHIFT 16u
#define PUSHCORE_COLOR_WARMTH_SHIFT 24u
#define PUSHCORE_COLOR_UNCHANGED 0x64646464u   /* colorGrade with every figure at 100 */
#define PUSHCORE_BUDGET_SHARE_ONE 10000u       /* budgetShare's unit: the whole source frame interval */
#define PUSHCORE_BUDGET_SHARE_DEFAULT 8500u    /* = the shipped presets' share (tests/contract/to_core.cpp ties them) */
#define PUSHCORE_IMPL_HUD_SHIFT 0u        /* hud.lock: PushFPS / Veyra / Veyra dynamic */
#define PUSHCORE_IMPL_SUBTITLE_SHIFT 4u   /* subtitle.hold: PushFPS overlay / Veyra */
#define PUSHCORE_IMPL_RIFE_SHIFT 8u       /* fg.method PushFlow: PushFlow / Veyra RifeDml */
#define PUSHCORE_IMPL_NIS_SHIFT 12u       /* upscale.method NIS: PushFPS / Veyra */
#define PUSHCORE_IMPL_MOTION_SHIFT 16u    /* motion.source: same maker / fastest / NVIDIA Optical Flow / AMD FidelityFX (logic/auto/motion.h Source) */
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
#define PUSHCORE_FG_VFG 0u         /* NVIDIA Video Effects frame generation (RTX 40/50; RTX 30 through VfgAmpereCompat) */
#define PUSHCORE_FG_DLSSG 1u       /* NVIDIA DLSS frame generation, FidelityFX optical flow (RTX 40/50; RTX 30 unlocked) */
#define PUSHCORE_FG_PUSHFLOW 2u    /* PushFlow (RIFE on DirectML), any DirectX 12 GPU, up to PUSHCORE_MAX_MULTIPLIER */
#define PUSHCORE_FG_FSR 3u         /* AMD FSR 3.1 frame generation (any DirectX 12 GPU; FSR 4 ML on RX 9000), 2x */
#define PUSHCORE_FG_AMDFRC 4u      /* AMD AMF frame rate conversion (AMD driver), 2x */
#define PUSHCORE_FG_NVOF 5u        /* NVIDIA's optical-flow hardware (NVOFA: Turing except TU117, and
                                      later) as the motion of FSR 3.1's frame interpolation and warp, 2x: the flow costs no
                                      shader time (GTX 16 / RTX 20 where VFG does not run and PushFlow is too slow) */
#define PUSHCORE_FG_XEFG 6u        /* Intel XeSS frame generation on a headless swap chain (Intel Arc / Xe; other
                                      GPUs only when forced, unlock XessFg), at the output size after the upscaler, the graph's optical
                                      flow as its motion; 2x..4x, up to 8x through the identity-gated MFG unlock of the pinned build */
#define PUSHCORE_FG_VPL 7u         /* Intel VPL AI frame interpolation (Intel Arc / Xe with the driver's VPL
                                      runtime) after the graph, on a D3D11 device beside it; multipliers as the runtime accepts
                                      (Query, up to 4); fallback VPL -> PushFlow -> FSR FG */
#define PUSHCORE_FG_HELIXFG 8u     /* HelixSR's frame generation (community, FidelityFX-based, 2x-6x) as a
                                      direct DLSS-G provider on GPUs without DLSS-G / VFG (GTX, Radeon, Intel); Setup fetches it */
#define PUSHCORE_FG_NONE 255u      /* (reported only) no frame generation could start */
#define PUSHCORE_SR_METHOD_RTX 0u  /* RTX Video Super Resolution (srQuality / srFamily) */
#define PUSHCORE_SR_METHOD_FSR 1u  /* AMD FSR upscaler (FSR 4.1 / INT8 where the driver offers it, else FSR 3.1) */
#define PUSHCORE_SR_METHOD_NIS 2u  /* NVIDIA Image Scaling (shaders, any GPU) */
#define PUSHCORE_SR_METHOD_XESS 3u /* Intel XeSS SR (libxess.dll: XMX on Arc, DP4a elsewhere), temporal, in
                                      FSR's slot of the graph (the same flow motion); srQuality 1..4 = Performance / Balanced /
                                      Quality / Ultra Quality; not started: FSR */
#define PUSHCORE_SR_METHOD_IVSR 4u /* Intel Video Super Resolution (the driver's video processor with Intel's VPE
                                      extension) before the graph, on a D3D11 device beside it; Intel GPUs only, else FSR */
#define PUSHCORE_SR_METHOD_ZLUDA_VSR 5u /* RTX VSR on AMD RX 7000 / 9000 through ZLUDA (a worker process;
                                      unlock ZludaVsr, self-tested). On those cards PUSHCORE_SR_METHOD_RTX runs it too when
                                      PUSHCORE_CAP_ZLUDA_VSR is available; elsewhere it is FSR (AMD) or RTX VSR (NVIDIA) */
#define PUSHCORE_SR_METHOD_PLAIN 7u /* reported only (PushCoreStats.srMethod, never a setting): RTX VSR was asked for, the NGX passes
                                      refused 8-bit textures and Video Effects was unavailable or failed to run, so the graph resizes
                                      plainly (route-C refusal ladder; from the first frame or from the frame the fallback failed) */
#define PUSHCORE_SR_METHOD_DLSS 8u /* NVIDIA DLSS Super Resolution (nvngx_dlss.dll in the
                                      runtime, RTX cards), temporal in the graph's DLSS slot (the same flow motion, depth and reset rule
                                      as FSR / XeSS); srQuality picks the model (PUSHCORE_DLSS_SR_MODEL_*; 0 / out of range = the SDK model for the scale: M up to 2.5x, L above).
                                      PUSHCORE_CAP_DLSS_SR off (not an RTX card, or the file missing): RTX VSR, as asked for RTX */
#define PUSHCORE_DLSS_SR_MODEL_K 1u /* DLSS 4 (preset K) */
#define PUSHCORE_DLSS_SR_MODEL_M 2u /* DLSS 4.5 (preset M; nvngx_dlss.dll 310.5+) */
#define PUSHCORE_DLSS_SR_MODEL_L 3u /* DLSS 4.5 Ultra Performance (preset L; 310.5+) */
#define PUSHCORE_SR_METHOD_NONE 255u /* reported only (PushCoreStats.srMethod): no upscaler runs (SR off, or no SR stage described, e.g. same size) */
#define PUSHCORE_SR_METHOD_PMML 6u /* an anime upscaler (ArtCNN / CuNNy / AnimeSR, settings.animeSrModel)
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
#define PUSHCORE_DEBAND_ANIME 3u   /* wider radius for flat fills, less grain */

typedef struct PushCoreStreamInfo {
    uint32_t structSize;       /* sizeof(PushCoreStreamInfo) */
    uint32_t width, height;    /* visible size (the texture may be larger: decoder padding) */
    uint32_t format;           /* PUSHCORE_INPUT_* */
    int32_t fpsNum, fpsDen;    /* nominal source rate, 0 = unknown */
    /* FFmpeg enum values: AVColorRange (0 unspecified, 1 limited, 2 full), AVColorSpace,
       AVColorPrimaries, AVColorTransferCharacteristic (2 = unspecified). */
    int32_t range, matrix, primaries, transfer;
    /* static HDR metadata of a PQ/HLG source (cd/m2, 0 = absent) and the presenter's mode */
    float masteringPeakNits, maxCllNits, maxFallNits;
    uint32_t displayHdr;       /* 1 = the renderer's swap chain presents HDR10 (PQ, BT.2020): PushFPS's rule
                                  useHdrPreview(hdrInput, displayHdr) then decides HDR10 output; 0 = SDR presenter */
    /* 4:2:0 chroma siting, FFmpeg AVChromaLocation (0 unspecified = left, the MPEG-2 / H.264 / HEVC default; 1 left,
       2 center, 3 topleft, 4 top, 5 bottomleft, 6 bottom). */
    int32_t chromaLocation;
} PushCoreStreamInfo;

typedef struct PushCoreOutputInfo {
    uint32_t structSize;       /* sizeof(PushCoreOutputInfo) */
    uint32_t width, height;    /* output (work) size, e.g. 3840x2080 */
    uint32_t dxgiFormat;       /* DXGI_FORMAT of the output textures (28 = R8G8B8A8_UNORM for SDR) */
    uint32_t multiplier;       /* outputs per source frame in steady state (1 = no frame generation) */
    uint32_t egressMode;       /* PUSHCORE_EGRESS_* actually in use */
    uint64_t adapterLuid;      /* adapter of both devices */
    char description[512];     /* UTF-8, e.g. "source 1920x1040 NV12 -> output 3840x2080; SR on ...; FG on NVIDIA-VFG 4X" */
    uint32_t hdrInput;         /* 1 = PQ/HLG source on PushFPS's HDR path */
    uint32_t hdrOutput;        /* 1 = HDR10 output (R10G10B10A2, PQ, BT.2020): present with
                                  DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020; 0 = SDR (sRGB-encoded RGB8, tone-mapped
                                  by PushFPS when hdrInput): present with DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709 */
    uint32_t generation;       /* PASS-4 (was reserved0, same offset): the output info's change counter: 0 = never
                                  resolved, >= 1 after open; +1 only when anything in the output info a host must re-read
                                  changed (PASS-6/7): hdrMetaRewritten, hdr10Metadata, recoloured or multiplier differ from the last published (resolved at
                                  open, setSettings, a live settings apply, a finishing pass that could not be made; one lock). A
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
    uint32_t tail;             /* 0: what a core before number 8 writes ends here (its struct's padding); recoloured lies behind it, so such a core leaves it 0 */
    uint32_t recoloured;       /* 1 = the pictures leave with Colour vision assist: what the core does to them, not what it was asked (0: off, its pass could not be
                                  made, a core before number 8). A host drops HDR10+ / Dolby Vision (OutputSideRule), and a picture of its own beside them gets
                                  the same. A host that draws the assist itself asks the core for none and reads 0 here: it goes by its own settings */
} PushCoreOutputInfo;

typedef struct PushCoreFrame {
    uint32_t structSize;       /* the element size the caller stated */
    uint32_t kind;             /* PUSHCORE_FRAME_* */
    ID3D11Texture2D* texture;  /* borrowed, valid until presented(lease) */
    ID3D11Fence* readyFence;   /* borrowed; the caller's context waits on it before reading texture */
    uint64_t readyValue;
    int64_t pts100ns;          /* presentation time; real frames keep the submitted pts */
    uint64_t sourceIndex;      /* 0-based index of the submitted source frame this output belongs to */
    uint64_t lease;            /* token for presented */
    uint32_t subframe;         /* 0 for real, 1..multiplier-1 for generated */
    uint32_t width, height;
} PushCoreFrame;

/* stageSpans: one stage of one source frame on the GPU. stage: its row in pushcore's stage table (StageCost.h kStages; rows are only ever added at the
   end); queue: 0 the graph's D3D12 queue, 1 the host's D3D11 context; times: QPC in 100 ns. */
typedef struct PushCoreStageSpan {
    uint32_t structSize;       /* the element size the caller stated */
    uint32_t stage, queue, reserved;
    int64_t begin100ns, end100ns;
} PushCoreStageSpan;
#define PUSHCORE_STAGE_SPANS 32u   /* the most a frame has */

typedef struct PushCoreStats {
    uint32_t structSize;       /* sizeof(PushCoreStats) */
    uint64_t submitted, outputs, real, generated;
    uint64_t skippedGenerated; /* generated frames the graph did not produce (budget, failure) */
    uint64_t busy;             /* submit calls answered PUSHCORE_BUSY */
    uint64_t leasesOut;        /* frames handed out and not yet returned */
    uint64_t pendingFrames;    /* frames submitted to the GPU and not yet handed out */
    double submitCpuMs;        /* total CPU time inside submit */
    /* frame generation admission (PushFPS's deadline rule for files), per source pair */
    uint64_t fgFull;           /* every generated frame of the pair evaluated */
    uint64_t fgReduced;        /* only the midpoint (2X group): the full group would miss its deadline */
    uint64_t fgSkipped;        /* no generated frame: not even the midpoint fits (history kept) */
    /* Measured GPU cost per source frame
       (the graph's own work, from the frame's closed time account), median; < 0 = no sample. "Recent" = the last 3 s, "window" = the
       last 20 s (the last few samples are kept beyond that). */
    double fullCostRecentMs, reducedCostRecentMs;
    double fullCostWindowMs, reducedCostWindowMs;
    uint32_t fullCostRecentN, reducedCostRecentN;
    /* PushMPC's deband pass (D3D11, before the graph), GPU ms per
       source frame from D3D11 timestamps, median of the last 64 frames; < 0 = not measured. debandActive = the pass runs
       on this stream (asked for, 8-bit SDR, supported by the device). */
    double debandMs;
    uint32_t debandActive;
    /* what runs */
    uint32_t fgBackend;        /* PUSHCORE_FG_* in use (PUSHCORE_FG_NONE when frame generation could not start) */
    uint32_t fgFallback;       /* 1 = the asked-for method did not start and pushcore fell back (fgNote says why) */
    uint32_t srMethod;         /* PUSHCORE_SR_METHOD_* in use */
    uint32_t cutGuardActive;   /* 1 = the scene-cut guard runs for the frame generation in use */
    char fgNote[160];          /* UTF-8, e.g. "VFG did not start (failed backend 5): DLSS-G", "4x asked; 2x, the most AMD-FRC makes" */
    /* scene cuts the guard held since open, cumulative over reloads; read back
       from the GPU a few frames after the decision (a caller watching it for changes sees a cut late, not never) */
    uint64_t cutGuardCuts;
    /* PushFPS's EnhanceGraph::subtitleHoldState(): 0 not asked for, 1 running,
       2 asked for and unavailable (failed to start), 3 asked for and not part of this graph (no frame generation, or a
       method without it), 4 Auto: running and detecting, no part holding (band gate found no burned-in text, sign part off; 1 while any part holds); subtitleHoldPixels = pixels of the band it held in the frame sampled last,
       PUSHCORE_PIXELS_NOT_AVAILABLE while Veyra's subtitle hold runs (an explicit Veyra pick: it gives no count) */
    uint32_t subtitleHoldState;
    uint32_t subtitleHoldPixels;
    /* held-frame re-timing (PushCoreSettings.heldFrames) */
    uint32_t heldActive;          /* 1 = the held-frame test runs on this graph (asked for, frame generation on) */
    uint32_t heldRatioPermille;   /* held frames among the last heldTested (up to 240) source frames, per mille */
    uint32_t heldTested;
    uint32_t heldGraphMultiplier; /* the graph's built multiplier (the largest per-span multiplier) */
    uint64_t heldFrames;          /* source frames found held since open */
    uint64_t heldDropped;         /* held frames covered by a re-timed span (not given to the graph) */
    uint64_t heldSpans;           /* re-timed spans */
    /* per-region re-timing by source repair: held parts of a frame between two of
       their drawings get the span stream's in-between (a second VFG effect at the source size) before the graph */
    uint32_t repairActive;        /* 1 = the source repair runs (VFG, animation found or heldFrames 2) */
    uint32_t repairReserved;
    uint64_t repairedFrames;      /* source frames repaired */
    uint64_t repairedParts;       /* parts laid in (one span-stream frame each) */
    /* 1 = this instance upscales with the driver's RTX VSR through the D3D11 video
       processor (PUSHCORE_FLAG_QUICK_VSR took effect) */
    uint32_t quickVsr;
    uint32_t quickVsrReserved;
    uint32_t animeSrModel;        /* PUSHCORE_ANIME_SR_* running (srMethod PMML), ~0u = none */
    float animeSrMs;              /* its last frame: readback + model + upload, CPU wall time */
    /* the hold compose on generated frames */
    uint32_t holdActive;          /* 1 = hold plans are made for this stream */
    uint32_t animClass;           /* the picture's class from its cadence (diagnostic only: nothing is stored per show and Auto uses the filter's ContentDetect class): 0 not known yet, 1 feature
                                     (moving parts mostly on ones), 2 TV limited (twos / threes); + 16 once final (after ~2 minutes), provisional before */
    uint64_t holdPairs;           /* source pairs with a hold */
    uint64_t holdFrames;          /* generated frames composed */
    uint64_t holdFlashes;         /* flash / impact pairs held whole */
    /* Live HUD Lock (PushCoreSettings.hudLock). hudLockState: 0 not asked for,
       1 running and composing, 2 asked for and unavailable (failed to start), 3 asked for and not part of this graph (no
       frame generation, or XeFG / VPL), 4 Auto: running and counting, not composing (no static overlay found).
       hudLockPixels: pixels the lock takes from the real frame in the frame sampled last (sampled every 4 real frames,
       counted whether or not it composes); hudLockMovingPixels: pixels of that frame that changed from the one before. */
    uint32_t hudLockState;
    uint32_t hudLockPixels;
    uint32_t hudLockMovingPixels;
    uint32_t implRun;          /* EXT_IMPL_PICK: the implementation each slot's graph is described with, PushCoreSettings.implPick's
                                  encoding (4 bits per slot, provider + 1; 0 = the slot is not in this graph); was hudLockReserved */
    /* The GPU work of the held-frame route that is not part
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
    /* The stage block: GPU ms per event of each stage on this stream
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
    uint32_t grainNoLevels;   /* 1 = grain removal is on, enough of the film was measured and no grain levels came of it, or it cannot be measured: the picture
                                 keeps its grain. 0 = nothing to say (levels stand, the film has no grain, or it is still being measured) */
    /* The VFG fast model block: vfgFastLoaded 1 = this graph runs VFG and the
       engine loaded its per-pair fast model, so submit fgLevel 3 runs a pair on it (the full multiplier, a lower cost); 0 = no
       fast model (any other route, VFG Low, the engine declined it): level 3 is then the full group. fgFast: source pairs
       admitted on the fast model since open (also counted in fgFull). */
    uint32_t vfgFastLoaded;
    uint32_t vfgFastReserved;
    uint64_t fgFast;
    /* The live multiplier block: liveMultiplierMax = the graph's built multiplier when
       this graph can change its multiplier live (no rebuild) for every k from 2 up to it, else 0; a live change to k is possible
       exactly when 2 <= k <= liveMultiplierMax (the core's own rule, liveMultiplierOk, is the one owner). */
    uint32_t liveMultiplierMax;
    uint32_t srLost;   /* the same block: 1 << PUSHCORE_CAP_* of the upscaler the running graph lost since it was built (it stopped while it played: the picture is
                          the plain resize), said from the next scene cut or seek on; 0 = none. And PUSHCORE_SRLOST_*, at once: the optional way to enlarge
                          (srExtra) that did not start in this instance, which goes on without it */
#define PUSHCORE_SRLOST_TWO_STEPS (1u << 30)   /* above every capability bit */
#define PUSHCORE_SRLOST_ABOVE (1u << 31)
#define PUSHCORE_SRLOST_WAYS (PUSHCORE_SRLOST_TWO_STEPS | PUSHCORE_SRLOST_ABOVE)
    /* The span block: when each stage of the newest finished source frame ran, in one time for both queues. Measured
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
    uint32_t spanCount;        /* how many stageSpans hands out for spanFrame */
    /* The account block: the closed time account (QPC 100 ns)
       summed over every source frame whose GPU work was measured since open, shown in the span block or not. accountBusy: the union of
       each frame's work over both queues: every command list the graph submitted for it, its stages (they reach over the work of other
       runtimes between two lists) and the host queue's timed passes; accountGraphBusy: the graph's lists and stages alone; accountSpan:
       first begin to last end, so span - busy is waiting. */
    uint64_t accountFrames;
    int64_t accountSpan100ns, accountBusy100ns, accountGraphBusy100ns;
} PushCoreStats;

/* Per-source-frame GPU timestamp sample (D3D12 queue timestamps; ms, < 0 = not measured). */
typedef struct PushCoreGpuTiming {
    uint32_t structSize;       /* the element size the caller stated */
    uint32_t pairMultiplier;   /* the k its pair ran at, 0 = not known */
    uint64_t sourceFrameId;    /* graph source frame id (1-based submit sequence) */
    double colorMs, srMs, fgBatchMs, fg1Ms, graphMs;
    double nrMs, videoHdrMs;   /* Neural Rendering (all layers) and RTX Video HDR */
    double busyMs, graphBusyMs; /* this source frame's closed time account (PushCoreStats' account block, one frame of it): all our GPU work,
                                   and the graph's alone; < 0 = not measured. The sample is handed out once its account is closed. */
    double subtitleMs, subtitleInFgMs; /* the passes that hold a subtitle or a sign still, and the part of them inside fgBatchMs; 0 = none timed */
} PushCoreGpuTiming;

/* account: what the running elements cost, read at any time. The sum: the source pictures closed in the window, the GPU time of one (all our work,
   each moment once) and from its first work to its last (the rest is waiting); state: what the PC was doing (logic/measure/account.h State); untimed:
   passes that ran without a time since open. */
typedef struct PushCoreAccountSum {
    uint32_t structSize;
    uint32_t pictures, state, reserved;
    uint64_t untimed;
    double busyMsP50, busyMsP95, spanMsP50, spanMsP95;
} PushCoreAccountSum;
/* One element: its row in the one table (logic/measure/account.h element::kRows: rows are only ever added at the end); side 0 = the card's time, 1 = the
   processor's own work for it; ms each time it ran; how often it ran per source picture; atMost 1 = an upper bound (the card was resting, or
   only the wall's time is known); state: what the PC was doing while these times were taken, as above. */
typedef struct PushCoreElementCost {
    uint32_t structSize;
    uint32_t element, side, count;
    double msP50, msP95, perPicture;
    uint32_t atMost, state;
} PushCoreElementCost;
/* What only the host knows. state 0: the host's processor worked on that element from .. to (the wall's time of it). Else: the PC was in that state from ..
   to (State: other programs used the card, somebody looked whether they did). Times: the performance counter in 100 ns. */
typedef struct PushCoreAccountNote {
    uint32_t structSize;
    uint32_t element, state, reserved;
    int64_t from100ns, to100ns;
} PushCoreAccountNote;

/* submit's timing: the presentation clock and the frame generation level the renderer wants for this pair (fgLevel; PushFPS's reduced groups when
   the full group cannot be presented in time). streamNow100ns = the renderer's stream time when called (INT64_MIN = clock not running: always
   the full group). */
typedef struct PushCoreSubmitTiming {
    uint32_t structSize;       /* sizeof(PushCoreSubmitTiming) */
    int64_t streamNow100ns;
    int64_t presentLead100ns; /* extra lead the presenter needs before a frame's time (draw + present), 100 ns */
    int32_t fgLevel;           /* 0 = full group, 1 = the 2X midpoint only (reduced group), 2 = no generated frame,
                                  3 (P477/P492) = the full group on the VFG fast model when PushCoreStats.vfgFastLoaded, else the full group;
                                  the renderer sets it from the late generated frames it observes */
    /* Dolby Vision profile 5 (IPT-PQ-C2) base layer of THIS source frame, as PushFPS's own player converts it
       (veyra::pipeline::DolbyVisionP5, built from the frame's RPU like DolbyVisionRpu.h buildDolbyVisionP5):
       per-component reshaping curve on {1, sqrt(x), x}, the RPU's ycc_to_rgb, and rgb_to_lms folded with the fixed
       HPE LMS->BT.2020 matrix. Applied on the GPU by the graph's YUV pass; the stream must be opened as PQ BT.2020.
       dvP5Active 0 = an ordinary frame. */
    uint32_t dvP5Active;
    float dvP5YccToRgb[9];
    float dvP5LmsToRgb[9];
    float dvP5Curve[9];        /* [component][term] */
    /* the exact reshaping of THIS frame (piece-wise polynomial and MMR), in
       veyra::pipeline::DolbyVisionP5::exactCurve's layout ([component][59][4], see FramePacket.h); dvP5Exact 0 = the
       {1, sqrt(x), x} projection above */
    uint32_t dvP5Exact;
    float dvP5ExactCurve[3 * 59 * 4];
    /* pairMultiplier = the frame generation multiplier per source frame for THIS frame's pair
       (the pair ENDING at this frame: the frames generated between the previous source frame and this one, measured in CAD-4a2);
       0 = none: the graph's running multiplier.
       The core runs it only when the graph can change its multiplier live (PushCoreStats.liveMultiplierMax: 2 <= k <= it), else
       the running one; pairs already queued keep the multiplier they were given with; a change keeps the cost windows per k */
    uint32_t pairMultiplier;
    uint32_t pairMultiplierReserved;
    /* ahead = what reading the film ahead of the player says of the pair ENDING at this frame (the picture before it in the film, and this one): PUSHCORE_AHEAD_*.
       It belongs to that pair alone. filmTime100ns = the host's own time of this frame, handed back with the pair's measures (takeGuardPairs); 0 = it wants none */
    uint32_t ahead;
    uint32_t aheadReserved;
    int64_t filmTime100ns;
} PushCoreSubmitTiming;
#define PUSHCORE_AHEAD_UNKNOWN 0u    /* not read there, or not matched with what plays: the scene-cut guard decides alone */
#define PUSHCORE_AHEAD_READ 1u       /* read, and not surely a cut */
#define PUSHCORE_AHEAD_CUT 2u        /* surely a cut */
/* What the scene-cut guard measured of one pair: by it a host matches the film it reads ahead with the one that plays. light: the mean light of the pair's second frame (0..1, of the
   picture as the guard sees it, in its own curve); change: the mean difference without the change of the mean light */
typedef struct PushCoreGuardPair {
    uint32_t structSize;       /* the element size the caller stated */
    uint32_t reserved;
    int64_t filmTime100ns;     /* PushCoreSubmitTiming's, of the pair's second frame */
    float light, change;
} PushCoreGuardPair;
#define PUSHCORE_PIXELS_NOT_AVAILABLE 0xFFFFFFFFu /* PushCoreStats.subtitleHoldPixels: the running pass gives no count */
#define PUSHCORE_MAX_MULTIPLIER 16u

/* What this GPU and the installed runtime can run. No instance and no D3D12 device needed;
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
#define PUSHCORE_CAP_XESS_SR 16u     /* PUSHCORE_SR_METHOD_XESS: Intel GPU (else forced on), the pinned Intel-signed libxess.dll,
                                        the self-test passed (SelfTest\XessSr); available: reason[] = "ms4k=.." */
#define PUSHCORE_CAP_IVSR 17u        /* PUSHCORE_SR_METHOD_IVSR: Intel GPU + the self-test passed (SelfTest\IntelVsr); when available,
                                        reason[] holds the measured cost ("ms4k=..") */
#define PUSHCORE_CAP_ZLUDA_VSR 18u   /* PUSHCORE_SR_METHOD_ZLUDA_VSR: AMD RX 7000 / 9000, HIP + ZLUDA + nvngx_vsr.dll + the worker, self-test passed */
/* Self-test id (one bit space with the others of selfTest; report key
   "zludavsr", registered in PushCoreGpu.cpp, calls pushmpc::zludaVsrSelfTestNow): the ZludaVsr self-test, synchronously */
#define PUSHCORE_SELFTEST_ZLUDA_VSR 32u
#define PUSHCORE_CAP_HELIX_FG 19u    /* PUSHCORE_FG_HELIXFG: the HelixSR files + its self-test pending or passed (unlock HelixFg) */
#define PUSHCORE_CAP_HLX_FSR4 20u    /* FSR upscaling runs HelixSR's HLX FSR 4 (AMD's FSR 4 network as compute shaders) here: RX 5000 and
                                        older Radeons (Full), GTX 16 / 10 (Lite), after its self-test (unlock HlxFsr4); else FSR 3.1 */
#define PUSHCORE_CAP_ANIME_SR 21u     /* pmml's runtime (TensorRT-RTX or DirectML) + the anime models */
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

/* selfTest (below): which = PUSHCORE_SELFTEST_* bits, one bit space for every method that has a self-test */
#define PUSHCORE_SELFTEST_XEFG 1u
#define PUSHCORE_SELFTEST_XESS_SR 2u
#define PUSHCORE_SELFTEST_IVSR 4u
#define PUSHCORE_SELFTEST_VPL_FI 8u
#define PUSHCORE_SELFTEST_BRIDGE 16u   /* the D3D11 <-> D3D12 bridge round trip (pixels compared) */
#define PUSHCORE_SELFTEST_METHODS 512u /* "methods": every method of every engine part opens, makes a picture and closes, or says why not ("methods.<part>/<id>") */
#define PUSHCORE_SELFTEST_FLAG_WARP 1u
#define PUSHCORE_SELFTEST_FLAG_RECORD 2u
/* testOptions (below): what a test run switches off or pins */
#define PUSHCORE_TEST_NO_BUDGET 1u     /* the source repair admits every span, the hold compose sheds no extra */
#define PUSHCORE_TEST_NO_IDLE 2u       /* a gap between two submits is no pause (a loaded PC changes no plan); the caller ends the stream with drain */
#define PUSHCORE_TEST_NO_VETOES 4u     /* every wholly held frame is planned whole on its own pair, also across a cut */
#define PUSHCORE_TEST_NO_LAY_IN 8u     /* the source repair plans and lays nothing in */
#define PUSHCORE_TEST_GRAIN_LEVELS 16u /* grainLevels (the grain's deviations in 10-bit codes, bands 64-192..704-940) and grainLikeness stand for what the meter measures */
#define PUSHCORE_TEST_GRAIN_EACH 32u   /* grain put back is drawn anew for every shown picture, not for every film picture: to compare the two by eye */
#define PUSHCORE_TEST_FAULT 64u        /* an open and a close raise a fault while they hold the graph lock and the player's, as a driver's would */
/* grainLikeness: of samples 1 apart across, down. score: "<part>/<method>[:<level>]" of engine/src/part_methods.h, the one method that may run on a card it is not
   meant for, so that it can be scored; empty: none */
typedef struct PushCoreTestOptions { uint32_t structSize, flags; double grainLevels[6]; double grainLikeness[2]; char score[64]; } PushCoreTestOptions;
#define PUSHCORE_ROUTE_STATE_MAX 256u

/* The core's whole interface: pushcore_getApi(the caller's PUSHCORE_NOW); null = the caller is older than this core's OLDEST. The caller takes
   the table as every other struct (pmTake), so a function past the table of an older core is null. */
typedef struct PushCoreApi {
    uint32_t structSize; uint16_t now, oldest;
    /* Creates the D3D12 device on `device`'s adapter, the interop fences, the graph and the egress. Slow (model load, tens of seconds the first
       time): call it from a worker thread. NULL on failure; the reason is copied into errorBuffer (UTF-8). */
    PushCore* (*open)(const PushCoreConfig* config, const PushCoreStreamInfo* stream, ID3D11Device* device, char* errorBuffer, uint32_t errorBufferSize);
    /* Waits for the GPU, releases everything. All leases are invalid afterwards. */
    void (*close)(PushCore*);
    /* UTF-8, owned by the instance, valid until the next call on it. */
    const char* (*lastError)(PushCore*);
    /* 1 = a new source frame can be submitted without PUSHCORE_BUSY. */
    int (*canSubmit)(PushCore*);
    /* Copies `texture`[arraySlice] (NV12/P010, on the open device) into the ingress ring on the immediate context, signals the shared fence and
       submits the frame to the graph. No CPU wait on the GPU. The caller may reuse or release its texture as soon as this returns. timing: NULL =
       no clock, always the full group. */
    int (*submit)(PushCore*, ID3D11Texture2D* texture, uint32_t arraySlice, int64_t pts100ns, uint32_t flags, const PushCoreSubmitTiming* timing);
    /* Hands out up to `capacity` finished frames of frameSize bytes each, in presentation order. Waits up to timeoutMs (0 = none) for at least one.
       Never reads pixels back. */
    int (*poll)(PushCore*, PushCoreFrame* frames, uint32_t frameSize, uint32_t capacity, uint32_t* count, uint32_t timeoutMs);
    /* Returns a frame. With `context` non-NULL pushcore signals its release fence on that context (call right after recording the draw that read the
       texture); NULL = the frame was not drawn. */
    int (*presented)(PushCore*, uint64_t lease, ID3D11DeviceContext* context);
    /* Drops everything queued (seek/flush). All leases must be returned first (else PUSHCORE_BUSY). */
    int (*flush)(PushCore*);
    /* Replaces the PushCoreSettings the next applySettings / reload uses (copied; NULL = back to the chain session in dataDir). Nothing changes on
       the GPU until then. */
    int (*setSettings)(PushCore*, const PushCoreSettings*);
    /* Applies the settings to the running graph when PushFPS itself would (EnhanceGraph::applySettings: colour, sharpening and other live
       parameters), without a rebuild, a drain or a history reset; frames may stay leased. PUSHCORE_OK = applied (or nothing on the GPU changed),
       PUSHCORE_NEEDS_REBUILD = use reload. */
    int (*applySettings)(PushCore*);
    /* Rebuilds the graph with the settings. All leases must be returned first (else PUSHCORE_BUSY). The next submit must carry
       PUSHCORE_SUBMIT_DISCONTINUITY. */
    int (*reload)(PushCore*);
    int (*outputInfo)(PushCore*, PushCoreOutputInfo*);
    int (*stats)(PushCore*, PushCoreStats*);
    /* the spans of the frame the last stats named (spanFrame), by begin */
    int (*stageSpans)(PushCore*, PushCoreStageSpan* spans, uint32_t spanSize, uint32_t capacity, uint32_t* count);
    /* Drains collected GPU timestamp samples (oldest first), sampleSize bytes each. */
    int (*takeGpuTimings)(PushCore*, PushCoreGpuTiming* samples, uint32_t sampleSize, uint32_t capacity, uint32_t* count);
    /* No instance needed from here on. adapterLuid 0 = the first hardware adapter in DXGI's high-performance order; rootDir = the runtime root
       (as PushCoreConfig.pushfpsDir). */
    int (*capabilities)(uint64_t adapterLuid, const wchar_t* rootDir, PushCoreCaps* out);
    int (*noSpeedTest)(uint64_t, const wchar_t*, void*);   /* was PushFlow's speed test: always PUSHCORE_ERROR, read by nobody; the place goes when OLDEST goes up */
    /* Reads a PushFPS chain session (chain-session.v1 in dataDir, read-only, with PushFPS's own store) and maps its active configuration onto
       PushCoreSettings (multiplier 0 = frame generation off). PUSHCORE_OK or PUSHCORE_ERROR + errorBuffer. */
    int (*importChainSession)(const wchar_t* dataDir, PushCoreSettings* out, char* errorBuffer, uint32_t errorBufferSize);
    /* The ids of Veyra's HDR curve presets this core applies (PushCoreSettings.hdrCurve), comma-separated, in Veyra's order, "Off" not listed.
       Writes a NUL-terminated list when `size` holds it (else ""); returns the size it needs, NUL included. */
    uint32_t (*hdrCurvePresets)(char* out, uint32_t size);
    /* Vendor self-tests. flags = PUSHCORE_SELFTEST_FLAG_* (FLAG_WARP: Windows' software adapter, for CI); rootDir NULL = pushcore's folder.
       report = one JSON object (UTF-8): "adapter", "driver", "tests" (the bits this core has), per asked-for test "<key>": its verdict line
       ("pass; ..." / "fail: ..." / "unavailable: ...") and "<key>.<name>" fields with its numbers. Keys: xefg, xesssr, ivsr, vplfi, bridge,
       zludavsr, animesr, methods. PUSHCORE_OK = every asked-for test passed. FLAG_RECORD writes each hardware result into
       HKCU\Software\PushMPC\SelfTest\<unlock name> (keyed vendor:device:driver), which capabilities reads; capabilities also runs a missing
       test itself (Auto). */
    int (*selfTest)(uint64_t adapterLuid, const wchar_t* rootDir, uint32_t which, uint32_t flags, char* report, uint32_t reportSize);

    /* ---- 2: each may be null ------------------------------------------------------------------------------------------------------------ */
    /* Fast start: prepares, on a background thread, what every open on this adapter needs first and the first open in a process pays for: the
       D3D12 device and, on NVIDIA, CUDA with the device's primary context (VFG). With settings also the NGX core when they need one (RTX VSR,
       Neural Rendering, RTX Video HDR; not for DLSS-G): it is initialised outside the graph lock and kept in the process-wide cache under the
       key the graph builds; the next graph that needs it waits for it. config: the runtime root exactly as open gets it; both may be NULL. Returns
       at once. The references are dropped when the next open succeeds, or after 30 s. */
    int (*prewarm)(const PushCoreConfig* config, const PushCoreSettings* settings, uint64_t adapterLuid);
    /* Drops what prewarm holds at once: nothing of PushMPC stays active once no player uses it. */
    int (*prewarmRelease)(void);
    /* A reload drops what the core still holds: the queued source frames (the held-frame route's look-ahead, the flash test's two frames) and the
       outputs not handed out yet. on = 1 before a reload: the queued frames go to the graph now, as they are; no new source frame is taken
       (canSubmit 0, submit PUSHCORE_BUSY) until the reload, a flush, a close or on = 0. PUSHCORE_OK once nothing is left to hand out, PUSHCORE_BUSY
       while outputs are still to come (poll and present them, then call again). on = 0: the drain ends without a reload. */
    int (*drain)(PushCore*, uint32_t on);
    /* The held-frame route at the quick-start handover. quick = the instance opened with PUSHCORE_FLAG_QUICK_GRAPH. full non-NULL, before full's
       first submit: full takes quick's route gate (Animation Auto's evidence of held drawings), so it re-times from its first frame when the
       evidence already says so; from there it is full's own gate (a flush keeps it, only its open run breaks). full NULL: no full graph comes:
       quick stops being the quick graph and its route arms by its own evidence (the source repair stays off on it until a rebuild).
       PUSHCORE_ERROR for a NULL quick or quick == full. */
    int (*routeHandover)(PushCore* quick, PushCore* full);
    /* The route gate's state into the host's buffer, so a host that closes an instance before it opens the next one for THE SAME FILE can hand it
       on. A versioned, size-checked blob of at most PUSHCORE_ROUTE_STATE_MAX bytes; *size = its length (also when capacity is too small:
       PUSHCORE_ERROR). */
    int (*routeState)(PushCore*, void* buffer, uint32_t capacity, uint32_t* size);
    /* Before the instance's first submit: takes such a blob as its gate. PUSHCORE_ERROR for one it does not understand: it measures afresh. */
    int (*routeAdopt)(PushCore*, const void* buffer, uint32_t size);
    /* A NEW FILE on this instance (reused through flush): the route's measurements of the file before start from zero. A seek is flush alone. */
    int (*routeReset)(PushCore*);
    /* Seamless swap, NVIDIA's native video upscaler. releaseVideoSr: the OLD (no longer submitting) instance releases it after a wait on its own
       queue: 1 released, 0 nothing to release, < 0 error. upgradeVideoSr: the NEW instance adopts it, or creates one on a worker, and switches at
       the next frame boundary once one check evaluation succeeds: 1 scheduled, 0 not applicable, < 0 failed (stays on Video Effects). */
    int (*releaseVideoSr)(PushCore*);
    int (*upgradeVideoSr)(PushCore*);
    /* Both with 1 right before the seamless swap's open and 0 right after it, on the same thread. shareVideoSr: the new instance creates no native
       upscaler when a running one on the device holds one on the same texture format (it runs the plain resize until the hand-over above).
       swapOpen: that open's warm-up runs light next to the playing graph: the seed group only (env PUSHMPC_SWAP_WARMUP=reduced: midpoint
       groups; =full: as a cold start). */
    int (*shareVideoSr)(int on);
    int (*swapOpen)(int on);
    /* Diagnostics: the step a reload / close / open of the instance is in now and for how long; NULL: the instance that holds the process-wide graph
       lock and its step ("free" when none). Safe while another thread runs that instance; the caller keeps it alive. */
    int (*debugPhase)(PushCore*, char* buffer, uint32_t size);
    /* TEST ONLY, no host calls it: for the process, handed over before the first open. */
    int (*testOptions)(const PushCoreTestOptions*);

    /* ---- 3: may be null ----------------------------------------------------------------------------------------------------------------- */
    /* For a caller that ends the process with TerminateProcess on an orderly way out, right before it, and for one that closes while an open of its still
       runs, at once (this DLL's own end is not sure to run then): a method that is still starting is no failed start, unless it crashed or hangs. As often
       as wanted. Callable while the loader ends the process: no lock, no memory, the system's file calls only. */
    void (*ending)(void);

    /* ---- 4: may be null ---------------------------------------------------------------------------------------------------------------- */
    /* What the running elements cost over the last windowMs: one row per element that ran (nothing is drained, every caller reads the same). */
    int (*account)(PushCore*, uint32_t windowMs, PushCoreAccountSum* sum, PushCoreElementCost* rows, uint32_t rowSize, uint32_t capacity, uint32_t* count);
    /* The host's notes since its last call, in any order; late is as good as at once. */
    int (*accountNote)(PushCore*, const PushCoreAccountNote* notes, uint32_t noteSize, uint32_t count);

    /* ---- 9: may be null ---------------------------------------------------------------------------------------------------------------- */
    /* Drains what the scene-cut guard measured of the pairs whose frame came with a filmTime100ns (oldest first, the newest 256 at most; a few frames after the submit; nothing where no guard runs). */
    int (*takeGuardPairs)(PushCore*, PushCoreGuardPair* pairs, uint32_t pairSize, uint32_t capacity, uint32_t* count);
} PushCoreApi;
typedef const PushCoreApi* (*PushCoreGetApiFn)(uint32_t callerNow);
PUSHCORE_API const PushCoreApi* pushcore_getApi(uint32_t callerNow);

#ifdef __cplusplus
}
#endif

// kodi_engine: the add-on's engine interface. One source frame in, then the pictures of the pair (previous, current):
// the previous frame itself (Real, through the upscaler when there is one) and generated frames at phase t.
//
// Backends, best first (OpenEngine picks; the CPU engine is always the fallback):
//   gpu   the portable GPU engine (engines/gpu, Vulkan 1.2 compute; macOS through MoltenVK): PushFPS's block
//         matcher, motion-compensated interpolation, the cut guard, NIS / FSR1 upscaling;
//   cpu   PushFPS's portable core on the CPU (engines/portable through pm_engine.h): no upscaling.
// Pictures are planar YUV 4:2:0, 8 bits or 16-bit containers (10 bits), as pm_engine.h describes.
#pragma once
#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include "pm_engine.h"
#include "../../../../engines/bounded_engine.h"   // the engines' names, and their bound
#include "../../../../engines/grain/back.h"
#include "../../../../engines/grain/wish.h"
#include "../../../../engines/portable/portable_vision.h"
#include "../../../../logic/auto/portable_k.h"   // PortablePace: the plan and the count of each pair
#include "../../../../logic/hdr/sdr_curve.h"
#include "../../../../logic/picture/vision_film.h"
#include "../../../../logic/settings/core_wire.h"   // the rows' values (kUnset = Auto) and the engines' units of them

namespace pmk {

struct EngineCfg {
    int width = 0, height = 0, bits = 8;
    int threads = 0, quality = 1;      // quality: 0 fast, 1 balanced (CPU); the GPU engine uses its high setting at 1
    int outWidth = 0, outHeight = 0;   // 0: source size; else the GPU upscaler's output (ignored by the CPU engine)
    int upscaler = 0;                  // 0 none, 1 NIS, 2 FSR1
    bool upscalerByAuto = false;       // who chose it
    // a film opens: what Auto chose for it (enlarging, HDR) goes where the film has no time for it (gpu_engine.h Config::film). Else the engine joins a film that runs, and what leaves stays as it is
    bool opens = false;
    std::function<void(const pm::live::Lack&)> lacks;   // who hears that an engine the film was meant for is not opened, since a call of an earlier film stands in it
    int backend = 0;                   // 0 Auto (GPU, else CPU), 1 CPU only, 2 GPU only
    bool semiPlanar = false;           // GPU engine output NV12 / P010 (U and V interleaved; 10-bit in the high bits)
    bool external = false;             // frames arrive on the GPU (PushExternal: Android hardware buffers), not as planes
    // for engines that plan the multiplier when they open (nvl: NVIDIA VFG has a fixed FrameMultiplier)
    double srcFps = 0, displayHz = 0;
    int smoother = pm::wire::kUnset;   // the Smoother row's value: Auto, 0 off, 2..16
    int matrix = 1;                    // H.273
    bool wide = false;                 // its primaries are BT.2020's
    bool fullRange = false, hdr = false;
    pm::Light light = pm::Light::Sdr;  // how its codes hold light (hdr: PQ or HLG)
    pm::vision::Wish vision;           // Colour vision assist over every picture; off where it may not run in this film
    // SDR to HDR: the SdrToHdr row's value (Auto, 0 off, 1 on), and what is known of the screen: it shows HDR10 1 / 0 / -1 cannot tell, its brightest in cd/m2 (0: not known)
    // and of its light over the whole picture; bppEq: the film's bits per pixel as H.264 would need them (pm::BitsPerPixel; < 0: not known)
    int sdrToHdr = 0, screenHdr = -1;
    double screenPeak = 0, screenFull = 0, bppEq = -1;
    int hudLock = pm::wire::kUnset;    // the HudLock row's value (steady logos): Auto, 0 off, 1 on (setting "hudlock")
    int fullscreen = -1;               // Kodi's window covers its screen: 1 / 0 / -1 unknown (Auto: the window composition per shown frame)
    bool enable = true;                // the Enable row (pm::PortableFactsFor: no display probe while PushMPC is off)
    std::string preset;                // the AutoPreset row: the user's Auto preset id (StoredPreset; pm::DecidePortable(facts, preset))
    std::string animeModel;            // the anime upscaler before the engine (pmml model id; "" none; builds with pmml only)
    std::string animeAutoModel;        // Auto: the anime model (plain) to switch to once the picture is MEASURED as drawn animation
                                       // (ContentDetect and its DrawnPolicy in the decoder; never from the path); "" = not applicable
    int animeAutoOutW = 0, animeAutoOutH = 0;   // the output size with it (NIS to the screen after the upscaler)
    std::string pmmlRuntime;           // pmml's runtime folder (ort/, eps/, graphs/ with anime-sr/)
    std::string pmmlBackend;           // e.g. ort:directml:dml:0, ort:core:trt-rtx:0 ("" = the first GPU EP the runtime has)
};

// Auto's anime upscaler switch (ContentDetect measured drawn / not drawn): the engine config for each state. The
// output size never changes: while the switch is possible, the plain route already upscales (NIS) to the same size
// the anime route ends at, so Kodi never sees a mid-stream picture size change.
inline EngineCfg AnimeAutoConfig(const EngineCfg& cur, bool drawn)
{
    EngineCfg c = cur;
    if (cur.animeAutoModel.empty()) return c;
    c.upscaler = 1; c.outWidth = cur.animeAutoOutW; c.outHeight = cur.animeAutoOutH;
    if (drawn) c.animeModel = cur.animeAutoModel; else c.animeModel.clear();
    return c;
}

// Nothing is enlarged here: the player's own scaler does it, or nobody. What Auto prepared for a drawn picture goes with it, for it is the same enlarging with another upscaler in front, and its
// size would be another than the one the player was told
inline void NotEnlarged(EngineCfg& c) { c.upscaler = 0; c.outWidth = c.outHeight = 0; c.animeAutoModel.clear(); c.animeAutoOutW = c.animeAutoOutH = 0; }

// What both engines ask the plan with (logic/auto/portable_k.h PortablePace), for this stream on Kodi's screen. costs: asked only when the plan
// reads them; refresh: whether the screen follows the pictures, asked with the full screen state (empty: this PC's, platform/display/vrr_active.h)
pm::PortableAsk PlanAsk(const EngineCfg& c, int smoother, double srcFps, double displayHz, bool gpu, const std::function<pm::PortableCosts()>& costs,
                        std::function<int(int)> refresh = {});

// the GPU engine's output layout (packed rows); a player buffer laid out like this can be written in place
struct OutLayout { int pitchY = 0, pitchC = 0; uint64_t offU = 0, offV = 0, size = 0; };

struct EngineStats { uint64_t pushed = 0, pairs = 0, cuts = 0, generated = 0; double meMs = 0, genMs = 0; };

// an ordinary film's pictures handed out as HDR10: BT.2020, limited range, PQ, 10 bits in 16-bit words whatever the film has; the light they are declared with, cd/m2; curve: PushMPC's own, where
// that made them, for a picture which the engine does not give
struct Hdr10 { double peak = 0, average = 0; std::optional<pm::hdr::SdrCurve> curve = {}; explicit operator bool() const { return peak > 0; } };

// the engines by name, as everywhere (anime upscaler: the one in front of another)
inline constexpr const char *kAnimeName = "anime upscaler";
using pm::kNvidiaName; using pm::kVulkanName; using pm::kCpuName;

class IEngine {
public:
    // the portable engines: the plan DecideK took and the count of each pair (a file that switches between 24p and 30p); no ask: a count of its own
    pm::PortablePace pace;
    virtual ~IEngine() = default;
    virtual std::string Describe() const = 0;
    virtual std::vector<std::string> Names() const = 0;   // its own, then those of the engines it runs: the last one makes the pictures between two
    virtual bool IsGpu() const = 0;
    virtual int OutWidth() const = 0;
    virtual int OutHeight() const = 0;
    // it makes HDR10 of this ordinary film: then every picture comes from it, the film's own too (Real)
    virtual Hdr10 Hdr() const { return {}; }
    virtual pm::live::Lack HdrLack() const { return {}; }   // it was to, and this film has no time for it: for the app (the row is the caller's to name)
    // Colour vision assist was asked for and is this engine's own last step; SeenLack: why it left it out (then nobody lays it), or that it stays though this film does not keep up with it (lack.h Runs). Else the output stage does, behind it
    virtual bool Sees() const { return false; }
    virtual pm::live::Lack SeenLack() const { return {}; }   // (the row is the caller's to name)
    bool LaysSeen() const { return Sees() && pm::live::Runs(SeenLack()); }   // it changes every picture it hands out, the film's own too
    // a new source frame; contiguous: it directly follows the previous one (else no pair until the next push); makes: pictures are made
    // between the two (else no motion is searched, and there is no pair)
    virtual bool Push(const pm_yuv& src, bool contiguous, bool makes, std::string& err) = 0;
    virtual bool HavePair() const = 0;
    virtual bool PairIsCut() const = 0;
    // the previous frame of the pair at phase t (0 < t < 1); a cut pair gives the nearer real frame
    virtual bool Generate(float t, const pm_yuv_out& out, std::string& err) = 0;
    // the previous frame as it is, at the output size; false: the caller copies it itself (no upscaler)
    virtual bool Real(bool current, const pm_yuv_out& out, std::string& err) = 0;   // current: the newest frame (the end of a clip)
    virtual void Forget() = 0;
    // the user's word on film grain removal, where the decoder has to take it out before the pictures come here (frames.cpp), or cannot (Wish::cannot); off: not asked for
    virtual pm::grain::Wish Grain() const { return {}; }
    virtual pm::grain::ShownAs Shown() const = 0;   // the light its pictures are shown in, for who takes the grain out in front of it
    // ... and what an engine that lays grain over its own pictures has to hear for it: of each picture before its push its time (100 ns) and what it gets back, of each output before it is
    // made its time. Laid: the output made last has its grain; else the output stage lays it where the picture lies
    virtual void Comes(int64_t /*at*/, const pm::grain::Back&) {}
    virtual void Shows(int64_t /*at*/) {}
    virtual bool Laid() const { return false; }
    // the anime upscaler in front of the engine (AnimeSrEngine): its time for the last source frame in ms, -1 = none
    virtual double AnimeMs() const { return -1; }
    // zero copy (Linux, GPU engine with dma-buf import): the player's frame buffer (a dma-buf fd laid out as Layout())
    // becomes the output; Import returns an id or -1 with the reason
    virtual bool Layout(OutLayout&) const { return false; }
    virtual bool CanImport() const { return false; }
    virtual int Import(int /*fd*/, uint64_t /*size*/, std::string& err) { err = "no zero copy on this engine"; return -1; }
    virtual void ReleaseImport(int /*id*/) {}
    // a player's system-memory frame buffer (VK_EXT_external_memory_host): ptr and size aligned to HostAlignment()
    // a frame already on the GPU: fill writes it into the engine's free source slot (pmvs::gpu::Engine::Import) and
    // returns that slot, or -1. GPU engine only (configured with EngineCfg::external).
    using SlotFiller = std::function<int(void* gpuEngine, std::string& err)>;   // it owns what it works on: the call may stand
    virtual bool PushExternal(const SlotFiller& /*fill*/, bool /*contiguous*/, bool /*makes*/, std::string& err) { err = "no GPU frames on this engine"; return false; }
    virtual uint64_t HostAlignment() const { return 0; }
    virtual int ImportHost(void* /*ptr*/, uint64_t /*size*/, std::string& err) { err = "no host import on this engine"; return -1; }
    virtual bool GenerateInto(float /*t*/, int /*id*/, std::string& err) { err = "no zero copy on this engine"; return false; }
    virtual bool RealInto(bool /*current*/, int /*id*/, std::string& err) { err = "no zero copy on this engine"; return false; }
    // held frames (animation on twos, threes, fours): with dedup on, a pushed frame that repeats the last DISTINCT one
    // (PushFPS's duplicate test: the GPU engine's Duplicate pass, the CPU engine's quarter-size luma) leaves the pair as
    // it is and LastDup() says so; Real(true) is then still the last distinct frame
    virtual void SetDedup(bool) {}
    virtual bool LastDup() const { return false; }
    virtual EngineStats Stats() const = 0;
    // > 0: the multiplier this engine was opened for (it cannot change per stream)
    virtual int FixedK() const { return 0; }
    // the highest multiplier this engine produces; a fixed setting above it is clamped to it
    virtual int MaxK() const { return FixedK() > 0 ? FixedK() : 8; }
    // bounded_engine.h: planes: what holds the memory the pictures are pushed from and handed out into, but Kodi's own; Stands: one of its calls has not come back, and what that one was to
    // fill stays with it
    virtual void Lends(std::shared_ptr<void> /*planes*/) {}
    virtual bool Stands() const { return false; }
    // Auto's multiplier for this engine (display refresh / source fps within the measured budget); smoother: the row's value
    virtual int DecideK(int smoother, double srcFps, double displayHz, std::string& why) = 0;
protected:
    int Take(pm::PortableAsk ask, std::string& why) { const int k = pace.Open(std::move(ask)); why = pace.plan.why; return k; }
};

// Linux with NVIDIA: the nvl engine (kodi_nvl.cpp), or null with the reason
std::unique_ptr<IEngine> OpenNvl(const EngineCfg& cfg, std::string& why);
// the best engine for cfg, or the CPU engine with the GPU's reason in why; null only when even the CPU one fails. Its calls come back (bounded_engine.h); left: one has not while the film
// plays, on its caller's thread, once: whoever watches hears it from the host
using Left = std::function<void(const std::string& why, bool ends)>;   // ends: it was the engine's own end
std::unique_ptr<IEngine> OpenEngine(const EngineCfg& cfg, Left left, std::string& why);
// the card an anime model runs on here (cfg.pmmlRuntime, pmmlBackend): its factor, and what each model took on it with its driver, ms per input megapixel (< 0: not measured); the
// one reader is ml_choice.h UpscalesOn. For Auto's pick (anime_sr.h); a build without pmml: nothing measured
struct AnimeCosts { double card = 1.0; std::array<double, pm::kAnimeSrModels> learned{}; };
AnimeCosts AnimeCostsOf(const EngineCfg& cfg);
// the user's Auto preset id: this system's own store (pmvs::StoredSettings, as the nvl engine reads it, kodi_nvl.cpp)
std::string StoredPreset();
bool StoredEnlarges();   // ... and whether the app's Upscaling is not Off
// ... and the SdrToHdr row there, for the engines of ours that take it
int StoredSdrToHdr();
pm::vision::Wish StoredVision();   // ... and Colour vision assist
// PushMPC's stored Enable by the one gate (system_store.h Enabled), read with the add-on's settings
bool StoredEnabled();
// the stored settings the engine that opened does not take, in the add-on's log (system_store.h TellRoute)
void TellRoute(const IEngine& e, const std::function<void(const std::string&)>& log);
// does this build have the GPU engine
bool GpuBuilt();
// the Vulkan device of this process's engines, as vk_context.h DeviceRequest takes it (the environment's word; "": the best one)
struct VkPick { std::string device; bool allowCpu = false; };
VkPick VkOf();
pmvs::portable::Seeing SeeingOf(const EngineCfg& c, int w, int h);   // Colour vision assist on the processor, over a finished picture of this film (output_stage.cpp)
pm::grain::Wish GrainWish(const EngineCfg& c, const pm::Settings& set);   // film grain removal in front of the engine of this file, for its plan and for frames.cpp, which opens it
// p != nullptr, compiled out of line (see CPushInputStream::DemuxSeekTime)
bool NonNull(const void* p);

} // namespace pmk

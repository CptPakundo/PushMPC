// SPDX-License-Identifier: GPL-3.0-or-later
// PushMPC capture mode: the engines that take frames in host memory, and the pipeline that feeds them.
//   cpu    PushFPS's portable engine on the CPU (engines/portable): every OS, any t
//   ml     PushFlow (RIFE) through pmml on the GPU (ONNX Runtime / ncnn), when the pmml runtime is installed: any t
//   apple  VideoToolbox frame interpolation (macOS 15.4+ / 26): k outputs per source frame
//   nvl    NVIDIA's Video Effects on Linux (engines/nvidia-linux, the plugin's nvidia backend): VFG (k outputs per source
//          frame; RTX 30 behind its self-test), RTX VSR on every frame, the optical-flow tier where VFG cannot run
// The Vulkan GPU engine keeps its frames on the GPU (cap_gpu.h); these get I420 pictures from the converter.
#pragma once
#include <deque>
#include <functional>
#include <memory>
#include <string>
#include <vector>
#include "../../../engines/grain/cost.h"    // MayTake
#include "../../../engines/grain/front.h"   // film grain removal
#include "../../../logic/auto/step/patience.h"   // how long a call of an engine may take
#include "../../../platform/os/stay_loaded.h"   // the program's end asks for it (base/program_end.h)
#include "../../../logic/status/live.h"   // what runs, in the words of the app and the status text
#include "cap_core.h"

namespace pmvs::portable { struct Calibration; }

namespace pmc {

struct EngineRequest {
    int w = 0, h = 0;
    double srcFps = 0, displayHz = 0;
    int smoother = PM_SMOOTHER_AUTO;   // Auto, Off or 2..8
    int displayW = 0, displayH = 0;   // the window the picture is shown in (the upscaling target); 0 = unknown
    int bits = 8;                // the captured pictures: 8 (BT.709 SDR) or 10 (pq: BT.2020 PQ, an HDR capture)
    bool pq = false;
    bool hdrOut = false;         // the overlay shows HDR (HDR10): an engine may make HDR (nvl: RTX Video HDR)
    bool processor = false;      // the user named the processor's engine
    int hudLock = -1;            // HUD Lock: pushmpc::hud::Mode (0 off, 1 on, 2 auto); -1 = the setting (HudLock, default Auto)
    const pmvs::portable::Calibration* calibration = nullptr;   // cpu: the measured costs as a fact (a test's fixed one); null: it calibrates itself
};

inline constexpr pm::grain::Finished kAsCaptured{ 0, 0, pm::grain::ShownAs::Films() };   // HostEngine::Finished, of one that changes neither
class HostEngine {
public:
    virtual ~HostEngine() = default;
    virtual std::string Describe() const = 0;
    // 0: any t (the pipeline asks for each screen refresh's own phase); k: only the phases j / k exist
    virtual int Steps() const { return 0; }
    // one that makes any t: what the plan is asked with once the film's rate is seen (Keeping), for this preset and screen (PlanAsk). None: it plans at its open, or finds out by itself
    virtual std::optional<pm::PortableAsk> Plan(const std::string& /*preset*/, int /*vrr*/) const { return std::nullopt; }
    virtual bool Less() const { return false; }   // it opened, but could not start all it had planned (ChangeOver tries once more without a neighbour)
    // a new newest frame b; the engine's pair becomes (the previous frame, b). contiguous = false: no pair yet
    virtual bool Push(const I420& f, bool contiguous, std::string& err) = 0;
    // the frame at phase t (0 < t < 1) of the current pair
    virtual bool Render(float t, I420& out, std::string& err) = 0;
    // engines that change the real frames too (upscaling: nvl's RTX VSR): the pipeline then shows the engine's version
    // of the newest pushed frame instead of the captured one
    virtual bool EnhancesReal() const { return false; }
    virtual bool RenderReal(I420& out, std::string& err) { (void)out; err = "no enhanced real frame"; return false; }
    // what its pictures are, for who lays grain over them again: their size (0 x 0: as captured), and whether they are in the captured picture's kind of light
    virtual pm::grain::Finished Finished() const = 0;
    virtual bool Stands() const { return false; }   // a call of it has not come back (Bounded): from here on it makes nothing more
    virtual void Lends(std::shared_ptr<const I420> /*next*/) {}   // what holds the picture of the next Push (Bounded)
};

// an engine whose calls come back (base/bounded_calls.h): one that stands answers with an error, at once from then on, and what it was lent stays until it is back (the pipeline shows the
// captured pictures then, and ChangeOver lets the engine go and opens it again). name: the engine's;
// nobody opens one again while a call of it stands. OpenHostEngine hands out nothing else
std::unique_ptr<HostEngine> Bounded(const std::string& name, std::unique_ptr<HostEngine> e, double srcFps, double mostMs = pm::step::CallTime::kMostMs);

// the engine by name ("cpu", "ml", "apple", "nvl"); nullptr + why when it cannot run here
std::unique_ptr<HostEngine> OpenHostEngine(const std::string& name, const EngineRequest& r, std::string& why);
extern int (*const ScreenFollows)(int fullscreen);   // this system's answer: 1 variable refresh runs, 0 fixed, -1 not known (platform/display/vrr_active.h)
// what runs, for the app and the status text: the engine by this route's name, the picture, the output (0 = not known), the source's rate (0 = not measured
// yet), the smoother as Choose takes it and the screen's rate, which bounds what can be seen
pm::live::Facts PlanFacts(const std::string& engine, int w, int h, int outW, int outH, double fps, int smoother, double hz);
// what the user asked of grain removal, for a film of that rate (0: not seen yet, judged as a film is planned; HostPipeline::Rate has it later). A capture hears of no other film
pm::grain::Wish GrainWish(double fps, std::function<void(const std::string&)> log = {}, std::function<void(const std::string&)> detail = {});
// whether the pmml runtime is installed (ml)
bool MlInstalled();
// whether this Mac offers VideoToolbox frame interpolation (apple)
bool AppleAvailable(std::string* why);
// whether NVIDIA's Video Effects can run here (nvl: the build has it, the driver and the runtime are there)
bool NvlAvailable(std::string* why);

// frames in host memory -> the picture of one screen refresh
class HostPipeline {
public:
    explicit HostPipeline(std::unique_ptr<HostEngine> e) : m_eng(std::move(e)) {}
    // ... with film grain removal in front of the engine, whichever it is, where the user wants it (engines/gpu/grain_front.h): a frame's grain goes once the frame after it is here
    // (Later: Timeline::later)
    HostPipeline(std::unique_ptr<HostEngine> e, const EngineRequest& r, std::function<void(const std::string&)> log);
    int Later() const { return m_grain.later(); }
    std::string GrainLine() const { return m_grain.line(); }
    const pm::live::Lack& GrainLack() const { return m_grain.lack(); }
    void Rate(double fps) { m_grain.may(pm::grain::MayTake(fps, m_grain.wish().preset)); }   // the film's, once the timeline has seen it, and each other one
    HostEngine* Engine() const { return m_eng.get(); }
    void Add(uint64_t idx, bool discontinuity, I420&& pic);
    std::vector<uint64_t> Frames() const;
    std::vector<uint64_t> Discontinuities() const;
    // the engine stands: it is let go (its call ends by itself), and the stored pictures are shown as they came, the later ones too
    void StandIn();
    // the picture for this pick (one of the stored frames, or the engine's), nullptr + err on failure; where nothing can be made always a stored one, and none from before the last made one
    const I420* Get(const Pick& p, std::string& err);
    uint64_t Generated() const { return m_generated; }
    uint64_t Cleaned() const { return m_cleaned; }   // pictures without their grain
private:
    const I420* Made(const Pick& p, std::string& err);
    struct Entry { uint64_t idx = 0; bool disc = false; std::shared_ptr<I420> held = std::make_shared<I420>(); I420& pic = *held; };   // held: by the engine too, while it is pushed
    bool Push(Entry& e, bool contiguous, std::string& err) { m_eng->Lends(e.held); return m_eng->Push(e.pic, contiguous, err); }
    Entry* Find(uint64_t idx);
    std::unique_ptr<HostEngine> m_eng;
    std::deque<Entry> m_q;
    pm::grain::StreamFront m_grain;
    bool m_havePair = false, m_pushed = false;   // the engine holds the pair (m_pa, m_pb); m_pb was pushed last
    uint64_t m_pa = 0, m_pb = 0;             // the engine's pair
    bool Real(Entry& a, std::string& err);   // EnhancesReal: the engine's version of a
    bool m_haveOut = false;
    uint64_t m_realIdx = ~0ull, m_shownIdx = ~0ull;
    I420 m_real, m_shown;                    // m_shown: a stored picture with its grain again, a copy: the stored one makes the next pair
    const I420* AsShown(const Entry& a);     // a stored picture as it is shown
    void GiveBack(I420& pic, int64_t at);    // a finished picture gets its grain again, where that is asked for
    uint64_t m_oa = 0, m_ob = 0; float m_ot = -1;   // what m_out holds
    I420 m_out;
    uint64_t m_generated = 0, m_cleaned = 0;
};
// the captured pictures as they came, in the place of an engine
std::unique_ptr<HostPipeline> CapturedPictures();

} // namespace pmc

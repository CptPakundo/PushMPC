// The PushMPC engine module (pmeng.h) inside: one Backend per open instance.
//   CpuBackend    PushFPS's portable engine on the CPU (engines/portable), every OS; YUV 4:2:0 8 / 10 bit,
//                 planar or NV12 / P010. Also the engine behind the filter's copy fallback for hardware frames.
//   D3D11Backend  pushcore (Windows): the decoder's D3D11 texture goes straight into pushcore's ingress, the output is
//                 copied (GPU) into the filter's own texture, so pushcore's leases return at once. One warm pushcore per
//                 process (mpv rebuilds its filter graph on every seek).
//   AppleBackend  (macOS, libpushmpc_engine_apple.dylib next to this module, an engine module of its own) VideoToolbox frame interpolation / frame-rate
//                 conversion on software frames; Auto's first choice there.
//   VulkanHostBackend the portable GPU engine on its own device for software frames (macOS: MoltenVK, bundled).
//   NvlBackend    (Linux, libpushmpc_engine_nvl.so next to this module) NVIDIA's RTX VSR, RTX Video HDR and VFG (or
//                 NVIDIA optical flow) through CUDA and the Video Effects runtime on frames in host memory; Auto's first
//                 choice on an RTX card with NVIDIA's files installed.
//   MlBackend     (Linux, libpushmpc_engine_ml.so) PushFlow (RIFE) through pmml on the GPU; Auto measures it against the
//                 Vulkan engine and keeps the one that reaches the higher multiplier (RIFE on a tie).
//   VulkanBackend the portable GPU engine (engines/gpu) on the decoder's own Vulkan device: FFmpeg's Vulkan
//                 frames in and out with no copy through host memory (builds without its dependencies: open() fails
//                 with the reason and the filter uses its copy fallback through the CPU engine).
#pragma once
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include "pmeng.h"
#include "../../../engines/grain/wish.h"
#include "../../../logic/auto/portable_costs.h"
#include "../../../logic/auto/step/playing.h"   // the film that plays: is it late, what it still takes
#include "../../../logic/measure/trial.h"   // TrialFilm, CostKey
#include "../../../logic/number.h"
#include "../../../logic/picture/out_yuv.h"   // the colours of a film that names none


namespace pme {

using Options = std::map<std::string, std::string>;   // lower-case keys
Options ParseOptions(const char* text);
std::string Opt(const Options& o, const char* key, const std::string& def = std::string());
inline double OptNumber(const Options& o, const char* key) { return pm::ReadNumber(std::string_view(Opt(o, key))); }   // 0 = not given

// what a stream or a picture (pmeng_stream, pmeng_image) says of the film's colours; mpv names every picture's by its own rule, another host may not
template <class Said> pm::FilmColour ColourOf(const Said& s) { return { s.matrix, s.primaries, s.transfer, s.range }; }
inline pm::FilmColour ExpectedOf(const pmeng_stream& s, int bits) { return pm::Expected(ColourOf(s), pm::kMpvTakes, int(s.width), int(s.height), bits); }   // before the first picture

void Log(const std::string& line);   // PUSHMPC_ENGINE_LOG (a file) when set, else nothing

class ContentTap;   // content_tap.h

// An engine's film for the late rule (step/playing.h): what it was planned with, and the count it makes no more than (Most). The module tells the film of every picture (pmeng_module.cpp)
struct Watched {
    pm::step::KeptFilm* film = nullptr; std::string preset; double fps = 0, hz = 0; bool vrr = false;   // hz 0: nobody says which screen shows it (the bare FFmpeg filter, an encode): never late
    bool ours = false;                                                                        // the count is Auto's own
    bool hdr = false;                                                                         // Auto shows this ordinary film in HDR: the last thing it gives up (step/film.h Last)
};
// The film of an engine without a FilePace, whose plan makes its count once: it is Planned at the open and asked what a late film still takes (Most)
struct PlannedFilm {
    pm::step::KeptFilm kept;
    void Planned(const std::string& preset, double fps, double hz, bool ours) { m_as = { &kept, preset, fps, hz, false, ours }; }
    Watched Film() const { return m_as; }
    int Most(int k) const { const int n = kept.Most(k); return m_told > 0 && m_told < n ? m_told : n; }
    bool Takes(int most) { m_told = most; return true; }   // a caller that judges its film itself (Backend::Takes)
private:
    Watched m_as; int m_told = 0;
};

// an output for Peek: inside the module the structs of pmeng.h are whole, their size is set where they cross (pmeng_module.cpp, forward_backend.h)
// generated: 0 one of the film's own, 1 made, kHeld a copy of one of the film's in the place of a made one. Who asks the module hears 1 for it as well (pmeng_module.cpp PeekNoted)
constexpr uint32_t kHeld = 2;
inline pmeng_out_info OutOf(uint64_t source, uint32_t subframe, int multiplier, uint32_t generated) { return { 0, subframe, uint32_t(multiplier), generated, source }; }

// Every call the module makes, none with an answer of its own: an engine behind another interface (forward_backend.h), and what stands around one (HandsOn), has to say what it does with each, or it does not compile
class Backend {
public:
    virtual ~Backend() = default;
    // ContentDetect (content_tap.h): set by the module before the first Submit (null: not measured). Backends with frames
    // on the GPU record its cells themselves; frames in host memory are measured by the module. OnContent: the measured
    // class changed (Submit's thread, before the next Submit).
    ContentTap* content = nullptr;
    virtual void OnContent(int cls, bool cg, float conf) = 0;
    virtual int Submit(const pmeng_image& src, int64_t ptsUs, uint32_t flags) = 0;
    virtual int Peek(pmeng_out_info& info, uint32_t timeoutMs) = 0;
    virtual int Write(const pmeng_image& dst) = 0;
    virtual int Skip() = 0;
    virtual uint32_t Pending() = 0;
    virtual int Flush() = 0;
    virtual std::string Stats() = 0;
    virtual int Finish() = 0;   // end of stream (engines that hold outputs back)
    virtual int Describe(pmeng_output& out) = 0;   // pmeng.h describe: 0 = the open-time description stands
    virtual int Set(const Options& o) = 0;   // pmeng.h set: 0 = this engine has to be opened again
    virtual bool Takes(int most) = 0;   // pmeng.h set most
    virtual void Speed(double times) = 0;   // the playing speed (0: the player does not say it), for an engine that tells its film itself; else the module tells Film's
    virtual int Route() const = 0;   // the engine's player route (pm::RouteId): the module names the stored settings it does not take; -1: named elsewhere (D3D11, a side engine's own module)
    virtual std::optional<pm::grain::ShownAs> InFront() const = 0;   // film grain removal goes in front of it (TakeGrainOut): the light its pictures are shown in. None: it is the engine's own (the Vulkan ones), or its host's
    virtual bool Sees() const = 0;   // Colour vision assist is its own last step, also where it left it out for being too slow (film_seen.h); else the processor lays it over what comes out of it
    virtual bool Starting() = 0;   // it makes other graphs, or the ones it made have given nothing yet: how long it is busy then says nothing (pmeng.h patience)
    virtual Watched Film() = 0;   // each engine says it. None ({}): it tells its film itself (D3D11), or the module that made it does (a side engine)
    std::string err;
    bool failed = false;   // set before it is destroyed in the film: what it keeps warm for the next one goes with it
};

// An engine: what most of them do not do
class EngineBackend : public Backend {
public:
    void OnContent(int, bool, float) override {}
    int Finish() override { return PMENG_OK; }
    int Describe(pmeng_output&) override { return 0; }
    int Set(const Options&) override { return 0; }
    bool Takes(int) override { return false; }
    void Speed(double) override {}
    int Route() const override { return -1; }
    bool Sees() const override { return false; }
    bool Starting() override { return false; }   // its graphs are made in its open
};

// What stands around an engine and does one thing to its pictures (grain_backend.h, seen_backend.h): every call goes on to it but for those that one takes itself
class HandsOn : public Backend {
public:
    std::unique_ptr<Backend> engine;
    explicit HandsOn(std::unique_ptr<Backend> e = {}) : engine(std::move(e)) {}
    ~HandsOn() override { if (engine) engine->failed = failed; }
    void OnContent(int cls, bool cg, float conf) override { engine->OnContent(cls, cg, conf); }
    int Submit(const pmeng_image& src, int64_t pts, uint32_t flags) override { return Said(engine->Submit(src, pts, flags)); }
    int Peek(pmeng_out_info& info, uint32_t timeoutMs) override { return Said(engine->Peek(info, timeoutMs)); }
    int Write(const pmeng_image& dst) override { return Said(engine->Write(dst)); }
    int Skip() override { return Said(engine->Skip()); }
    uint32_t Pending() override { return engine->Pending(); }
    int Flush() override { return Said(engine->Flush()); }
    int Finish() override { return Said(engine->Finish()); }
    std::string Stats() override { return engine->Stats(); }
    int Describe(pmeng_output& out) override { return Said(engine->Describe(out)); }
    int Set(const Options& o) override { return engine->Set(o); }
    bool Takes(int most) override { return engine->Takes(most); }
    void Speed(double times) override { engine->Speed(times); }
    int Route() const override { return engine->Route(); }
    std::optional<pm::grain::ShownAs> InFront() const override { return engine->InFront(); }
    bool Sees() const override { return engine->Sees(); }
    bool Starting() override { return engine->Starting(); }
    Watched Film() override { return engine->Film(); }

protected:
    int Said(int r) { if (r < 0) err = engine->err; return r; }
};

// An engine that queues what it will make: Item = { info (Peek's answer), what Write needs }. name: as its errors say it
template <class Item> class QueuedBackend : public EngineBackend {
public:
    explicit QueuedBackend(const char* name) : m_name(name) {}
    int Peek(pmeng_out_info& info, uint32_t) override { if (m_q.empty()) return 0; info = m_q.front().info; return 1; }
    int Skip() override { if (!m_q.empty()) { Unwanted(m_q.front()); m_q.pop_front(); } return PMENG_OK; }
    uint32_t Pending() override { return uint32_t(m_q.size()); }

protected:
    bool Fits(const pmeng_image& i, const char* way, uint32_t fmt)   // way: "input" / "output"
    {
        if (i.mem == PMENG_MEM_CPU && i.fmt == fmt) return true;
        err = std::string(m_name) + ": unexpected " + way + " memory / format"; return false;
    }
    bool Fits(const pmeng_image& i, const char* way) { return Fits(i, way, m_fmt); }
    bool Take(const pmeng_image& dst, Item& it) { return Take(dst, it, m_fmt); }
    bool Take(const pmeng_image& dst, Item& it, uint32_t fmt)   // Write's output, off the queue even when dst does not fit
    {
        if (m_q.empty()) { err = "write without an output"; return false; }
        it = std::move(m_q.front()); m_q.pop_front();
        return Fits(dst, "output", fmt);
    }
    // the outputs of source picture s, whose pair has a count of k: what stands between the one before and it (pair: there is one), then its own. copies: nothing is made of this pair (a cut, a held
    // drawing), each of them shows one of the film's own
    void QueuePair(uint64_t s, int k, bool pair, bool copies)
    {
        for (int j = 1; pair && j < k; ++j) m_q.push_back({ OutOf(s, uint32_t(j), k, copies ? kHeld : 1) });
        m_q.push_back({ OutOf(s, 0, k, 0) });
    }
    virtual void Unwanted(Item&) {}   // nobody takes this output any more: what it holds of the engine goes back
    void Empty() { for (Item& it : m_q) Unwanted(it); m_q.clear(); }
    std::deque<Item> m_q;
    uint32_t m_fmt = 0;

private:
    const char* m_name;
};

// grain_backend.cpp: film grain removal in front of an engine whose route takes the setting and that has none of its own: the engine as it was where nothing is to do
// or it cannot run (out.description and the log say why). light: of the finished pictures, InFront's or with what comes behind it (none: it is not taken out here). nullptr + why: the filter has to come with frames in host memory
Backend* TakeGrainOut(std::unique_ptr<Backend> engine, const pmeng_stream& st, const pm::grain::Wish& wish, const std::optional<pm::grain::ShownAs>& light, pmeng_output& out, std::string& why);

// nullptr + why on failure
Backend* OpenCpu(const pmeng_stream& st, const Options& o, pmeng_output& out, std::string& why);
#ifdef PME_VULKAN
// software frames on the engine's own Vulkan device (MoltenVK on macOS): Auto's GPU choice for frames in host memory
Backend* OpenVulkanHost(const pmeng_stream& st, const Options& o, pmeng_output& out, std::string& why);
Backend* OpenVulkan(const pmeng_device& dev, const pmeng_stream& st, const Options& o, pmeng_output& out, std::string& why);
#endif
#ifdef PME_NVL
// Windows on Arm (RTX Spark): the CUDA / Video Effects engine for frames in host memory (nvl_pme_backend.cpp);
// explicitChoice = backend=nvidia (also upscaling alone), else Auto (only when it generates frames)
Backend* OpenNvl(const pmeng_stream& st, const Options& o, pmeng_output& out, bool explicitChoice, std::string& why);
#endif
// PushFlow through pmml for frames in host memory (ml_pme_backend.cpp; Windows on Arm: the QNN EP on the Hexagon NPU or the
// Adreno GPU)
Backend* OpenMl(const pmeng_stream& st, const Options& o, pmeng_output& out, std::string& why);
#ifdef PME_SIDECAR
// a sidecar module (libpushmpc_engine_nvl.so, libpushmpc_engine_ml.so, libpushmpc_engine_apple.dylib): its one engine for frames in host memory, and a
// cheap check whether it would run here (pmeng_sidecar_probe)
Backend* OpenSidecar(const pmeng_stream& st, const Options& o, pmeng_output& out, std::string& why);
// hardware frames the sidecar takes itself (the NVIDIA engine: the decoder's CUDA frames, PMENG_MEM_CUDA)
Backend* OpenSidecarDevice(const pmeng_device& dev, const pmeng_stream& st, const Options& o, pmeng_output& out, std::string& why);
bool ProbeSidecar(const Options& o, std::string& why);
const char* SideEngine();   // a side engine's name in the one store (logic/measure/cost_store.h CostKey::engine)
// What the runner measures of a side engine at a film's size (side_trial.cpp), the most wanted first: the options that make it run that way, and the rows of the store such
// a film writes (with the card's driver). known: these rows are measured
struct TrialKey { std::string name, options, driver; std::function<std::vector<pm::measure::CostKey>()> rows; };
using RowsKnown = std::function<bool(const std::vector<pm::measure::CostKey>&, const std::string& driver)>;
std::vector<TrialKey> TrialsOf(const pm::measure::TrialFilm& f, const RowsKnown& known);
#endif
#ifdef _WIN32
Backend* OpenD3D11(const pmeng_device& dev, const pmeng_stream& st, const Options& o, pmeng_output& out, std::string& why);
#endif

} // namespace pme

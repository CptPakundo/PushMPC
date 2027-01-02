// pmeng_get_api: the C table FFmpeg's vf_pushmpc calls (pmeng.h). Picks the backend per instance:
//   D3D11 frames -> pushcore (Windows) unless backend=portable; Vulkan frames -> the portable GPU engine on the decoder's device;
//   CPU frames   -> the portable CPU engine.
//   CUDA frames   -> NVIDIA's engine (libpushmpc_engine_nvl.so) device to device (Linux, hwdec=nvdec).
// The filter retries a failed hardware open with mem = CPU (its copy fallback), so a reason here is enough.
#include "../../../base/clock.h"   // the one monotonic clock
#include "../../../base/env.h"   // the one environment reader
#include "engine.h"
#include "../../../logic/auto/step/failed.h"
#include "../../../logic/auto/step/patience.h"
#include "../../../platform/display/vrr_active.h"   // WindowHz, WindowSign
#include "../../../platform/gpu/nvidia/cuda_there.h"   // CudaLack
#include "player_screen.h"
#include "../../../platform/os/status_file.h"   // what plays, for the app and the status text
#include "../../../logic/measure/pacing.h"   // the one pacing record of every route
#include "../../../logic/content/content_detect.h"   // CombMeter: the interlace meter of every route (comb_*), sidecars too
#include "pushmpc/cadence_detect.h"   // CadenceMeter: telecine (comb_cadence)
#include "../../../platform/store/settings_watch.h"
#include "bounded_backend.h"
#ifndef PME_SIDECAR
#include "content_tap.h"
#endif
#include "file_pace.h"   // GrainWish, side engines too
#include "seen_backend.h"   // Colour vision assist behind an engine without it
#include "yuv_io.h"
#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <sstream>
#if !defined(_WIN32) && !defined(PME_SIDECAR)
#include <unistd.h>
#include "pmeng_load.h"   // the side engines
#include "forward_backend.h"
#ifndef __APPLE__
#define PME_LINUX_SIDES 1
#endif
#endif

namespace pme {

Options ParseOptions(const char* text)
{
    Options o;
    if (!text) return o;
    std::istringstream in(text);
    std::string line;
    while (std::getline(in, line)) {
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        const size_t eq = line.find('=');
        if (eq == std::string::npos || eq == 0) continue;
        std::string k = line.substr(0, eq);
        for (auto& c : k) c = char(std::tolower(static_cast<unsigned char>(c)));
        o[k] = line.substr(eq + 1);
    }
    return o;
}
std::string Opt(const Options& o, const char* key, const std::string& def)
{
    auto it = o.find(key);
    return it == o.end() || it->second.empty() ? def : it->second;
}
void Log(const std::string& line)
{
    const char* path = pm_env("PUSHMPC_ENGINE_LOG");
    if (!path || !*path) return;
    static std::mutex m;
    std::lock_guard<std::mutex> lk(m);
    if (FILE* f = std::fopen(path, "ab")) { std::fprintf(f, "%s\n", line.c_str()); std::fclose(f); }
}

} // namespace pme

namespace {

// one picture of an engine in its own 8 bits, on its way to an output of 10
struct Shallow {
    pme::yuv::Planes at; std::vector<uint8_t> pairs; uint32_t fmt;   // pairs: the colours of NV12
    Shallow(uint32_t f, uint32_t w, uint32_t h) : fmt(f) { at.Resize(int(w), int(h), 8); if (pme::yuv::Semi(f)) pairs.resize(at.stride[1] * 2 * size_t((h + 1) / 2)); }
    pmeng_image Image()
    {
        pmeng_image i = pmSized<pmeng_image>(); i.mem = PMENG_MEM_CPU; i.fmt = fmt; i.width = uint32_t(at.w); i.height = uint32_t(at.h); pme::yuv::PointTo(at, i);
        if (!pairs.empty()) { i.data[1] = pairs.data(); i.linesize[1] = ptrdiff_t(at.stride[1] * 2); i.data[2] = nullptr; i.linesize[2] = 0; }
        return i;
    }
    void To(const pmeng_image& dst) { if (!pairs.empty()) pme::yuv::ToPlanar(Image(), fmt, at); pme::yuv::FromPlanar(at, dst.fmt, dst); }
};

struct Instance {
    pme::Backend* b = nullptr;
    // the user's changes while the film plays, for every engine without a watch of its own (Route() names it): the filter is opened again (pmeng_output.reopen)
    std::optional<pm::StoredWatch> watch;
    pmeng_output opened{};
    bool reopen = false, unwatched = false;   // unwatched: Colour vision assist waits for somebody who watches (Unwatched)
    pm::live::Lack hdrLate;    // HDR went in this film, and why
    std::string err;
    pm_pacing_run pacing{};    // the pictures handed to the filter: pts only, so neither the due time nor the player's request is known here
    pmeng_out_info next{};     // the picture the next Write takes
    pme::Watched film;         // whether the film keeps up, for every engine that leaves it to this module (Backend::Film)
    std::deque<int64_t> came; uint64_t cameFrom = 0;   // the source pictures' times by their number, 100 ns: the newest ones
#ifndef PME_SIDECAR
    // ContentDetect on this stream's frames (a sidecar module's frames are measured by the module that loaded it)
    std::shared_ptr<pme::ContentTap> tap;
    uint32_t tapSeen = 0;
    pm::live::Held live;      // what plays, for the app and the status text, over the filter's rebuild at every seek; pushcore tells it itself (d3d11_backend.cpp)
    pm::live::Facts plays;    // ... as it was opened: the film's size and rate
#endif
    int64_t aloneUs = 0;       // so much of the film was handed on without the engine (without)
    uint32_t mem = PMENG_MEM_CPU;   // of the pictures that come
    std::shared_ptr<Shallow> shallow;   // an engine that gives 8 bits where the host's output has 10 (out_depth)
    std::string file, engine;  // the player's number of the film, and the engine's name (pmeng_output.engine), once it is open
    pme::Options said;         // the options it runs with, as the player last said them (Set)
    // the engine itself failed: one of its calls did, or it has taken no picture and given none since it was last asked to (busy). Else it was the host that could not go on (without)
    bool broke = false, busy = false, left = false;   // left: one never came back, and the engine with all it was lent is out of reach (bounded_backend.h)
    bool Bad() const { return broke || busy; }
    // how long it may be busy (patience.h). started: since the open or the last flush
    pm::step::Patience patience; pm::step::Started started; double frameMs = 0;
    // is its film written to a file (Writes)? A second into it the program is asked for a window: a player's comes with its first picture
    bool writes = false, seen = false; double lookAt = pm::MonoS() + 1; std::string why;   // seen: a window was, at the last look; why: what the answer goes by
    void Moved() { busy = false; patience.Moved(pm::MonoS(), !started || b->Starting()); }
    void Took(double ms) { if (started && !b->Starting()) patience.Took(ms); }   // ... and one of its calls
    struct Lent { void (*back)(void* its) = nullptr; void* its = nullptr; };
    std::shared_ptr<Lent> lent = std::make_shared<Lent>();   // who is told when a call that was left has come back (pmeng.h lent): the engine's thread has it too, this instance may be gone by then
    void Left();
    int Call(int r) { broke = broke || r < 0; return r; }   // each of its calls that hands a picture over
};
// the playing speed among them: the film's, wherever it is told
#ifndef PME_SIDECAR
// what a description says does not run: an engine of this module told the record itself, a side engine's module has none
void TellLack(Instance* in, const pmeng_output& out)
{
    if (!out.lacks[0]) return;
    for (const pm::live::Lack& l : pm::live::ReadLacks(out.lacks)) { in->live->Lacks(l); if (out.reopen && l.row == pme::kSdrToHdr) pme::FilmLate(); }
}
#endif
void SpeedSaid(Instance* in)
{
    const double times = pme::OptNumber(in->said, "speed");
    if (in->film.film) in->film.film->Speed(times, pm::MonoS()); else in->b->Speed(times);
}

// the engines that failed in the film that plays (logic/auto/step/failed.h), by the player's number of the file and what the user asked for when the last one failed: their settings as
// that open read them, and the engine they named
struct Asked { pm::Settings set; std::string engine; bool operator==(const Asked&) const = default; };
Asked AskedIn(const pme::Options& o) { return { pm::EnginePart(pmvs::SettingsWith([&](const char* n) { return pme::Opt(o, n); }, pm::kRoutePcMpv)), pme::Opt(o, "backend", "auto") }; }
pm::step::FailedEngines<Asked>& Failed() { static auto* f = new pm::step::FailedEngines<Asked>(); return *f; }   // never destroyed, as Told
// ... and the calls that never came back, whichever they were (its end is one too): each may cost a second of the film and the pictures it holds, so after two there is no third, also in a
// player that gives its films no names: they are one here, until the user asks for something else
pm::step::FailedEngines<Asked>& Stuck() { static auto* f = new pm::step::FailedEngines<Asked>("no name"); return *f; }
// an engine that a call of an earlier film stands in is not opened for this one: the film's record says so, beside whatever plays in its place, and an open that comes to nothing (pmeng_output.lacks),
// from which a side engine's module, which has no record, tells who loaded it
thread_local bool t_stood = false;   // the open that runs on this thread was refused such an engine
void NotOpened(const pm::live::Lack& l)   // l: of this kind, else it is none of an open's business
{
    if (l != pm::live::EngineAway()) return;
    t_stood = true;
#ifndef PME_SIDECAR
    pm::live::Held::Lacks(l);
#endif
}
// every engine is opened, or looked at, through here: engine, its name (pmeng_output.engine); go: whatever answers with it. One that is out in this film, or stands in a call, answers nothing, and why says so
template <class Go> auto Candidate(const pme::Options& o, const char* engine, std::string& why, Go&& go) -> decltype(go())
{
    if (pme::EnginesAway::Is(engine)) { why = "a call of it has not come back yet"; NotOpened(pm::live::EngineAway()); return {}; }
    const std::string file = pme::Opt(o, "file");
    return Stuck().Out(file, AskedIn(o), engine, why) || Failed().Out(file, AskedIn(o), engine, why) ? decltype(go()){} : go();
}

constexpr double kWrittenMs = 60000;   // how long an engine may take for a film that is written to a file: nobody sits in front of it, and what one that is only slow does not add is missing there for good
bool Writes(Instance* in);
// what of the instance's its engine uses
std::shared_ptr<void> Tapped(const Instance* in)
{
#ifndef PME_SIDECAR
    return std::make_shared<std::pair<std::shared_ptr<pme::ContentTap>, std::shared_ptr<Shallow>>>(in->tap, in->shallow);
#else
    return in->shallow;
#endif
}
void Instance::Left()
{
    left = broke = true; film = {};   // the film it was judged by is the engine's own
    Stuck().Note(file, AskedIn(said), engine, "a call of it did not come back");
#ifndef PME_SIDECAR
    pm::live::Facts off; off.off = pm::live::kLeft; live->Say(off);
#endif
}
// what the film hears (logic/auto/step/playing.h): the engine's work, any of it, and each source picture it took. A late one is late by the clock, since this filter knows no due times
struct FilmWork {
    Instance* in; int64_t from = pm::Mono100ns(); bool counts = true;
    ~FilmWork() { if (in->film.film && counts) in->film.film->Worked(double(pm::Mono100ns() - from) / 1e4); }
};
void FilmCame(Instance* in, int64_t ptsUs)
{
    constexpr size_t kTimes = 64;   // more than any engine holds back
    if (!in->film.film) return;
    in->came.push_back(ptsUs * 10);
    while (in->came.size() > kTimes) in->came.pop_front(), ++in->cameFrom;
}
void FilmHanded(Instance* in, int64_t now)
{
    const pmeng_out_info& o = in->next; const auto at = [&](uint64_t s) { return in->came[size_t(s - in->cameFrom)]; };
    if (!in->film.film || o.source < in->cameFrom || o.source - in->cameFrom >= in->came.size()) return;
    int64_t media = at(o.source);
    if (o.subframe && o.multiplier && o.source > in->cameFrom) { const int64_t before = at(o.source - 1); media = before + (media - before) * int64_t(o.subframe) / int64_t(o.multiplier); }
    using pm::step::PlayingFilm;
    if (in->film.film->Handed({ .handoff = now }, media, int64_t(o.source), in->film.ours ? int(o.multiplier) : 1) != PlayingFilm::Gives::Step || in->film.film->film.Step() != pm::step::kHdrStep) return;
    // not even the film's own pictures keep up with HDR: the player opens the filter again, without it for the rest of this film (Describe says so, from a side engine too)
    const auto [took, left] = in->film.film->film.Took(); in->film.film->film.StepGiven(double(now) / double(pm::measure::kSecond));
    in->reopen = true; in->hdrLate = took > left ? pm::live::Lack{ pme::kSdrToHdr, "slow", took, left } : pm::live::Lack{ pme::kSdrToHdr, "other" };
}

// what the player said last while a stream ran (pmeng.h set); an open with older options takes it
struct Told { std::mutex m; pme::Options o; };
Told& LastTold() { static Told* t = new Told(); return *t; }   // never destroyed: a filter may close after the statics
int Said(const pme::Options& o) { return std::atoi(pme::Opt(o, "say", "0").c_str()); }

const char* Version() { return "pushmpc-engine 1 (" __DATE__ ")"; }

#if !defined(_WIN32) && !defined(PME_SIDECAR)
// ---- the side engines next to this module, each an engine module of its own (pmeng.h), so it can be built elsewhere and
// needs only what it uses; loaded on first use. Linux: NVIDIA's Video Effects through CUDA, PushFlow through pmml (the release
// job builds them with the kernels and pmml). macOS: VideoToolbox (macOS 13.3+ to load; its self-test decides whether it runs).
struct Sidecar {
    pme::EngineModule m;
    int (*probe)(const char* options, char* why, uint32_t size) = nullptr;
};
enum Side { kNvl, kMl, kApple };
void SelfAnchor() {}
const Sidecar& LoadSidecar(Side which)
{
    static const char* const kFiles[] = { "libpushmpc_engine_nvl.so", "libpushmpc_engine_ml.so", "libpushmpc_engine_apple.dylib" };
    static Sidecar sc[3];
    static std::once_flag once[3];
    std::call_once(once[which], [which] {
        Sidecar& s = sc[which];
        const char* const off = which == kNvl ? pm_env("PUSHMPC_NO_NVL") : which == kMl ? pm_env("PUSHMPC_NO_ML") : nullptr;
        if (off && *off == '1') { s.m.why = std::string(kFiles[which]) + " switched off (environment)"; return; }
        const std::string path = pme::FolderOf(reinterpret_cast<void*>(&SelfAnchor)) + kFiles[which];
        if (access(path.c_str(), R_OK) != 0) { s.m.why = "not in this download (" + path + ")"; return; }
        s.m = pme::LoadEngineModule(path);
        if (s.m) s.probe = reinterpret_cast<int (*)(const char*, char*, uint32_t)>(dlsym(s.m.dl, "pmeng_sidecar_probe"));
    });
    return sc[which];
}
std::string OptionsText(const pme::Options& o)
{
    std::string t;
    for (const auto& kv : o) t += kv.first + "=" + kv.second + "\n";
    return t;
}
#ifdef PME_LINUX_SIDES
bool ProbeSidecarOf(Side which, const pme::Options& o, std::string& why)
{
    const Sidecar& s = LoadSidecar(which);
    if (!s.m) { why = s.m.why; return false; }
    if (!s.probe) return true;
    char b[512] = {};
    const int r = s.probe(OptionsText(o).c_str(), b, sizeof(b));
    why = b;
    return r == 1;
}
#endif
pme::Backend* OpenSidecarOf(Side which, const pmeng_stream& st, const pme::Options& o, pmeng_output& out, std::string& why,
                            const pmeng_device* hw = nullptr)
{
    const Sidecar& s = LoadSidecar(which);
    if (!s.m) { why = s.m.why; return nullptr; }
    pmeng_device cpu = pmSized<pmeng_device>();
    cpu.mem = PMENG_MEM_CPU;
    char err[512] = {};
    out = pmSized<pmeng_output>();
    pme::Options its = o; its.erase("wait_ms");   // this module waits for its calls
    void* h = s.m.api.open(hw ? hw : &cpu, &st, OptionsText(its).c_str(), &out, err, sizeof(err));
    if (!h) { why = err; NotOpened(pm::live::ReadLack(out.lacks)); return nullptr; }
    return new pme::ForwardBackend(&s.m.api, h);
}
template <Side kWhich> pme::Backend* OpenSide(const pmeng_stream& st, const pme::Options& o, pmeng_output& out, std::string& why) { return OpenSidecarOf(kWhich, st, o, out, why); }
#endif

#ifndef PME_SIDECAR
// software frames: backend=auto tries, in order, what can do best on this machine.
//   macOS: VFG-EMA through pmml when the build has the ml engine and it is measured, gate-passed and fits at x2+ (P830),
//          the apple engine (VideoToolbox), PushFlow through pmml, the portable GPU engine on its own Vulkan device
//          (MoltenVK), then the CPU.
//   Linux: NVIDIA's engine (RTX VSR, RTX Video HDR, VFG; libpushmpc_engine_nvl.so) when the card, the driver and NVIDIA's
//          files are there; else PushFlow through pmml (libpushmpc_engine_ml.so, when its runtime is installed) and the
//          portable GPU engine on its own Vulkan device, both opened and measured: the higher multiplier wins (RIFE on a
//          tie: the better picture); else the CPU engine.
//   Windows: the portable GPU engine on its own Vulkan device, else the CPU (pushcore takes the decoder's D3D11 frames).
//   Windows on Arm: NVIDIA's engine (RTX Spark), PushFlow through pmml (QNN EP), the portable GPU engine on its own Vulkan
//          device (Adreno), the CPU engine; D3D11 frames reach this through the filter's copy fallback (no pushcore on ARM64).
// A Vulkan device that is a CPU (lavapipe, SwiftShader) is not used unless vulkan_allow_cpu=1.
// backend=nvidia | ml | apple | portable-vulkan | portable-cpu picks one (falling back to the CPU engine, with the
// reason in the description, when it cannot run).
pme::Backend* OpenSoftware(const pmeng_stream& st, const pme::Options& o, pmeng_output& out, std::string& why)
{
    const std::string backend = pme::Opt(o, "backend", "auto");
    const bool autoPick = backend == "auto";
    std::string tried;
    auto note = [&](const char* name, const std::string& w) { tried += std::string(tried.empty() ? "" : "; ") + name + ": " + w; pme::Log(std::string("software frames: ") + name + " not used: " + w); };
    auto attempt = [&](const char* name, pme::Backend* (*fn)(const pmeng_stream&, const pme::Options&, pmeng_output&, std::string&)) -> pme::Backend* {
        std::string w;   // name: the engine's, and what of it in brackets
        pme::Backend* b = Candidate(o, std::string(name, std::strcspn(name, " ")).c_str(), w, [&] { return fn(st, o, out, w); });
        if (!b) note(name, w);
        return b;
    };
    pme::Backend* b = nullptr;
#ifdef __APPLE__
    // P830: VFG-EMA through pmml first when it is measured at this size, passed its correctness gate and fits at x2 or more
    // (ml_vfg_only: ml_choice.h Ask.vfgOnly), ahead of VideoToolbox: the VapourSynth route's rule (SelectBackend)
    if (autoPick)
        b = attempt("ml (VFG-EMA)", [](const pmeng_stream& s, const pme::Options& op, pmeng_output& ou, std::string& w) {
            pme::Options v = op;
            v["ml_vfg_only"] = "1";
            return pme::OpenMl(s, v, ou, w);
        });
    if (!b && (autoPick || backend == "apple")) b = attempt("apple", OpenSide<kApple>);
#endif
#ifdef PME_LINUX_SIDES
    if (!b && (autoPick || backend == "nvidia")) b = attempt("nvidia", OpenSide<kNvl>);
    if (!b && (autoPick || backend == "ml")) {
        pmeng_output mlOut{};
        std::string w;
        pme::Backend* ml = Candidate(o, "ml", w, [&] { return OpenSide<kMl>(st, o, mlOut, w); });
        if (!ml) note("ml", w);
#ifdef PME_VULKAN
        if (ml && autoPick) {
            // measured against the Vulkan engine: the one that reaches more frames per source frame (RIFE on a tie)
            pmeng_output vkOut = pmSized<pmeng_output>();
            std::string vw;
            pme::Backend* vk = Candidate(o, "portable-vulkan", vw, [&] { return pme::OpenVulkanHost(st, o, vkOut, vw); });
            if (vk && vkOut.multiplier > mlOut.multiplier) {
                pme::Log("software frames: the Vulkan engine reaches x" + std::to_string(vkOut.multiplier) + ", PushFlow x" + std::to_string(mlOut.multiplier) + ": the Vulkan engine");
                note("ml", "PushFlow reaches x" + std::to_string(mlOut.multiplier) + ", the Vulkan engine x" + std::to_string(vkOut.multiplier));
                delete ml; ml = nullptr;
                out = vkOut; b = vk;
            } else {
                pme::Log("software frames: PushFlow reaches x" + std::to_string(mlOut.multiplier) + (vk ? ", the Vulkan engine x" + std::to_string(vkOut.multiplier) : ", the Vulkan engine not available (" + vw + ")") + ": PushFlow");
                delete vk;
            }
        }
#endif
        if (ml) { out = mlOut; b = ml; }
    }
#endif
#ifdef PME_NVL
    // Windows on Arm: NVIDIA's engine first (RTX Spark: VFG + RTX VSR); backend=nvidia takes it for upscaling alone too
    if (backend == "auto" || backend == "nvidia") {
        const bool explicitChoice = backend == "nvidia";
        b = attempt("nvidia", [](const pmeng_stream& s, const pme::Options& op, pmeng_output& ou, std::string& w) { return pme::OpenNvl(s, op, ou, op.count("backend") && op.at("backend") == "nvidia", w); });
        if (!b && explicitChoice) { why = "backend=nvidia: " + tried; return nullptr; }
    }
#endif
    // PushFlow through pmml (Windows on Arm: the QNN EP on the Hexagon NPU or the Adreno GPU), when Setup's measurement
    // says it fits this clip's frame budget; backend=ml takes it unmeasured too
    if (!b && (backend == "auto" || backend == "ml")) {
        b = attempt("ml", [](const pmeng_stream& s, const pme::Options& op, pmeng_output& ou, std::string& w) { return pme::OpenMl(s, op, ou, w); });
        if (!b && backend == "ml" && !pme::SettingsOf(o).vision.On()) { why = "backend=ml: " + tried; return nullptr; }   // else Colour vision assist is still to be laid, by an engine below
    }
#ifdef PME_VULKAN
    bool vk = backend == "portable-vulkan";
#if defined(__APPLE__) || (defined(_WIN32) && (defined(_M_ARM64) || defined(__aarch64__)))
    // macOS (MoltenVK) and Windows on Arm (Adreno's Vulkan driver; pushcore has no ARM64 build): the portable GPU
    // engine on its own device before the CPU engine
    vk = vk || autoPick || backend == "apple" || backend == "ml";
#else
    vk = vk || autoPick || backend == "nvidia" || backend == "ml";
#endif
    if (!b && vk) b = attempt("portable-vulkan", pme::OpenVulkanHost);
#endif
    if (!b) {
        b = Candidate(o, "portable-cpu", why, [&] { return pme::OpenCpu(st, o, out, why); });
        if (b && !tried.empty()) {
            const size_t n = std::strlen(out.description);
            std::snprintf(out.description + n, sizeof(out.description) - n, " (GPU engines not used: %s)", tried.c_str());
        }
    }
    (void)autoPick; (void)attempt;   // unused in builds without the GPU engines
    return b;
}
#endif

void* OpenFull(const pmeng_device* dev, const pmeng_stream* st, const char* options, pmeng_output* out, char* err, uint32_t errSize);
bool Written(const pme::Options& o, std::string* why = nullptr);   // why: what says so
// colours that Colour vision assist moved would stay in a film that is written to a file: no engine here lays it over one. A player whose window comes only with its first picture opens its filter again then (Submit)
void Unwatched(pme::Options& o, bool written)
{
    if (!written || !pme::SettingsOf(o).vision.On()) return;
    o[pme::kUnwatched] = "1"; pme::Log("Colour vision assist: left out, as far as anybody here knows this film is written to a file");
}
uint32_t PatienceNow(void* h);
// the caller's structs on one side, whole ones of this build on the other (pmeng.h). false = it states less than its 1.0 fields
template <class T> bool Take(T& mine, const T* from, uint32_t least)
{
    pmTake(&mine, sizeof(mine), from);
    const bool whole = mine.structSize >= least;
    mine.structSize = sizeof(mine);
    return whole;
}
void* Open(const pmeng_device* dev, const pmeng_stream* st, const char* options, pmeng_output* out, char* err, uint32_t errSize)
{
    pmeng_device d; pmeng_stream s; pmeng_output full{};
    const char* bad = !Take(d, dev, PMENG_DEVICE_1_0) ? "pmeng_device" : !Take(s, st, PMENG_STREAM_1_0) ? "pmeng_stream"
                    : !out || !out->structSize ? "pmeng_output" : nullptr;
    if (bad) { if (err && errSize) std::snprintf(err, errSize, "the caller's %s does not state its size (structSize)", bad); return nullptr; }
    void* h = OpenFull(&d, &s, options, &full, err, errSize);
    pmGive(out, &full, sizeof(full));
    return h;
}
void* OpenFull(const pmeng_device* dev, const pmeng_stream* st, const char* options, pmeng_output* out, char* err, uint32_t errSize)
{
    auto fail = [&](const std::string& why) -> void* {
        if (err && errSize) { std::snprintf(err, errSize, "%s", why.c_str()); }
        pme::Log("open failed: " + why);
        return nullptr;
    };
    if (st->width == 0 || st->height == 0) return fail("bad arguments");
    try {
        pme::Options o = pme::ParseOptions(options);
        {
            Told& t = LastTold();
            std::lock_guard<std::mutex> lk(t.m);
            if (Said(t.o) > Said(o)) for (const auto& [k, v] : t.o) o[k] = v;
        }
        // a host that says nothing of its screen (the bare FFmpeg filter): the one its window is on; no window: each engine's own rule for an unknown rate
        if (pme::OptNumber(o, "display_fps") <= 0) if (const double hz = pmvs::WindowHz(); hz > 0) o["display_fps"] = pm::Printed("%f", hz);
        // Enable, decided once here for every backend: off = no backend, no seed, no probe (the filter passes the video through)
        const bool on = pm::store::Enabled(pm::kRouteCount, [&](const char* n) { return pme::Opt(o, n); });
        if (pme::Opt(o, "ask") == "enabled") {   // the filter that opened while it was off asks again (vf_pushmpc.c off_watch): the answer alone
            if (err && errSize) std::snprintf(err, errSize, "PushMPC is %s", on ? "on" : "off");
            return nullptr;
        }
        if (!on) return fail("PushMPC is off (Enable = 0)");
        // the player's file number (player_file.h): a file= option wins, else the side file PushMPC's mpv scripts write
        // before each file's filters start; a new number starts the held-frame route's gate from zero (d3d11_backend.cpp)
        if (pme::Opt(o, "file").empty()) {
            if (const long long n = pmvs::PlayerFileNumber(); n >= 0) { o["file"] = std::to_string(n); pme::Log("player file " + o["file"] + " (the scripts' side file)"); }
        } else pme::Log("player file " + pme::Opt(o, "file") + " (the file option)");
#ifndef PME_SIDECAR
        if (dev->mem != PMENG_MEM_D3D11) { const bool written = Written(o); pme::ScreenOpens(o, !written); Unwatched(o, written); }   // pushcore's engine reads its screen itself; a side engine is told by its loading module
        if (pme::Opt(o, "ask") == "hdr10") { if (err && errSize) std::snprintf(err, errSize, "an ordinary film %s", pme::AsksHdr(o) ? "leaves as HDR10" : "stays as it is"); return nullptr; }
#endif
#ifndef PME_SIDECAR
        const pm::live::Held live;   // an open that fails leaves nothing behind
        live->Film(pmvs::ParsePlayerFile(pme::Opt(o, "file").c_str()));
        for (const pm::live::Lack& l : pm::live::ReadLacks(pme::Opt(o, "lacks"))) NotOpened(l);   // the host's word of an open before this one, on the decoder's own pictures: that engine is no candidate here
#endif
        t_stood = false;
#ifndef PME_SIDECAR   // a side engine gets the Smoother its loading module already halved
        // deinterlaced in front (the scripts' deinterlaced=1, interlaced input at double rate): a fixed Smoother is the
        // output rate over the source it was set for, so it is halved on the fields (x4 of 30i = x2 of 60p, at least x2)
        if (pme::Opt(o, "deinterlaced") == "1") {
            const int k = pme::SettingsOf(o).smoother;
            if (k >= 2) { o["smoother"] = std::to_string(std::max(2, (k + 1) / 2)); pme::Log("deinterlaced input: frame generation x" + std::to_string(k) + " of the source = x" + o["smoother"] + " of its fields"); }
        }
#endif
        const std::string backend = pme::Opt(o, "backend", "auto");
        out->structSize = sizeof(*out);
        std::string why;
        pme::Backend* b = nullptr;
        if (dev->mem == PMENG_MEM_D3D11) {
#ifdef _WIN32
            if (backend == "portable") return fail("backend=portable: the CPU engine (copy fallback)");
            b = Candidate(o, "pushcore", why, [&] { return pme::OpenD3D11(*dev, *st, o, *out, why); });
#else
            why = "D3D11 frames on a non-Windows build";
#endif
        } else if (dev->mem == PMENG_MEM_VULKAN) {
#ifdef PME_SIDECAR
            return fail("this engine takes frames in host memory (copy fallback)");
#endif
#ifdef PME_LINUX_SIDES
            // NVIDIA's engine does more on an RTX card than the zero-copy engine: it takes the filter's copy fallback
            std::string nw;
            if ((backend == "auto" || backend == "nvidia") && Candidate(o, "nvidia", nw, [&] { return ProbeSidecarOf(kNvl, o, nw); })) return fail("NVIDIA's engine runs here (" + nw + "): the copy fallback");
            if (backend == "nvidia" || backend == "ml") return fail("backend=" + backend + " takes frames in host memory (copy fallback)");
#endif
#ifdef PME_VULKAN
            if (backend == "portable-cpu") return fail("backend=portable-cpu: the CPU engine (copy fallback)");
            b = Candidate(o, "portable-vulkan", why, [&] { return pme::OpenVulkan(*dev, *st, o, *out, why); });
#else
            why = "this module was built without the Vulkan engine";
#endif
        } else if (dev->mem == PMENG_MEM_CUDA) {
            // the decoder's CUDA frames: NVIDIA's engine device to device; anything else takes the copy fallback
#if defined(PME_SIDECAR)
            b = pme::OpenSidecarDevice(*dev, *st, o, *out, why);
#elif defined(PME_LINUX_SIDES)
            if (backend != "auto" && backend != "nvidia") return fail("backend=" + backend + " takes frames in host memory (copy fallback)");
            b = Candidate(o, "nvidia", why, [&] { return OpenSidecarOf(kNvl, *st, o, *out, why, dev); });
            if (!b) why = "NVIDIA's engine on CUDA frames: " + why + " (copy fallback)";
#else
            return fail("CUDA frames: no engine for them in this build (copy fallback)");
#endif
        } else {
#ifdef PME_SIDECAR
            if (pme::EnginesAway::Any()) { why = "a call of it has not come back yet"; NotOpened(pm::live::EngineAway()); } else b = pme::OpenSidecar(*st, o, *out, why);
#else
#if defined(_WIN32) && !defined(PME_NVL)
            if (backend == "nvidia") return fail("backend=nvidia needs D3D11 frames (hwdec=d3d11va)");
#endif
            b = OpenSoftware(*st, o, *out, why);
#endif
        }
        if (b && b->Route() >= 0) {   // without a route: a side engine, whose own module has done it
            const pmvs::PortableSettings s = pme::SettingsOf(o, pm::RouteId(b->Route())); const double fps = pme::FpsOf(*st);
            auto light = b->InFront(); if (light && !b->Sees() && s.vision.On()) light = pme::AroundOf(s, o, *st, fps).Light();   // what a default switched on gives way to the assist
            b = pme::TakeGrainOut(std::unique_ptr<pme::Backend>(b), *st, pme::GrainWish(s, o, fps), light, *out, why);
            if (b) b = pme::LaySeen(std::unique_ptr<pme::Backend>(b), *st, o, *out).release();
        }
        if (!b) { if (t_stood) std::snprintf(out->lacks, sizeof(out->lacks), "%s", pm::live::LackText(pm::live::EngineAway()).c_str()); return fail(why); }
        const uint32_t makes = out->fmt; if (pme::Opt(o, "out_depth") == "10" && out->mem == PMENG_MEM_CPU) out->fmt = pme::yuv::Deep(makes);
        pme::Log(std::string("open: ") + out->engine + ": " + out->description);
        if (b->Route() >= 0) pm::store::TellRoute(pm::RouteId(b->Route()), pme::Log, pm::settings::kAnswer_plays);   // a film that nobody watches has a line of its own (Unwatched)
        auto* inst = new Instance();
        inst->b = b; inst->mem = dev->mem; if (makes != out->fmt) inst->shallow = std::make_shared<Shallow>(makes, out->width, out->height); inst->file = pme::Opt(o, "file"); inst->engine = out->engine;
        inst->patience = pm::step::Patience(inst->file); inst->frameMs = st->fps_num > 0 && st->fps_den > 0 ? 1000.0 * st->fps_den / st->fps_num : 0;
        if (pme::Watched w = b->Film(); w.film && w.hz > 0 && pme::Opt(o, "watched") != "0") {   // 0: nobody watches it, or the caller judges it (VLC)
            w.film->Play(pme::Opt(o, "file"), w.preset, w.fps, w.hz, w.vrr, pm::MonoS(),
                         [name = std::string(out->engine)](const std::string& line) { pme::Log(name + ": " + line); });
            w.film->film.Last(w.hdr ? pm::step::kHdrStep : "");
            inst->film = std::move(w);
        }
        inst->said = o; inst->unwatched = pme::Opt(o, pme::kUnwatched) == "1"; SpeedSaid(inst);
        if (const int route = b->Route(); route >= 0) {
            inst->watch.emplace(pm::RouteId(route), [o](const char* n) { return pme::Opt(o, n); });
            inst->opened = *out;
        }
#ifndef PME_SIDECAR
        // ContentDetect: what the picture is, measured on the frames (option content=off: not measured)
        inst->plays = pm::live::EngineFacts(out->engine, st->width, st->height, out->width, out->height, st->fps_num > 0 && st->fps_den > 0 ? double(st->fps_num) / st->fps_den : 0.0, int(out->multiplier));
        inst->plays.st.hdr = out->hdr_output != 0;
        TellLack(inst, *out); { const std::string engine = pme::Opt(o, "backend", "auto"); inst->live->Lacks(pm::CudaLack(engine == "auto" || engine == "nvidia")); }
        if (dev->mem != PMENG_MEM_D3D11) inst->live->Say(inst->plays);
        if (pme::Opt(o, "content", "auto") != "off") { inst->tap = std::make_shared<pme::ContentTap>(); b->content = inst->tap.get(); }
#endif
        // from here on no call of it holds the film for good. Asked for the last time directly: its film, its settings' watch
        if (const double most = pme::OptNumber(o, "wait_ms"); most > 0) {
            pm::ProgramEnd::Tell([](const std::string& line) { pme::Log(line); });
            inst->b = new pme::BoundedBackend(std::unique_ptr<pme::Backend>(b), { { inst->engine }, [inst, most] { if (Writes(inst)) return std::max(most, kWrittenMs); const uint32_t ms = PatienceNow(inst); return ms ? std::min(double(ms), most) : most; },
                                                                                 [inst](double ms) { inst->Took(ms); }, [inst](const std::string&, bool) { inst->Left(); }, [to = inst->lent] { if (to->back) to->back(to->its); }, Tapped(inst) });
        }
        return inst;
    } catch (const std::exception& e) {
        return fail(std::string("exception: ") + e.what());
    } catch (...) {
        return fail("unknown exception");
    }
}

#define GUARD(expr) try { return (expr); } catch (const std::exception& e) { in->err = e.what(); return in->Call(PMENG_ERROR); } catch (...) { in->err = "unknown exception"; return in->Call(PMENG_ERROR); }

bool TakeImage(Instance* in, pmeng_image& full, const pmeng_image* im)
{
    const bool ok = Take(full, im, PMENG_IMAGE_1_0);
    if (!ok) in->err = "the caller's pmeng_image does not state its size (structSize)";
    return ok;
}
int Submit(void* h, const pmeng_image* src, int64_t pts, uint32_t flags)
{
    auto* in = static_cast<Instance*>(h);
    pmeng_image full;
    if (!in || !TakeImage(in, full, src)) return PMENG_ERROR;
    src = &full;
    try {
        if (in->watch && !in->reopen) in->reopen = in->watch->Changed();
        if (in->unwatched && !in->reopen) (void)Writes(in), in->reopen = in->seen;
#ifndef PME_SIDECAR
        if (in->watch) in->live->box.Look(in->watch->Last());
#endif
        if (in->film.film && (flags & PMENG_SUBMIT_DISCONTINUITY) && !in->came.empty()) in->film.film->Seek(pm::MonoS());
        const int r = [&] { FilmWork w{ in }; const int got = in->Call(in->b->Submit(*src, pts, flags)); w.counts = got == PMENG_OK; return got; }();
        if (r == PMENG_BUSY) in->busy = true, in->patience.Busy(pm::MonoS()); else if (r == PMENG_OK && in->busy) in->Moved();
        if (r == PMENG_OK) FilmCame(in, pts);
#ifndef PME_SIDECAR
        if (in->tap) {
            // frames in host memory: measured here, after the engine took the frame (a BUSY frame comes again)
            if (r == PMENG_OK && src->mem == PMENG_MEM_CPU) pme::TapCpuFrame(*in->tap, *src, double(pts) / 1e6, (flags & PMENG_SUBMIT_DISCONTINUITY) != 0);
            const pme::ContentTap::Snapshot s = in->tap->Poll();
            if (s.serial != in->tapSeen) { in->tapSeen = s.serial; in->b->OnContent(s.cls, s.cg, s.conf); }
        }
#endif
        return r;
    } catch (const std::exception& e) { in->err = e.what(); return in->Call(PMENG_ERROR); } catch (...) { in->err = "unknown exception"; return in->Call(PMENG_ERROR); }
}
int PeekNoted(Instance* in, pmeng_out_info& full, uint32_t timeoutMs)
{
    const FilmWork w{ in };
    const int r = in->Call(in->b->Peek(full, timeoutMs));
    if (r == 1) { in->next = full; if (in->busy) in->Moved(); if (full.generated == pme::kHeld) in->started.Held(); else in->started.Gave(full.generated != 0); full.generated = in->next.generated = full.generated ? 1 : 0; }
    return r;
}
int PeekFull(Instance* in, pmeng_out_info& full, uint32_t timeoutMs) { GUARD(PeekNoted(in, full, timeoutMs)) }
int Peek(void* h, pmeng_out_info* info, uint32_t timeoutMs)
{
    auto* in = static_cast<Instance*>(h);
    if (!in || !info) return PMENG_ERROR;
    if (!info->structSize) { in->err = "the caller's pmeng_out_info does not state its size (structSize)"; return PMENG_ERROR; }
    pmeng_out_info full{};
    const int r = PeekFull(in, full, timeoutMs);
    if (r == 1) pmGive(info, &full, sizeof(full));
    return r;
}
int WriteNoted(Instance* in, const pmeng_image& dst)
{
    const int r = [&] {
        const FilmWork w{ in }; if (!in->shallow) return in->Call(in->b->Write(dst));
        const std::shared_ptr<Shallow> s = in->shallow; const int wrote = in->Call(in->b->Write(s->Image())); if (wrote == PMENG_OK) s->To(dst);
        return wrote; }();
    const int64_t now = pm::Mono100ns();
    if (r == PMENG_OK) FilmHanded(in, now);
    if (r == PMENG_OK) pm_pacing_note(&in->pacing, { .ready = now, .handoff = now });
#ifndef PME_SIDECAR
    if (r == PMENG_OK) in->live->Handed(now, in->plays.fps > 0 ? 1000.0 / (in->plays.fps * std::max(1u, in->next.multiplier)) : 0.0, in->next.generated != 0);
#endif
    return r;
}
int Write(void* h, const pmeng_image* dst)
{
    auto* in = static_cast<Instance*>(h);
    pmeng_image full;
    if (!in || !TakeImage(in, full, dst)) return PMENG_ERROR;
    GUARD(WriteNoted(in, full))
}
int Skip(void* h)
{
    auto* in = static_cast<Instance*>(h);
    if (!in) return PMENG_ERROR;
    GUARD(in->b->Skip())
}
uint32_t Pending(void* h)
{
    auto* in = static_cast<Instance*>(h);
    try { return in ? in->b->Pending() : 0; } catch (...) { return 0; }
}
int Flush(void* h)
{
    auto* in = static_cast<Instance*>(h);
    if (!in) return PMENG_ERROR;
#ifndef PME_SIDECAR
    in->live->Seek();
#endif
    in->started.Again();
    GUARD(in->b->Flush())
}
int End(void* h)
{
    auto* in = static_cast<Instance*>(h);
    if (!in) return PMENG_ERROR;
    try {
        if (in->b) pme::Log("close: " + in->b->Stats() + "; " + pm::PacingText(in->pacing));
#ifndef PME_SIDECAR
        if (in->tap) pme::Log("close: " + in->tap->Describe());
#endif
        delete in->b;
    } catch (...) {}
    const bool left = in->left;
    delete in;
    return left ? PMENG_STUCK : PMENG_OK;
}
void Close(void* h) { (void)End(h); }
void LentTo(void* h, void (*back)(void* its), void* its) { *static_cast<Instance*>(h)->lent = { back, its }; }   // before any call that could be left, so no lock
const char* LastError(void* h)
{
    auto* in = static_cast<Instance*>(h);
    if (!in) return "no instance";
    if (in->b && !in->b->err.empty()) in->err = in->b->err;
    return in->err.c_str();
}
int Finish(void* h)
{
    auto* in = static_cast<Instance*>(h);
    if (!in) return PMENG_ERROR;
    GUARD(in->b->Finish())
}
int DescribeFull(Instance* in, pmeng_output& full) { GUARD(in->b->Describe(full)) }
int Describe(void* h, pmeng_output* out)
{
    auto* in = static_cast<Instance*>(h);
    if (!in || !out) return PMENG_ERROR;
    pmeng_output full = pmSized<pmeng_output>();
    int r = DescribeFull(in, full);
    if (in->reopen && r >= 0) {
        if (r == 0) full = in->opened;
        full.reopen = r = 1;
        if (!in->hdrLate.row.empty()) std::snprintf(full.lacks, sizeof(full.lacks), "%s", pm::live::LackText(in->hdrLate).c_str());
    }
#ifndef PME_SIDECAR
    if (r == 1) TellLack(in, full);
#endif
    if (r == 1) pmGive(out, &full, sizeof(full));
    return r;
}
int SetNow(Instance* in, pme::Options o)
{
#ifndef PME_SIDECAR
    // the screen is the film's: no engine opens again for it but where HDR was made of an ordinary film and the screen shows none
    if (const auto said = pme::ScreenOf(o); said && in->mem != PMENG_MEM_D3D11) {
        pmeng_output now = pmSized<pmeng_output>(); if (in->b && DescribeFull(in, now) != 1) now = in->opened;
        if (pme::ScreenSays(*said) && now.hdr_output && now.transfer == pme::kPq) in->reopen = true;
        for (const char* k : pme::kScreenWords) { if (o.count(k)) in->said[k] = o[k]; o.erase(k); }
        if (o.empty()) return 1;
    }
#endif
    const auto differs = [&](const char* k) { return pme::Opt(o, k, pme::Opt(in->said, k)) != pme::Opt(in->said, k); };
    const bool more = std::any_of(o.begin(), o.end(), [&](const auto& kv) { return kv.first != "say" && kv.first != "speed" && kv.first != "most" && kv.first != "lacks" && differs(kv.first.c_str()); });
    if (more && !in->b->Set(o)) return in->left ? PMENG_STUCK : 0;   // another speed alone is the film's: no engine opens again for it
    if (differs("most") && !in->b->Takes(std::atoi(pme::Opt(o, "most").c_str()))) return in->left ? PMENG_STUCK : 0;
    const bool speed = differs("speed");
#ifndef PME_SIDECAR
    if (differs("lacks")) for (const pm::live::Lack& l : pm::live::ReadLacks(pme::Opt(o, "lacks"))) in->live->Lacks(l);   // the host has the stage itself (pmeng.h own_pictures)
#endif
    for (const auto& [k, v] : o) in->said[k] = v;
    if (speed) SpeedSaid(in);
    Told& t = LastTold();
    std::lock_guard<std::mutex> lk(t.m);
    t.o = o;
    return 1;
}
int Set(void* h, const char* options)
{
    auto* in = static_cast<Instance*>(h);
    if (!in || !options) return PMENG_ERROR;
    GUARD(SetNow(in, pme::ParseOptions(options)))
}
int Stats(void* h, char* buf, uint32_t size)
{
    auto* in = static_cast<Instance*>(h);
    if (!in || !buf || !size) return PMENG_ERROR;
    try { std::snprintf(buf, size, "%s", in->b ? in->b->Stats().c_str() : in->err.c_str()); } catch (...) { buf[0] = 0; }
    return in->left ? PMENG_STUCK : PMENG_OK;
}
// is the film written to a file? The host's own word (our mpv script knows an encode, and names the full screen state where it plays), else a sure sign: who plays has a window. A display's
// rate is none: a conversion is told one too
bool HostSays(const pme::Options& o) { return pme::Opt(o, "written") == "1" || !pme::Opt(o, "display_fs").empty(); }
bool Written(const pme::Options& o, std::string* why)
{
    const bool said = HostSays(o); const std::string sign = said ? "the player says so" : pmvs::WindowSign();
    if (why) *why = sign.empty() ? "no window of this program is seen" : sign;
    return said ? pme::Opt(o, "written") == "1" : sign.empty();
}
bool Writes(Instance* in)   // for each of its calls, so a window that was seen at two looks is not looked for again
{
    if (const double now = pm::MonoS(); now >= in->lookAt || (in->why.empty() && HostSays(in->said))) {
        std::string why; in->writes = Written(in->said, &why);
        if (why != in->why) pme::Log(std::string("the film counts as ") + (in->writes ? "written to a file: " : "played: ") + why);
        in->why = why; in->lookAt = in->writes || !in->seen ? now + 1 : std::numeric_limits<double>::infinity(); in->seen = !in->writes;
    }
    return in->writes || pme::Opt(in->said, "written") == "1";
}
int WithoutNow(Instance* in, const char* why)
{
    const bool ends = in->b != nullptr;
    if (in->b) {
        in->err = why && *why ? why : LastError(in);
        pme::Log(std::string(in->Bad() ? "the engine failed in the film, which goes on without it: " : "the film goes on without its engine, which has not failed: ") + in->engine + ": " + in->err + "; " + in->b->Stats() + "; " + pm::PacingText(in->pacing));
        if (in->Bad()) Failed().Note(in->file, AskedIn(in->said), in->engine, in->err);
        in->film = {}; in->b->failed = true;
        delete in->b; in->b = nullptr;   // in this order: its end is a call too, with a time of its own (PatienceNow, Took)
#ifndef PME_SIDECAR
        in->plays.off = L"the engine stopped (" + pm::stored::Wide(in->err) + L")"; in->plays.outW = in->plays.w; in->plays.outH = in->plays.h;
#endif
    }
#ifndef PME_SIDECAR
    if (!in->watch) in->watch.emplace(pm::kRoutePcMpv);   // an engine that watched for itself
    if (in->watch->Changed()) in->reopen = true;
    in->live->box.Look(in->watch->Last());
    in->live->Say(in->plays);
    in->live->Handed(pm::Mono100ns(), in->plays.fps > 0 ? 1000.0 / in->plays.fps : 0.0, false);
#endif
    if (ends && in->left) return PMENG_STUCK;
    in->aloneUs += int64_t(1000 * (in->frameMs > 0 ? in->frameMs : 1000 / pm::kFilmFps));
    std::string out; const bool due = in->Bad() && in->aloneUs >= Failed().kAgainUs, again = due && Written(in->said) && !Failed().Out(in->file, AskedIn(in->said), in->engine, out);
    if (due && !again) in->aloneUs = 0;   // asked again after as much of the film, not at every picture
    return in->reopen ? 1 : again ? 2 : PMENG_OK;
}
int Without(void* h, const char* why)
{
    auto* in = static_cast<Instance*>(h);
    if (!in) return PMENG_ERROR;
    GUARD(WithoutNow(in, why))
}
uint32_t PatienceNow(void* h)
{
    auto* in = static_cast<Instance*>(h);
    try { return !in || !in->b || !in->started || in->b->Starting() ? 0 : uint32_t(Writes(in) ? kWrittenMs : in->patience.Ms(in->frameMs)); } catch (...) { return 0; }
}

// interlaced input and telecine: the meters of content_detect.h (field combing) and
// cadence_detect.h (2:3 pulldown), one pair per filter instance, no engine needed. comb_push feeds both while either
// measures; it returns the combing verdict, comb_cadence the cadence verdict
// flag (comb_flag): the stream's flag for the next push only, -1 again after it
struct CombState { pushmpc::content::CombMeter comb; pushmpc::content::CadenceMeter cad; int flag = -1; };
void* CombNew() { try { return new CombState(); } catch (...) { return nullptr; } }
int CombPush(void* c, const uint8_t* luma, ptrdiff_t stride, uint32_t w, uint32_t h, uint32_t bps, uint32_t shift)
{
    auto* s = static_cast<CombState*>(c);
    if (!s) return 0;
    const int flag = s->flag;
    s->flag = -1;
    if (!luma) return 0;
    try {
        if (bps > 1) {
            const auto* y = reinterpret_cast<const uint16_t*>(luma);
            if (s->cad.verdict() == pushmpc::content::CadenceMeter::kMeasuring) s->cad.Push(y, stride / 2, int(w), int(h), int(shift));
            return int(s->comb.Push(y, stride / 2, int(w), int(h), int(shift), flag));
        }
        if (s->cad.verdict() == pushmpc::content::CadenceMeter::kMeasuring) s->cad.Push(luma, stride, int(w), int(h), 0);
        return int(s->comb.Push(luma, stride, int(w), int(h), 0, flag));
    } catch (...) { return int(s->comb.verdict()); }
}
void CombFlag(void* c, int flag)
{
    if (auto* s = static_cast<CombState*>(c)) s->flag = flag > 0 ? 1 : flag == 0 ? 0 : -1;
}
int CombSkipped(void* c)
{
    auto* s = static_cast<CombState*>(c);
    return s ? s->comb.skippedDoubled() : 0;
}
void CombCounts(void* c, int* measured, int* combed)
{
    auto* s = static_cast<CombState*>(c);
    if (measured) *measured = s ? s->comb.measured() : 0;
    if (combed) *combed = s ? s->comb.combed() : 0;
}
void CombFree(void* c) { delete static_cast<CombState*>(c); }
int CombCadence(void* c, int* measured, int* combed, int* phase, int* tff)
{
    auto* s = static_cast<CombState*>(c);
    if (measured) *measured = s ? s->cad.measured() : 0;
    if (combed) *combed = s ? s->cad.combed() : 0;
    if (phase) *phase = s ? s->cad.phase() : 0;
    if (tff) *tff = s ? (s->cad.topFieldFirst() ? 1 : 0) : 1;
    return s ? int(s->cad.verdict()) : 0;
}
void CombOrder(void* c, int* judged, int* top, int* bottom)
{
    auto* s = static_cast<CombState*>(c);
    if (judged) *judged = s ? s->comb.parityMeasured() : 0;
    if (top) *top = s ? s->comb.topFirst() : 0;
    if (bottom) *bottom = s ? s->comb.bottomFirst() : 0;
}

const pmeng_api kApi = { sizeof(pmeng_api), PMENG_NOW, PMENG_OLDEST, Version, Open, Submit, Peek, Write, Skip, Pending, Flush, Close, LastError, Stats, Finish,
                         CombNew, CombPush, CombCounts, CombFree, CombCadence, CombOrder, CombFlag, CombSkipped, Describe, Set, Without, PatienceNow, End, LentTo };

} // namespace

#ifdef PME_SIDECAR
extern "C" PMENG_EXPORT int pmeng_sidecar_probe(const char* options, char* why, uint32_t size)
{
    try {
        std::string w;
        const bool ok = pme::ProbeSidecar(pme::ParseOptions(options), w);
        if (why && size) std::snprintf(why, size, "%s", w.c_str());
        return ok ? 1 : 0;
    } catch (...) { return 0; }
}
#endif

extern "C" PMENG_EXPORT const pmeng_api* pmeng_get_api(uint32_t)
{
    return &kApi;
}

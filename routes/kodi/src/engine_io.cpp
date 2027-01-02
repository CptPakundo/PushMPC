// engine_io.cpp: the engine, and the size and depth it works in
#include "adapter.h"

namespace pmkodi {

namespace {
// the output: the engine's size (the film's where it only changes the light or the colours), twice that on the test path
void IoOutput(CodecSys* sys)
{
    Io& io = sys->io;
    io.realFromEngine = io.eng && (io.eng->OutWidth() != io.w || io.eng->OutHeight() != io.h || io.eng->Hdr() || io.eng->LaysSeen());
    io.outW = (io.realFromEngine ? io.eng->OutWidth() : io.w) * (io.test2x ? 2 : 1);
    io.outH = (io.realFromEngine ? io.eng->OutHeight() : io.h) * (io.test2x ? 2 : 1);
}
void IoTells(CodecSys* sys)   // another engine than the plan's took over
{
    const Io& io = sys->io;
    EngineRuns(sys->in, io.eng.get(), io.cfg.width, io.cfg.height, io.outW, io.outH, PaceK(sys));
}
} // namespace

void IoOpen(CodecSys* sys)
{
    sys->io.cfg = EngineConfig(sys->in);
    sys->io.eng = TakeEngine(sys->in);
    if (!ToldHdr10(sys->in)) sys->io.cfg.sdrToHdr = 0;   // nor does an engine that comes later in this film make any
    sys->io.test2x = Config(sys->in)[ks::kKodi_kodiUpscale] == Value(ks::kKodi_kodiUpscale, "X2");
}
void IoClose(CodecSys* sys) { BetweenAsk(sys); sys->io.eng.reset(); }
void EngineOpen(CodecSys* sys, bool anew)
{
    IoOpen(sys);
    AnimeOpen(sys, anew);
#if defined(_WIN32)
    PcOpen(sys);
#endif
    PaceOpen(sys);
    if (Eng(sys)) Eng(sys)->SetDedup(DedupWanted(sys));
    PicsOpen(sys);
}
// the pictures made so far went out (decoder.cpp); the decoder goes on, so nothing of the film is lost
void EngineAgain(CodecSys* sys)
{
    Log(ADDON_LOG_INFO, "%s while the film plays: the engine opens again now", HdrTurned(sys) ? "the film's own colours are back" : "a setting changed");
    sys->hdr.turned = false; const bool user = OptionsChanged(sys->in);   // else the film goes on with what it gave up
    HeldReset(sys);
    ReleaseImports(sys);
    AnimeClose(sys);
    IoClose(sys);
    PlanUserSet(sys->in);
    EngineOpen(sys, user);
    if (PicsReady(sys)) IoSetup(sys, sys->io.w, sys->io.h, sys->io.bits);
    Log(ADDON_LOG_INFO, "runs from here: x%d, output %dx%d", PaceK(sys), OutW(sys), OutH(sys));
}
pmk::IEngine* Eng(const CodecSys* sys) { return sys->io.eng.get(); }
const pmk::EngineCfg& EngCfg(const CodecSys* sys) { return sys->io.cfg; }
int WorkW(const CodecSys* sys) { return sys->io.w; }
int WorkH(const CodecSys* sys) { return sys->io.h; }
int WorkBits(const CodecSys* sys) { return sys->io.bits; }
int WorkBps(const CodecSys* sys) { return sys->io.bits > 8 ? 2 : 1; }
AVPixelFormat WorkFormat(const CodecSys* sys) { return sys->io.bits > 8 ? AV_PIX_FMT_YUV420P10LE : AV_PIX_FMT_YUV420P; }
int OutBits(const CodecSys* sys) { return Hands10(sys) ? pm::hdr::SdrToHdr10::kBits : WorkBits(sys); }
int OutW(const CodecSys* sys) { return sys->io.outW; }
int OutH(const CodecSys* sys) { return sys->io.outH; }
bool RealFromEngine(const CodecSys* sys) { return sys->io.realFromEngine; }
bool Test2x(const CodecSys* sys) { return sys->io.test2x; }

// a new engine at the same output size (the anime model on / off / cheaper): the output size and the multiplier as
// that engine can run them, no pair across the swap, the anime model's warm-up again
void SwapEngine(CodecSys* sys, std::unique_ptr<pmk::IEngine> e, const pmk::EngineCfg& c2)
{
    e->pace = std::move(sys->io.eng->pace);   // the file's cadences and the plan go on
    sys->io.eng = std::move(e); sys->io.cfg = c2;
    PaceClamp(sys, sys->io.eng->MaxK());   // from the open's k: a swap back restores it
    sys->io.eng->SetDedup(DedupWanted(sys));                              // held-frame repair on the new engine too
    PicsLend(sys);
    IoOutput(sys);
    IoTells(sys);
    PrevDrop(sys);
    Plays(sys).NewGraph(pm::step::LateFilm::kWarmUp, false);
}

void IoSetup(CodecSys* sys, int w, int h, int bits)
{
    sys->io.w = w; sys->io.h = h; sys->io.bits = bits;
    PicsAlloc(sys);
    ReleaseImports(sys);
#if defined(_WIN32)
    if (PcOn(sys)) {   // pushcore's output: the source size, or its upscaler's fixed size
        sys->io.realFromEngine = PcRoute(sys)->Upscales(); sys->io.outW = PcRoute(sys)->OutWidth(); sys->io.outH = PcRoute(sys)->OutHeight();
        PrevDrop(sys);
        PcDropWaiting(sys);
        return;
    }
#endif
    const bool other = sys->io.cfg.enable && (!sys->io.eng || w != sys->io.cfg.width || h != sys->io.cfg.height || bits != sys->io.cfg.bits);
    if (other) {
        // the stream changed size or depth mid-way (rare): a new engine for the new pictures
        sys->io.cfg.width = w; sys->io.cfg.height = h; sys->io.cfg.bits = bits;
        sys->io.eng.reset();
        std::string why;
        sys->io.eng = pmk::OpenEngine(sys->io.cfg, EngineLeft(sys->in), why);
        if (!sys->io.eng) { Log(ADDON_LOG_ERROR, "engine: %s", why.c_str()); PaceSet(sys, 1); }
        PicsLend(sys);
    }
    IoOutput(sys);
    if (other) IoTells(sys);
    PrevDrop(sys);
}

void IoFit(CodecSys* sys, int w, int h, int bits)
{
    if (!PicsReady(sys) || w != sys->io.w || h != sys->io.h || bits != sys->io.bits) IoSetup(sys, w, h, bits);
}

} // namespace pmkodi

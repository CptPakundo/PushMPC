// frames.cpp: the way of one picture through the decoder, the frame that waits for its successor, the counters
#include "adapter.h"

namespace pmkodi {

namespace {
constexpr int kStatusEvery = 600;   // pictures between two status lines

void OnPicture(CodecSys* sys, int cur, int64_t pts, const pm::grain::Back& back = {});
} // namespace

// grain removal as the engine that runs asks for it, opened again where that or the size changes; what waited then goes, as the frame before it does (IoSetup)
bool GrainOn(CodecSys* sys)
{
    Frames& f = sys->frames;
    pm::grain::Wish wish = Eng(sys) ? Eng(sys)->Grain() : pm::grain::Wish{};
    const Frames::GrainFor want{ wish.on, wish.back, wish.strength, WorkW(sys), WorkH(sys), WorkBits(sys), wish.back ? Eng(sys) : nullptr, wish.back ? OutW(sys) : 0, wish.back ? OutH(sys) : 0, *wish.cannot.kind != 0, Eng(sys) && !Eng(sys)->Shown().film() };
    if (std::exchange(f.grainFor, want) != want) {
        f.grain = {}; wish.lacks = [in = sys->in](const pm::live::Lack& l) { in->plan.live.Lacks(l); };
        if (!wish.on) { wish.lacks({ pm::settings::kTable[pm::settings::kRow_grainRemoval].key }); return false; }
        wish.log = [](const std::string& line) { Log(ADDON_LOG_INFO, "%s", line.c_str()); }; wish.detail = [](const std::string& line) { Log(ADDON_LOG_DEBUG, "%s", line.c_str()); };
        pmvs::gpu::OpenGrainStage(f.grain, uint32_t(want.w), uint32_t(want.h), pm::grain::StorageOf(uint32_t(want.bits)), { OutW(sys), OutH(sys), Eng(sys)->Shown() }, wish);
        if (Eng(sys)->Laid() && !f.grain.front.putsBack()) f.grain.front.putBack(nullptr, "");   // the engine does it, whatever the processor could
        wish.log(f.grain.front.line());
    }
    return f.grain.later() != 0;
}
namespace {
// the pictures whose grain is out go on
void GrainGive(CodecSys* sys)
{
    sys->frames.grain.give([&](const auto& it) {
        const int cur = NextSlot(sys); const Planes& to = Pic(sys, cur);
        std::copy(it.picture.planes.begin(), it.picture.planes.end(), to.data[0]);   // one buffer, luma first
        std::copy(it.clean.begin(), it.clean.end(), to.data[0]);
        OnPicture(sys, cur, it.picture.pts, it.back);
        return pm::grain::Took::Yes;
    });
}
} // namespace

const PrevFrame& Prev(const CodecSys* sys) { return sys->frames.prev; }
int NextSlot(const CodecSys* sys) { return sys->frames.prev.have ? 1 - sys->frames.prev.slot : 0; }
void PrevSet(CodecSys* sys, int slot, int64_t pts) { sys->frames.prev = PrevFrame{true, slot, pts}; PicsNext(sys); }
void PrevDrop(CodecSys* sys) { sys->frames.prev.have = false; }
int64_t FramePts(const CodecSys* sys, const AVFrame* f)
{
    if (f->best_effort_timestamp != AV_NOPTS_VALUE) return f->best_effort_timestamp;
    int64_t last = sys->frames.prev.have ? sys->frames.prev.pts : AV_NOPTS_VALUE;
    sys->frames.grain.each([&](const Frames::Waiting& w) { last = w.pts; });
    return last != AV_NOPTS_VALUE ? last + int64_t(PaceInterval(sys)) : 0;
}
bool GrainInEngine(CodecSys* sys) { return Eng(sys) && Eng(sys)->Laid() && sys->frames.grain.later(); }
void GrainShows(CodecSys* sys, int64_t pts) { if (Eng(sys)) Eng(sys)->Shows(pm::grain::TimeOf(pts)); }
void GrainLay(CodecSys* sys, const pm::grain::Shown& luma, int w, int h, const pm::grain::Storage& store, int64_t pts)
{
    if (auto* const lays = sys->frames.grain.front.lays()) lays->over(luma, uint32_t(w), uint32_t(h), store, pm::grain::TimeOf(pts));
}
void Queue(CodecSys* sys, const Out& o) { sys->frames.queue.push_back(o); }
bool QueueTake(CodecSys* sys, Out& o)
{
    if (sys->frames.queue.empty()) return false;
    o = sys->frames.queue.front();
    sys->frames.queue.pop_front();
    return true;
}

// a decoded frame: converted to the engine's layout and pushed; then the pictures of the previous frame are queued
void OnFrame(CodecSys* sys, AVFrame* frame, AVFrame* sw)
{
#if defined(_WIN32)
    if (PcOn(sys)) { PcFrame(sys, frame, sw); return; }
#endif
    AVFrame* f = frame->hw_frames_ctx ? ToCpu(frame, sw) : frame;
    if (!f) { av_frame_unref(frame); return; }
    IoFit(sys, f->width, f->height, PicsBits(sys, f));
    const int64_t pts = FramePts(sys, f); const uint32_t w = uint32_t(f->width), h = uint32_t(f->height);

    const int cur = NextSlot(sys);
    PicsIn(sys, f, cur);
    av_frame_unref(frame);
    av_frame_unref(sw);
    if (!GrainOn(sys)) { OnPicture(sys, cur, pts); return; }
    const Planes& in = Pic(sys, cur);
    sys->frames.grain.come({ in.buf, pts }, { in.data[0], size_t(in.stride[0]), w, h }, false, pm::grain::TimeOf(pts));   // a seek: Flush
    GrainGive(sys);
}

namespace {
// a picture in the ring, as the engine takes it; back: the grain that went, which goes over what is shown of it
void OnPicture(CodecSys* sys, int cur, int64_t pts, const pm::grain::Back& back)
{
    bool contiguous = PaceFollows(sys, pts);
    ContentMeasure(sys, Pic(sys, cur), pts, !contiguous);
    LateCheck(sys);   // before this frame is pushed: a swapped engine then gets it
    contiguous = contiguous && sys->frames.prev.have;   // a new engine (class switch, lateness) has no previous frame
    PacePair(sys, pts);
    bool pushed = false;
    if (Eng(sys) && (PaceK(sys) > 1 || RealFromEngine(sys) || GrainInEngine(sys))) {
        std::string err;
        const double t0 = pm::MonoS();
        Eng(sys)->Comes(pm::grain::TimeOf(pts), back);
        pushed = Eng(sys)->Push(Pic(sys, cur).Yuv(), contiguous, PaceK(sys) > 1, err);
        LateWork(sys, t0);
        if (!pushed && !Eng(sys)->Stands()) WarnOnce(sys, "engine: %s", err);   // one that stands has its own line (EngineLeft)
    }
    const bool dup = HeldStep(sys, pts, contiguous, pushed);   // a repeat keeps the pair and the planes of the last drawing
    PrevSet(sys, dup ? sys->frames.prev.slot : cur, pts);
}
} // namespace

bool LastFrame(CodecSys* sys)
{
    if (sys->frames.grain.later()) {   // nothing follows the picture that waits: it goes on as it came, and is the last one then
        sys->frames.grain.end();
        if (sys->frames.grain.behind()) { GrainGive(sys); return true; }
    }
    if (!sys->frames.prev.have) return false;
#if defined(_WIN32)
    if (PcOn(sys)) PcLast(sys);   // from pushcore where it hands every picture out
    else
#endif
    HeldDrain(sys);
    sys->frames.prev.have = false;
    return true;
}

void FramesGenerated(CodecSys* sys) { ++sys->frames.generated; }
bool FramesOut(CodecSys* sys, const pmk::Slot& s)
{
    const int64_t now = pm::Mono100ns();
    pm_pacing_note(&sys->frames.pacing, { .asked = sys->frames.asked, .ready = now, .handoff = now });
    if (!PcOn(sys)) Plays(sys).Handed({ .handoff = now }, Plays(sys).AtSpeed(s.pts * 10));   // no request time: here it always follows the last hand-over
    if (!PcOn(sys) && sys->in->set.stored) {   // the status text; pushcore's host tells its own
        InPlan& p = sys->in->plan;
        p.live.box.Look(sys->in->set.stored->Last());
        p.live.Handed(now, p.fps > 0 ? 1000.0 / (p.fps * PaceK(sys)) : 0.0, !s.real);
    }
    Log(ADDON_LOG_DEBUG, "out pts=%lld real=%d t=%.3f", static_cast<long long>(s.pts), s.real ? 1 : 0, double(s.t));
    const bool status = sys->frames.pacing.pictures % kStatusEvery == 0;
    if (status) Log(ADDON_LOG_INFO, "%s", pm::PacingText(sys->frames.pacing).c_str());
    return status;
}
void FramesCounts(const CodecSys* sys, unsigned long long& out, unsigned long long& generated) { out = sys->frames.pacing.pictures; generated = sys->frames.generated; }
void WarnOnce(CodecSys* sys, const char* fmt, const std::string& err)
{
    if (sys->frames.warned) return;
    Log(ADDON_LOG_WARNING, fmt, err.c_str());
    sys->frames.warned = true;
}

void Flush(CodecSys* sys)
{
    ReleaseImports(sys);
    DecoderFlush(sys);
    sys->frames.queue.clear();
    sys->frames.grain.drop();
    sys->frames.prev.have = false;
    HeldReset(sys);
    if (Eng(sys)) Eng(sys)->Forget();
    if (!PcOn(sys)) Plays(sys).Seek(pm::MonoS());
    sys->in->plan.live.Seek();
#if defined(_WIN32)
    PcFlush(sys);
#endif
}

} // namespace pmkodi

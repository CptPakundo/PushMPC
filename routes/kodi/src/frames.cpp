// frames.cpp: the way of one picture through the decoder, the frame that waits for its successor, the counters
#include "adapter.h"

namespace pmkodi {

namespace {
constexpr int kStatusEvery = 600;   // pictures between two status lines
} // namespace

const PrevFrame& Prev(const CodecSys* sys) { return sys->frames.prev; }
int NextSlot(const CodecSys* sys) { return sys->frames.prev.have ? 1 - sys->frames.prev.slot : 0; }
void PrevSet(CodecSys* sys, int slot, int64_t pts) { sys->frames.prev = PrevFrame{true, slot, pts}; }
void PrevDrop(CodecSys* sys) { sys->frames.prev.have = false; }
int64_t FramePts(const CodecSys* sys, const AVFrame* f)
{
    if (f->best_effort_timestamp != AV_NOPTS_VALUE) return f->best_effort_timestamp;
    return sys->frames.prev.have ? sys->frames.prev.pts + int64_t(PaceInterval(sys)) : 0;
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
    const int64_t pts = FramePts(sys, f);

    const int cur = NextSlot(sys);
    PicsIn(sys, f, cur);
    av_frame_unref(frame);
    av_frame_unref(sw);

    bool contiguous = PaceFollows(sys, pts);
    ContentMeasure(sys, Pic(sys, cur), pts, !contiguous);
    // the anime model's time on the last frame, before this one is pushed: a swapped engine then gets this frame
    AnimeLateCheck(sys);
    contiguous = contiguous && sys->frames.prev.have;   // a new engine (class switch, lateness) has no previous frame
    bool pushed = false;
    if (Eng(sys) && (PaceK(sys) > 1 || Upscaled(sys))) {
        std::string err;
        pushed = Eng(sys)->Push(Pic(sys, cur).Yuv(), contiguous, err);
        if (!pushed) WarnOnce(sys, "engine: %s", err);
    }
    AnimePushed(sys, pushed);
    const bool dup = HeldStep(sys, pts, contiguous, pushed);   // a repeat keeps the pair and the planes of the last drawing
    PrevSet(sys, dup ? sys->frames.prev.slot : cur, pts);
}

bool LastFrame(CodecSys* sys)
{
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
    sys->frames.prev.have = false;
    HeldReset(sys);
    if (Eng(sys)) Eng(sys)->Forget();
    AnimeRestart(sys);
#if defined(_WIN32)
    PcFlush(sys);
#endif
}

} // namespace pmkodi

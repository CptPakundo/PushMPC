// pushmpc.Enhance: which failure of mpv's unknown-length source is the end of the stream (eof_guard.h), without VapourSynth
// (core_test covers it).
// mpv's vf_vapoursynth.c fails a source request in its infiltGetFrame with one of two texts that both contain "EOF":
//  - "EOF or filter EOF/reinit": no frame will come (the decoder reached the end, p->eof): the end of the stream;
//  - "EOF or filter reset/uninit": the filter is being torn down (p->shutdown: a seek, mpv's vf remove / re-add of the
//    script's content re-decide, a quit). Frames do come after it, to the next instance; this instance only has to stop.
// The guard took both for an end (strstr "EOF"): an instance torn down while a request was in flight logged "the stream
// ends after source frame K (X outputs)" for a stream that had not ended (run 20261130-042744, VS seek-lua, instance 2:
// 7 submitted, the re-add at mpv 6.423 s, "source: frame 7 failed (EOF or filter reset/uninit): the end of the stream",
// closed after 2 frames). The teardown text is excluded rather than the end text narrowed: another mpv's end wording is
// not known here, and missing an end would lose the last frames again.
#pragma once
#include <cstring>

namespace pmvs {

inline constexpr int kUnknownLengthFrames = 134217727;   // mpv's INT_MAX / 16: what its source gives for "the length is not known"
inline bool IsSourceEnd(const char* err)
{
    return err && std::strstr(err, "EOF") && !std::strstr(err, "reset/uninit");
}

// what the end guard does with a failed source frame n (substitute: a backend reads the flagged end frame)
enum class GuardFail { PassError, EndFrame };
inline GuardFail GuardOnFailure(bool substitute, int n, const char* err)
{
    return substitute && n > 0 && IsSourceEnd(err) ? GuardFail::EndFrame : GuardFail::PassError;
}

} // namespace pmvs

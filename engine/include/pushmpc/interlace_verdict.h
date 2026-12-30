// Interlaced input and telecine from the same frames, for the routes that decide once per stream and then step aside
// (the DirectShow filter, the Kodi add-on): CombMeter (content_detect.h: field combing on moving areas, half or more of
// 24 moving frames combed = interlaced) and CadenceMeter (cadence_detect.h: the 2:3 pulldown cycle, 40 moving frames),
// fed together. Telecined film combs 2 of every 5 frames, so CombMeter alone calls it progressive and frame generation
// would run on its combed pictures: the verdict waits for both meters, and telecine wins over the combing verdict (as
// on the mpv and VLC routes: routes/vapoursynth/src/vs_interlace.h IlWatch, vf_pushmpc il_measure, pushmpc_vlc.c IlDecide).
// kGiveUp frames without both verdicts: what CombMeter has (progressive when it has none: a still picture, or line-doubled
// frames left unjudged for want of a flag: doubledAmbiguous()).
// Pure C++17, header only.
#pragma once
#include "../../../logic/content/content_detect.h"
#include "cadence_detect.h"

namespace pushmpc::content {

class InterlaceMeter {
public:
    enum Verdict { kMeasuring = 0, kProgressive = 1, kInterlaced = 2, kTelecine = 3 };
    static constexpr int kGiveUp = CombMeter::kGiveUp;
    void Reset() { *this = InterlaceMeter(); }
    Verdict verdict() const { return m_v; }
    // the combing counts (CombMeter), the cadence (after a telecine verdict: phase, field order) and the frames seen
    int measured() const { return m_comb.measured(); }
    int combed() const { return m_comb.combed(); }
    const CombMeter& comb() const { return m_comb; }
    const CadenceMeter& cadence() const { return m_cad; }
    int frames() const { return m_frames; }
    // progressive only because nothing moved enough to tell (the give-up)
    bool still() const { return m_still; }
    // the give-up came from line-doubled frames left unjudged for want of a flag (CombMeter::skippedDoubled), not a still
    bool doubledAmbiguous() const { return m_still && m_comb.skippedDoubled() >= CombMeter::kNeed; }
    // one frame's luma (8-bit, or 16-bit words: shift = bits to drop for 8-bit codes); frames in presentation order.
    // flag: the stream's interlace flag for the frame (+1 interlaced, 0 progressive, -1 unknown), passed to CombMeter
    template <class T>
    Verdict Push(const T* y, ptrdiff_t stride, int w, int h, int shift = 0, int flag = -1)
    {
        if (m_v != kMeasuring) return m_v;
        ++m_frames;
        const CombMeter::Verdict v = m_comb.verdict() == CombMeter::kMeasuring ? m_comb.Push(y, stride, w, h, shift, flag) : m_comb.verdict();
        const CadenceMeter::Verdict c = m_cad.verdict() == CadenceMeter::kMeasuring ? m_cad.Push(y, stride, w, h, shift) : m_cad.verdict();
        if ((v == CombMeter::kMeasuring || c == CadenceMeter::kMeasuring) && m_frames < kGiveUp) return m_v;
        return Finish();
    }
    // the verdict from what was measured so far (a probe that read all the frames it may): telecine when the cadence
    // says so, else the combing verdict (progressive when there is none)
    Verdict Finish()
    {
        if (m_v != kMeasuring) return m_v;
        if (m_cad.verdict() == CadenceMeter::kTelecine) m_v = kTelecine;
        else if (m_comb.verdict() == CombMeter::kInterlaced) m_v = kInterlaced;
        else { m_v = kProgressive; m_still = m_comb.verdict() == CombMeter::kMeasuring; }
        return m_v;
    }
private:
    CombMeter m_comb;
    CadenceMeter m_cad;
    int m_frames = 0;
    bool m_still = false;
    Verdict m_v = kMeasuring;
};

inline const char* InterlaceVerdictName(InterlaceMeter::Verdict v)
{
    switch (v) {
    case InterlaceMeter::kProgressive: return "progressive";
    case InterlaceMeter::kInterlaced: return "interlaced";
    case InterlaceMeter::kTelecine: return "telecine (2:3 pulldown)";
    default: return "measuring";
    }
}

} // namespace pushmpc::content

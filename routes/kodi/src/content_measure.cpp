// content_measure.cpp: what the picture is (decoder thread)
#include "adapter.h"
#include "../../../base/clock.h"

namespace pmkodi {

namespace {
constexpr double kPercent = 100.0;
constexpr int kBits8 = 8;
} // namespace

// ContentDetect on the decoded planes (the cell grid costs ~0.5 ms at 1080p); what follows the measured class: pushcore's
// settings (PcContent) or Auto's anime upscaler (AnimeFollow)
void ContentMeasure(CodecSys* sys, const Planes& pl, int64_t ptsUs, bool disc)
{
    using namespace pushmpc::content;
    const double from = pm::MonoMs();
    if (disc) sys->content.det.Discontinuity();
    if (pl.buf.empty() || !pl.data[0]) return;
    const Cells c = WorkBits(sys) > 8
        ? CellsFromYuv(reinterpret_cast<const uint16_t*>(pl.data[0]), ptrdiff_t(pl.stride[0] / 2), reinterpret_cast<const uint16_t*>(pl.data[1]), reinterpret_cast<const uint16_t*>(pl.data[2]),
                       ptrdiff_t(pl.stride[1] / 2), WorkW(sys), WorkH(sys), WorkBits(sys), !EngCfg(sys).fullRange)
        : CellsFromYuv(static_cast<const uint8_t*>(pl.data[0]), ptrdiff_t(pl.stride[0]), static_cast<const uint8_t*>(pl.data[1]), static_cast<const uint8_t*>(pl.data[2]),
                       ptrdiff_t(pl.stride[1]), WorkW(sys), WorkH(sys), kBits8, !EngCfg(sys).fullRange);
#if defined(PUSHMPC_CONTENT_MODEL) && PUSHMPC_CONTENT_MODEL
    {   // the image model: a thumbnail about once a second on its own thread
        constexpr double kAgainS = 5.0;   // a timestamp this far back: a seek, the model is asked again
        const double t = double(ptsUs) / 1e6;
        if (!sys->content.model) sys->content.model = std::make_unique<ContentModel>([](const std::string& m) { Log(ADDON_LOG_INFO, "%s", m.c_str()); });
        double p, pt;
        double pc; if (sys->content.model->Take(p, pt, pc)) sys->content.det.SetImageEvidence(p, pt, pc);
        if (!sys->content.model->Failed() && (sys->content.modelNext < 0 || t >= sys->content.modelNext || t < sys->content.modelNext - kAgainS)) {
            sys->content.modelNext = t + 1.0;
            auto in = WorkBits(sys) > 8
                ? ClipInput(reinterpret_cast<const uint16_t*>(pl.data[0]), ptrdiff_t(pl.stride[0] / 2), reinterpret_cast<const uint16_t*>(pl.data[1]), reinterpret_cast<const uint16_t*>(pl.data[2]),
                            ptrdiff_t(pl.stride[1] / 2), WorkW(sys), WorkH(sys), WorkBits(sys), !EngCfg(sys).fullRange)
                : ClipInput(static_cast<const uint8_t*>(pl.data[0]), ptrdiff_t(pl.stride[0]), static_cast<const uint8_t*>(pl.data[1]), static_cast<const uint8_t*>(pl.data[2]),
                            ptrdiff_t(pl.stride[1]), WorkW(sys), WorkH(sys), kBits8, !EngCfg(sys).fullRange);
            if (!in.empty()) sys->content.model->Offer(std::move(in), t);
        }
    }
#endif
    const bool said = sys->content.det.Push(c, double(ptsUs) / 1e6);
    PcLook(sys, pm::MonoMs() - from);
    if (!said) return;
    const State& st = sys->content.det.Current();
    if (st.cls != sys->content.cls || st.cg != sys->content.cg) {
        sys->content.cls = st.cls; sys->content.cg = st.cg;
        Log(ADDON_LOG_INFO, "content: %s%s (%.0f %%), measured in the picture at %.1f s", ClassName(st.cls), st.cg ? " (rendered 3D CG)" : "",
            kPercent * st.confidence, double(ptsUs) / 1e6);
    }
    // every measured state goes to the switch (a change held back by its 30 s limit is made by a later one)
#if defined(_WIN32)
    if (PcOn(sys)) { PcContent(sys, st.cls, st.cg); return; }
#endif
    AnimeFollow(sys, st.cls, st.cg);
}

void ContentSet(CodecSys* sys, int cls, bool cg) { sys->content.cls = cls; sys->content.cg = cg; }
void ContentClass(const CodecSys* sys, int& cls, bool& cg) { cls = sys->content.cls; cg = sys->content.cg; }

} // namespace pmkodi

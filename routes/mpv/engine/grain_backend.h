// Film grain taken out in front of an engine for frames in host memory that has no removal of its own (PushFlow through pmml, NVIDIA's engine, Apple's): one Backend
// between the module's entry (pmeng_module.cpp, where a film's engine opens) and the engine's. Each source picture goes on to the engine once the one after it is
// here, its luma cleaned (engines/grain/stage.h); the engine's outputs, their numbers and their order stay its own, and each gets its grain again as it is written, where that is asked for. Contract: tests/contract/grain_stage.cpp.
#pragma once
#include <array>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <memory>
#include <string>
#include <utility>
#include <vector>
#include "../../../engines/grain/stage.h"
#include "engine.h"
#include "yuv_io.h"

namespace pme {

// how a stream's luma lies in memory
inline pm::grain::Storage LumaOf(uint32_t fmt)
{
    constexpr uint32_t kTenBits = 10;
    return fmt == PMENG_FMT_P010 ? pm::grain::kP010 : yuv::Ten(fmt) ? pm::grain::StorageOf(kTenBits) : pm::grain::kNv12;
}

class GrainBackend final : public Backend {
public:
    struct Source { pmeng_image im{}; std::vector<uint8_t> own[3]; int64_t pts = 0; uint32_t flags = 0; };   // own: its planes, since the filter's are gone when the next one comes
    std::unique_ptr<Backend> engine;
    pm::grain::Stage<Source> stage;
    pmeng_output opened{};   // as it opened
    ~GrainBackend() override { if (engine) engine->failed = failed; }

    int Submit(const pmeng_image& src, int64_t pts, uint32_t flags) override
    {
        if (!Go()) return PMENG_ERROR;
        if (stage.behind()) return PMENG_BUSY;
        if (src.mem != PMENG_MEM_CPU) { err = "grain removal takes frames in host memory"; return PMENG_ERROR; }
        Source p; p.im = src; p.pts = pts; p.flags = flags;
        const size_t bytes = pm::grain::SampleBytes(LumaOf(src.fmt)); const bool semi = yuv::Semi(src.fmt);
        for (size_t i = 0; i < std::size(p.own) - semi; ++i) {   // NV12, P010: both colours in one plane
            const size_t row = (i ? size_t((src.width + 1) / 2) * (semi ? 2 : 1) : size_t(src.width)) * bytes, rows = i ? (src.height + 1) / 2 : src.height;
            p.own[i].resize(row * rows);
            for (size_t y = 0; y < rows; ++y) std::memcpy(&p.own[i][y * row], src.data[i] + ptrdiff_t(y) * src.linesize[i], row);
            p.im.data[i] = p.own[i].data(); p.im.linesize[i] = ptrdiff_t(row);   // a moved vector keeps its place
        }
        const pm::grain::Raw luma{ p.im.data[0], size_t(p.im.linesize[0]), uint32_t(p.im.width), uint32_t(p.im.height) };
        stage.come(std::move(p), luma, (flags & PMENG_SUBMIT_DISCONTINUITY) != 0, pm::grain::TimeOf(pts));
        return Go() ? PMENG_OK : PMENG_ERROR;
    }
    int Peek(pmeng_out_info& info, uint32_t timeoutMs) override { return Go() ? Said(engine->Peek(info, timeoutMs)) : PMENG_ERROR; }
    int Write(const pmeng_image& dst) override
    {
        pmeng_out_info is{}; const bool lays = stage.front.lays() && engine->Peek(is, 0) == 1; const int r = Said(engine->Write(dst));
        if (r == PMENG_OK && lays) stage.front.lays()->over({ dst.data[0], size_t(dst.linesize[0]) }, dst.width, dst.height, LumaOf(dst.fmt), ShownAt(is));
        return r;
    }
    int Skip() override { return Said(engine->Skip()); }
    uint32_t Pending() override { return engine->Pending(); }
    int Flush() override { stage.drop(); m_ends = false; return Said(engine->Flush()); }
    int Finish() override { stage.end(); m_ends = true; return Go() ? PMENG_OK : PMENG_ERROR; }
    std::string Stats() override { return engine->Stats() + "; " + stage.front.line() + ", taken out of " + std::to_string(m_cleaned) + " pictures"; }
    // its own word beside the engine's: why it does not run any more, where that came in the film
    int Describe(pmeng_output& out) override
    {
        const int r = Said(engine->Describe(out)); const std::string now = pm::live::LackText(stage.front.lack()); if (r < 0 || (r == 0 && now == opened.lacks)) return r;
        if (r == 0) out = opened;
        std::snprintf(out.lacks, sizeof(out.lacks), "%s", now.c_str()); return 1;
    }
    int Set(const Options& o) override { return engine->Set(o); }
    int Route() const override { return engine->Route(); }
    Watched Film() override { return engine->Film(); }
    bool Takes(int most) override { return engine->Takes(most); }
    void Speed(double times) override { engine->Speed(times); }
    std::optional<pm::grain::ShownAs> InFront() const override { return engine->InFront(); }
    bool Starting() override { return engine->Starting(); }
    void OnContent(int cls, bool cg, float conf) override { engine->OnContent(cls, cg, conf); }

private:
    int Said(int r) { if (r < 0) err = engine->err; return r; }
    // what is whole goes to the engine, as far as it has room; behind the last picture, the end
    bool Go()
    {
        using pm::grain::Took;
        const bool ok = stage.give([&](const auto& it) {
            pmeng_image im = it.picture.im;
            if (!it.clean.empty()) { im.data[0] = const_cast<uint8_t*>(it.clean.data()); im.linesize[0] = ptrdiff_t(stage.pitch()); }
            const int r = Said(engine->Submit(im, it.picture.pts, it.picture.flags));
            if (r == PMENG_OK) { m_cleaned += !it.clean.empty(); m_at[m_sent++ % m_at.size()] = it.at; }
            return r == PMENG_OK ? Took::Yes : r == PMENG_BUSY ? Took::Busy : Took::Failed;
        });
        return ok && (!m_ends || stage.behind() || (m_ends = false, Said(engine->Finish()) == PMENG_OK));
    }
    // when an output is shown in the film: the engine names it by the pictures it got (pmeng_out_info), in the order they went on
    int64_t ShownAt(const pmeng_out_info& is) const
    {
        const auto at = [&](uint64_t s) { return s < m_sent && m_sent - s <= m_at.size() ? m_at[s % m_at.size()] : pm::grain::kNoTime; };
        return is.subframe && is.multiplier && is.source ? pm::grain::TimeBetween(at(is.source - 1), at(is.source), double(is.subframe) / is.multiplier) : at(is.source);
    }
    std::array<int64_t, 64> m_at{}; uint64_t m_sent = 0;   // the last pictures the engine took: more than any lookahead
    bool m_ends = false;
    uint64_t m_cleaned = 0;
};

} // namespace pme

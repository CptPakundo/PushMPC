// cleaned.h: film grain taken out in front of an engine that has no removal of its own (machine learning, NVIDIA's on Linux, Apple's), and Colour vision assist behind one that does not lay it itself: a Backend (schedule.h) between
// the pipeline and the engine's. The pipeline hands it source pictures; the engine's gets each one once the one after it is here, with its luma cleaned, and asks for
// its planes here (Picture). Removal off: every call goes straight through, and nothing waits or is copied.
// Frame, View: the engine's backend's own (View: data, stride, width, height, bits). Free of VapourSynth: tests/contract/grain_stage.cpp.
#pragma once
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>
#include "../../../engines/gpu/grain_front.h"
#include "../../../engines/portable/portable_vision.h"
#include "schedule.h"

namespace pmvs {

template <class Frame, class View> class Cleaned final : public Backend<Frame> {
public:
    struct Source { int64_t s = 0, pts = 0; bool discontinuity = false; View v{}; };
    Backend<Frame>* engine = nullptr;
    std::function<bool(int64_t s, View& v)> source;   // source picture s; its planes stay readable until Oldest() is past it
    pm::grain::Stage<Source> stage;
    struct Finished { pm::grain::Shown luma; uint32_t w, h; pm::grain::Storage store; pm::vision::PlanesOf<uint8_t> planes; };
    std::function<Finished(Frame f)> finished;                // an output, to be written; set where something is laid over the finished pictures: their grain again, then the assist
    std::unique_ptr<portable::SeenLayer> seen;                // null: it is off, or the engine's own

    // what the engine's backend asks for in its Submit
    bool Picture(int64_t s, View& v)
    {
        if (!stage.later()) return source(s, v);
        if (m_now) v = *m_now;
        return m_now != nullptr;
    }
    // the first source picture whose planes are still needed (none: past every one)
    int64_t Oldest() const { int64_t s = INT64_MAX; stage.each([&](const Source& p) { s = std::min(s, p.s); }); return s; }
    // the clip ends before source picture e (known at the start, or learnt while playing: eof_guard.h)
    bool End(int64_t e, std::string& err)
    {
        m_end = e;
        if (m_last == e - 1) stage.end();
        return Go(err);
    }

    bool CanSubmit() override { return !stage.behind() && engine->CanSubmit(); }
    bool Submit(int64_t s, int64_t pts, bool discontinuity, std::string& err) override
    {
        if (!stage.later()) return engine->Submit(s, pts, discontinuity, err);
        Source p{ s, pts, discontinuity };
        if (!source || !source(s, p.v)) { err = "source frame " + std::to_string(s) + " is not available"; return false; }
        const pm::grain::Raw luma{ p.v.data[0], size_t(p.v.stride[0]), uint32_t(p.v.width), uint32_t(p.v.height) };
        stage.come(std::move(p), luma, discontinuity || m_last != s - 1, pts);
        m_last = s;
        if (s >= m_end - 1) stage.end();
        return Go(err);
    }
    bool Full() const override { return engine->Full(); }
    bool Poll(uint32_t timeoutMs, std::vector<Out<Frame>>& out, std::string& err) override
    {
        const size_t from = out.size(); if (!Go(err) || !engine->Poll(timeoutMs, out, err)) return false;
        if (auto* const lays = stage.front.lays(); (lays || seen) && finished) for (size_t i = from; i < out.size(); ++i) { const Finished f = finished(out[i].frame); if (lays) lays->over(f.luma, f.w, f.h, f.store, out[i].pts); if (seen) seen->over(f.planes, int(f.w), int(f.h)); }
        return true;
    }
    bool Flush(std::string& err) override { stage.drop(); m_last = kNone; return engine->Flush(err); }
    void Release(Frame f) override { engine->Release(f); }
    uint64_t NowMs() override { return engine->NowMs(); }

private:
    static constexpr int64_t kNone = -1000000;
    // what is whole goes to the engine, as far as it has room
    bool Go(std::string& err)
    {
        using pm::grain::Took;
        return stage.give([&](const auto& it) {
            if (!engine->CanSubmit()) return Took::Busy;
            View v = it.picture.v;
            if (!it.clean.empty()) { v.data[0] = it.clean.data(); v.stride[0] = ptrdiff_t(stage.pitch()); }
            m_now = &v; const bool ok = engine->Submit(it.picture.s, it.picture.pts, it.picture.discontinuity, err); m_now = nullptr;
            if (!ok && engine->Full()) { err.clear(); return Took::Busy; }
            return ok ? Took::Yes : Took::Failed;
        });
    }
    const View* m_now = nullptr;
    int64_t m_last = kNone, m_end = INT64_MAX;
};

} // namespace pmvs

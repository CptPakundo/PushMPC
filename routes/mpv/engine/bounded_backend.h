// bounded_backend.h - a Backend whose calls come back (base/bounded_calls.h): the caller of one that stands hears PMENG_STUCK, at once from then on, and the film goes on without it. What it
// cannot give back is what the standing call holds of the player's own: pushcore works on the decoder's D3D11 device under that device's lock (d3d11_backend.cpp Lock), and a decoder that
// needs the lock waits with it, as it did before
#pragma once
#include <algorithm>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include "../../../base/bounded_calls.h"
#include "../../../platform/os/exit_first.h"   // the end asks for it
#include "../../../platform/os/caught.h"
#include "../../../platform/os/runs_as.h"
#include "engine.h"

namespace pme {

using pm::EnginesAway;

class BoundedBackend final : public Backend {
public:
    using Host = pm::BoundedHost;
    BoundedBackend(std::unique_ptr<Backend> engine, Host host)
        : m_route(engine->Route()), m_sees(engine->Sees()), m_grain(engine->InFront()), m_first{ .starting = engine->Starting() }, m_calls(std::move(engine), std::move(host), m_first, [](Backend& e, Has&) { e.failed = true; }) {}
    ~BoundedBackend() override { m_calls.Close([gone = failed](Backend& e, Has&) { e.failed = gone; }); }
    void OnContent(int cls, bool cg, float conf) override { (void)Do("a word on the picture", [=](Backend& e, Has&) { e.OnContent(cls, cg, conf); return PMENG_OK; }); }
    int Submit(const pmeng_image& src, int64_t ptsUs, uint32_t flags) override { return Do("submit", [=](Backend& e, Has&) { return e.Submit(src, ptsUs, flags); }); }
    int Peek(pmeng_out_info& info, uint32_t timeoutMs) override
    {
        // in short waits, one after the other: a call that hangs is seen after its time alone, not after that and the whole wait it was given
        constexpr uint32_t kOneMs = 100;
        for (uint32_t left = timeoutMs;;) {
            const uint32_t one = std::min(left, kOneMs); const double from = pm::MonoMs();
            const int r = Do("peek", [one, info](Backend& e, Has& h) { h.info = info; return e.Peek(h.info, one); }, one);
            if (r == 0 && !m_calls.Away() && (left -= one) > 0 && pm::MonoMs() - from >= one / 2.0) continue;   // it waited, and there is time left; one that does not wait has nothing to come
            if (!m_calls.Away()) info = m_calls.Has().info;
            return r;
        }
    }
    int Write(const pmeng_image& dst) override { return Do("write", [=](Backend& e, Has&) { return e.Write(dst); }); }
    int Skip() override { return Do("skip", [](Backend& e, Has&) { return e.Skip(); }); }
    uint32_t Pending() override { return m_calls.Away() ? 0 : m_calls.Has().pending; }   // as the last call left it: nothing else changes it
    int Flush() override { return Do("flush", [](Backend& e, Has&) { return e.Flush(); }); }
    int Finish() override { return Do("finish", [](Backend& e, Has&) { return e.Finish(); }); }
    std::string Stats() override { return Do("stats", [](Backend& e, Has& h) { h.text = e.Stats(); return PMENG_OK; }) == PMENG_OK ? m_calls.Has().text : "no counts"; }
    int Describe(pmeng_output& out) override
    {
        const int r = Do("describe", [out](Backend& e, Has& h) { h.out = out; return e.Describe(h.out); });
        if (!m_calls.Away()) out = m_calls.Has().out;
        return r;
    }
    int Set(const Options& o) override { return Do("set", [o](Backend& e, Has&) { return e.Set(o); }) == 1; }
    bool Takes(int most) override { return Do("set", [most](Backend& e, Has&) { return int(e.Takes(most)); }) == 1; }
    void Speed(double times) override { (void)Do("set", [times](Backend& e, Has&) { e.Speed(times); return PMENG_OK; }); }
    int Route() const override { return m_route; }
    std::optional<pm::grain::ShownAs> InFront() const override { return m_grain; }
    bool Sees() const override { return m_sees; }
    bool Starting() override { return !m_calls.Away() && m_calls.Has().starting; }   // as the last call left it
    Watched Film() override { return {}; }   // the module asked the engine itself, before this stood in front of it

private:
    struct Has { int r = PMENG_OK; std::string err, text; pmeng_out_info info{}; pmeng_output out{}; uint32_t pending = 0; bool starting = false; };
    int Do(const char* what, std::function<int(Backend&, Has&)> call, uint32_t asked = 0)   // asked: so long the call itself is told to wait, ms
    {
        const auto says = [&] { if (!m_calls.Has().err.empty()) err = m_calls.Has().err; };
        try {
            if (!m_calls.Do(what, [call = std::move(call)](Backend& e, Has& h) {
                struct Words { Backend& e; Has& h; ~Words() { h.err = e.err; } } words{ e, h };
                h.r = PMENG_ERROR; h.r = call(e, h); h.pending = e.Pending(); h.starting = e.Starting();
            }, asked)) { err = m_calls.Why(); return PMENG_STUCK; }
        } catch (...) { says(); throw; }
        says(); return m_calls.Has().r;
    }
    const int m_route; const bool m_sees; const std::optional<pm::grain::ShownAs> m_grain; const Has m_first; pm::BoundedCalls<Backend, Has> m_calls;
};

} // namespace pme

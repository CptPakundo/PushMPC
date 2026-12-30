// apple_bounded.h: Apple's engine on the player's own CVPixelBuffers with calls that come back (base/bounded_calls.h), for the hosts that own one: IINA's bridge (iina_bridge.mm) and VLC's
// zero-copy path (apple_backend.mm pme_apple_cvpx_*). A call that stands in VideoToolbox answers with an error, at once from then on; its buffer stays until it is back, and what it made
// then goes with it.
#pragma once
#include "apple_engine.h"
#include <CoreVideo/CoreVideo.h>
#include "../../base/bounded_calls.h"
#include "../../logic/auto/step/patience.h"
#include "../../platform/os/exit_first.h"
#include "../../platform/os/caught.h"
#include "../../platform/os/runs_as.h"
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace pmvs::apple {

inline constexpr const char* kName = "apple";   // for pm::EnginesAway

template <class Engine> class BoundedOn {   // Engine: a test's stand-in, else BoundedEngine
public:
    using Left = std::function<void(const std::string& why)>;   // a call of it has not come back while the film plays: whoever watches hears it from the host
    explicit BoundedOn(Left left, double mostMs = pm::step::CallTime::kMostMs) : m_left(std::move(left)), m_mostMs(mostMs) {}
    std::function<void(const std::string&)> log;    // as Engine's; from the engine's thread too, and after this object's end
    bool Configure(const Config& c, std::string& err, std::string& info)
    {
        if (pm::EnginesAway::Is(kName)) { err = "a call of it has not come back yet"; return false; }
        auto e = std::make_unique<Engine>(); e->log = log;
        if (!e->Configure(c, err, info)) return false;
        m_k = e->K(); m_outW = e->OutWidth(); m_time = std::make_shared<pm::step::CallTime>(c.srcFps, m_mostMs);
        m_calls.emplace(std::move(e), pm::step::BoundBy({ kName }, m_time, [left = m_left](const std::string& why, bool ends) { pm::StayLoaded(kName); if (!ends) left(why); }), Made{}, [](Engine&, Made& m) { m.Drop(); });
        return true;
    }
    int K() const { return m_k; }
    int OutWidth() const { return m_outW; }
    // Engine::Limit and ProcessBuffer
    bool ProcessBuffer(void* pixelBuffer, const Colour& colour, int64_t pts, bool contiguous, int most, std::vector<void*>& gen, void*& cur, bool& havePair, std::string& err)
    {
        const std::shared_ptr<void> its(CVPixelBufferRetain(static_cast<CVPixelBufferRef>(pixelBuffer)), [](void* pb) { CVPixelBufferRelease(static_cast<CVPixelBufferRef>(pb)); });
        const bool back = m_calls->Do("make pictures", [=](Engine& e, Made& m) { m = {}; e.Limit(most); m.ok = e.ProcessBuffer(pixelBuffer, colour, pts, contiguous, m.gen, m.cur, m.pair, m.err); }, 0, its);
        if (!back) { err = "it stands (" + m_calls->Why() + ")"; return false; }
        Made& m = m_calls->Has();
        if (m.ok) m_time->Gave(!m.gen.empty());
        gen = std::exchange(m.gen, {}); cur = std::exchange(m.cur, nullptr); havePair = m.pair; err = m.err;
        return m.ok;
    }
    void Forget() { if (m_calls) (void)m_calls->Do("forget", [](Engine& e, Made&) { e.Forget(); }); }
    bool Stands() const { return m_calls && m_calls->Away(); }
private:
    struct Made {
        std::vector<void*> gen; void* cur = nullptr; bool pair = false, ok = false; std::string err;
        void Drop() { for (void* pb : gen) CVPixelBufferRelease(static_cast<CVPixelBufferRef>(pb)); if (cur) CVPixelBufferRelease(static_cast<CVPixelBufferRef>(cur)); gen.clear(); cur = nullptr; }
    };
    const Left m_left; const double m_mostMs; int m_k = 1, m_outW = 0; std::shared_ptr<pm::step::CallTime> m_time; std::optional<pm::BoundedCalls<Engine, Made>> m_calls;
};
using BoundedEngine = BoundedOn<Engine>;

}  // namespace pmvs::apple

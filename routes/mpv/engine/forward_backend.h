// forward_backend.h - an engine module (pmeng.h) behind another's Backend interface: how this module drives a side engine it loaded.
// The structs cross between two builds here, so here each one states its size (engine.h OutOf); whoever calls a Backend need not
#pragma once
#include "engine.h"

namespace pme {

class ForwardBackend : public Backend {
public:
    ForwardBackend(const pmeng_api* a, void* h) : m_api(a), m_h(h) {}
    ~ForwardBackend() override
    {
        if (m_h && failed && m_api->without) (void)m_api->without(m_h, err.c_str());   // its module keeps nothing of it warm
        if (m_h) m_api->close(m_h);
    }
    int Submit(const pmeng_image& src, int64_t pts, uint32_t flags) override { const pmeng_image im = Sized(src); return Check(m_api->submit(m_h, &im, pts, flags)); }
    int Peek(pmeng_out_info& info, uint32_t timeoutMs) override { info = Sized(info); return Check(m_api->peek(m_h, &info, timeoutMs)); }
    int Write(const pmeng_image& dst) override { const pmeng_image im = Sized(dst); return Check(m_api->write(m_h, &im)); }
    int Skip() override { return Check(m_api->skip(m_h)); }
    uint32_t Pending() override { return m_api->pending(m_h); }
    int Flush() override { return Check(m_api->flush(m_h)); }
    int Finish() override { return m_api->finish ? Check(m_api->finish(m_h)) : PMENG_OK; }
    std::string Stats() override { char b[512] = {}; m_api->stats(m_h, b, sizeof(b)); return b; }
    Watched Film() override { return {}; }
    void Speed(double times) override { if (m_api->set && times > 0) (void)m_api->set(m_h, ("speed=" + pm::Printed("%g", times) + "\n").c_str()); }
    // the rest is its own module's: it watches the settings of its route, measures the picture itself and takes grain out itself
    bool Takes(int most) override { return m_api->set && m_api->set(m_h, ("most=" + std::to_string(most) + "\n").c_str()) == 1; }
    int Set(const Options&) override { return 0; }
    void OnContent(int, bool, float) override {}
    int Route() const override { return -1; }
    std::optional<pm::grain::ShownAs> InFront() const override { return {}; }
    bool Sees() const override { return true; }   // its own module's
    bool Starting() override { return m_api->patience && !m_api->patience(m_h); }
    int Describe(pmeng_output& out) override { out = Sized(out); return m_api->describe ? Check(m_api->describe(m_h, &out)) : 0; }

private:
    template <class T> static T Sized(T whole) { whole.structSize = sizeof(T); return whole; }
    int Check(int r) { if (r < 0) err = m_api->last_error(m_h); return r; }
    const pmeng_api* m_api;
    void* m_h;
};

} // namespace pme

// engines/ml/ml_times.h - pmml's interpolator and upscaler, keeping what their pictures cost: every route makes its PushFlow and its anime upscaler here. pmml hands its
// work to a runtime that tells no time of the card, so each figure is the wall's time of the call: an upper bound. A film ends when they go. The figures' keys are here
// too, made of what the runtime lists of a device before anything opens on it, so a plan finds what a film wrote (ml_choice.h)
#pragma once
#include <memory>
#include <string>
#include <utility>
#include <vector>
#include "../../logic/auto/learned_costs.h"   // kFlow, kAnime: the methods' names in the store
#include "../../platform/store/engine_costs.h"
#include "pmml/autobench.h"   // Candidate
#include "pmml/pmml.h"
#include "pmml/upscale.h"

namespace pmvs::ml {

inline constexpr const char* kEngine = "ml";
// a way of PushFlow (its network once for a pair, or in each picture, and the kind of graphs around it: other work, another row), and an anime model, on a device
inline pm::measure::EngineKey KeyOf(const pmml::DeviceInfo& on, const pmml::Candidate& c, int w, int h)
{
    return { { on.name, kEngine, pm::learned::kFlow, c.backend.ep + "." + c.tier + (c.flowOnce ? ".once" : ".each") + (c.graphs.empty() ? "" : "." + c.graphs), 0, w, h, w, h }, on.driver };
}
inline pm::measure::EngineKey KeyOf(const pmml::DeviceInfo& on, const std::string& model, int w, int h, int outW, int outH)
{
    return { { on.name, kEngine, pm::learned::kAnime, on.backend.ep + "." + model, 0, w, h, outW, outH }, on.driver };
}
inline pm::measure::Side SideOf(const pmml::DeviceInfo& on) { return on.type == "CPU" ? pm::measure::Side::Processor : pm::measure::Side::Card; }

class TimedInterpolator final : public pmml::Interpolator {
public:
    TimedInterpolator(std::unique_ptr<pmml::Interpolator> on, pmml::DeviceInfo device, pmml::Options o) : m_on(std::move(on)), m_device(std::move(device)), m_o(std::move(o)) {}
    bool setPair(const pmml::Frame& a, const pmml::Frame& b, int phases, std::string* err) override
    {
        const bool once = phases > 1;
        if (!std::exchange(m_started, true) || once != m_once) { m_once = once; start(); }
        return m_film.Of({ pm::measure::element::Flow, pm::MonoMs(), m_on->setPair(a, b, phases, err) });
    }
    bool render(float t, const pmml::OutFrame& out, std::string* err) override { return m_film.Of({ pm::measure::element::FgNext, pm::MonoMs(), m_on->render(t, out, err) }); }
    pmml::Stats stats() const override { return m_on->stats(); }
    std::string describe() const override { return m_on->describe(); }
    std::string graphs() const override { return m_on->graphs(); }
private:
    void start()
    {
        namespace me = pm::measure;
        const me::EngineKey at = KeyOf(m_device, { m_o.backend, m_o.tier, m_once, {}, m_on->graphs() }, m_o.width, m_o.height);
        std::vector<me::FilmRows::Row> rows;
        for (const me::Element e : { me::element::Flow, me::element::FgNext }) rows.push_back({ { e, SideOf(m_device) }, at.row(e) });
        m_film.Start(SideOf(m_device), at.driver, std::move(rows));
    }
    const std::unique_ptr<pmml::Interpolator> m_on; const pmml::DeviceInfo m_device; const pmml::Options m_o;
    bool m_started = false, m_once = false;
    pm::WallFilm m_film;
};
// the planes' way alone (Yuv420): the other one is the Windows core's, which times itself
class TimedUpscaler final : public pmml::Upscaler {
public:
    TimedUpscaler(std::unique_ptr<pmml::Upscaler> on, const pmml::DeviceInfo& device, const pmml::UpscaleOptions& o) : m_on(std::move(on))
    {
        const pm::measure::EngineKey at = KeyOf(device, o.model, o.width, o.height, m_on->outWidth(), m_on->outHeight());
        m_film.Start(SideOf(device), at.driver, { { { pm::measure::element::Sr, SideOf(device) }, at.at } });
    }
    int outWidth() const override { return m_on->outWidth(); }
    int outHeight() const override { return m_on->outHeight(); }
    bool run(const pmml::Frame& in, const pmml::OutFrame& out, std::string* err) override { return m_film.Of({ pm::measure::element::Sr, pm::MonoMs(), m_on->run(in, out, err) }); }
    bool runRgba(const uint8_t* in, ptrdiff_t inPitch, uint8_t* out, ptrdiff_t outPitch, std::string* err) override { return m_on->runRgba(in, inPitch, out, outPitch, err); }
    void reset() override { m_on->reset(); }
    pmml::UpscaleStats stats() const override { return m_on->stats(); }
    std::string describe() const override { return m_on->describe(); }
private:
    const std::unique_ptr<pmml::Upscaler> m_on; pm::WallFilm m_film;
};

// device: what the runtime lists for the options' backend; one without a name has no key to keep a figure under: it stays as it is
inline std::unique_ptr<pmml::Interpolator> Timed(std::unique_ptr<pmml::Interpolator> on, const pmml::DeviceInfo& device, const pmml::Options& o)
{
    if (!on || device.name.empty()) return on;
    return std::make_unique<TimedInterpolator>(std::move(on), device, o);
}
inline std::unique_ptr<pmml::Interpolator> Create(const pmml::Options& o, const pmml::DeviceInfo& device, std::string* err) { return Timed(pmml::Interpolator::create(o, err), device, o); }
inline std::unique_ptr<pmml::Upscaler> CreateUpscaler(const pmml::UpscaleOptions& o, const pmml::DeviceInfo& device, std::string* err)
{
    auto on = pmml::Upscaler::create(o, err);
    if (!on || device.name.empty()) return on;
    return std::make_unique<TimedUpscaler>(std::move(on), device, o);
}

} // namespace pmvs::ml

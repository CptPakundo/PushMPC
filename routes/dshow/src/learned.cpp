// What this PC measured, the DirectShow filter's side: its film's costs (platform/core/core_film.h), read before the first plan and taken once a second from
// the running graph, whose facts these are. A plan reads them as the card does now, so this film's own decisions follow them.
#include "routes/dshow/src/filter.h"

static void Say(const std::string& t) { Log(t); }

// The card the pictures are made on, with its first estimates until LoadLearned
void CPushMpcFilter::UseGpu(const pm::Gpu& g) { std::lock_guard<std::mutex> lk(m_autoLock); m_gpu = g; m_film.costs = pm::Costs(pm::FirstCostsOf(g.name, g.family)); }
pm::Costs CPushMpcFilter::PlannedCosts() { std::lock_guard<std::mutex> lk(m_autoLock); return m_film.costs; }
// What this PC measured of this card, before the first plan and again when the card changed
void CPushMpcFilter::LoadLearned()
{
    if (m_gpuName.empty()) return;   // the adapter is not known yet (a connect-time decision): again at the next one
    m_learnedLoaded = true;
    SaveLearned();
    const pm::learned::Who who{ pm::learned::CardOf(m_gpuName), m_gpuDriver };
    pm::Costs first; { std::lock_guard<std::mutex> lk(m_autoLock); first = pm::Costs(pm::FirstCostsOf(m_gpu.name, m_gpu.family)); }
    const pm::Costs c = pm::CoreFilm::Stored(first, who, Say);
    std::lock_guard<std::mutex> lk(m_autoLock);
    m_film.Open(c, who, {}, Say);   // one filter, one film
}
void CPushMpcFilter::SaveLearned()
{
    pm::measure::StoredCosts mine;
    { std::lock_guard<std::mutex> lk(m_autoLock); mine = m_film.Unsaved(); }
    pm::CoreFilm::Write(mine, Say);
}
void CPushMpcFilter::LearnCosts(const std::string& preset)
{
    std::lock_guard<std::mutex> lk(m_autoLock);
    pm::CoreFilm::Runs r; r.set = m_applied; r.preset = preset; r.fg = m_fgRun; r.anime = m_animeSrModelNow; r.core = m_gpu.core; r.w = m_oi.width; r.h = m_oi.height;
    r.film = SourceInfo(); r.display = m_display; r.Plan(m_choice); r.coreToneMap = m_coreToneMap; r.debandMs = m_debandMsNow; r.settled = !m_settingsPending && !m_facts->reloading;
    m_film.Rate(m_rateQpc);
    m_film.Tick(r, Qpc(), Say);
    // the GPU time per source frame now (median of the last second), for the status
    m_gpuMsNow = m_film.account.GpuMs(Qpc() - int64_t(QpcFreq()));
}

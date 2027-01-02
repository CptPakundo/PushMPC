// ahead.cpp: the film read ahead of the player (platform/ahead): the Auto thread says once a second whether anything here needs it, the streaming thread asks about each pair it sends to the core
#include "filter.h"

void CPushMpcFilter::AheadTick(const PushCoreStats& st, bool saving)
{
    bool needs = st.cutGuardActive && m_facts->mode == Mode::Active;
    { std::lock_guard<std::mutex> lk(m_autoLock); needs = needs && !(m_applied.holdFlags & PUSHCORE_HOLD_TRANSIENTS); }   // with Flash protection the guard is in no doubt there
    if (!needs) { m_ahead.Keep({}); return; }
    m_ahead.Keep(pm::ahead::Seat::Wish{ pm::ahead::Seat::SourceOf(m_filmFile), m_gpuLuid, saving });
    if (const auto now = m_ahead.Now()) {
        std::string said = std::format("{}{}", now->text, now->matched ? std::format("; matched with what plays, {:.3f} s apart", double(now->shift) / double(pm::ahead::kSecond)) : "");
        if (!now->text.empty() && said != m_aheadSaid) Log(std::format("film read ahead ({:.1f} s ahead): {}", now->leadS, said)), m_aheadSaid = std::move(said);
    }
}
// the picture at stream time t goes to the core: its time in the film, and what is known of the pair that ends with it
void CPushMpcFilter::AheadAsk(REFERENCE_TIME t, bool follows, PushCoreSubmitTiming& timing)
{
    const double rate = m_rate.load() > 0 ? m_rate.load() : 1.0;   // the times in a segment are divided by it
    const int64_t film = m_segStart + int64_t(std::llround(double(t) * rate));
    timing.ahead = uint32_t(m_ahead.Shows(film, rate, m_State == State_Running, follows, int(m_dropGen + m_dropReal)));
    timing.filmTime100ns = film;
}
// what the core's guard measured since the last look goes to the matching; under m_coreLock
void CPushMpcFilter::AheadSaw()
{
    constexpr int kEvery = 8;   // pictures between two looks
    if (!m_api->takeGuardPairs || !m_ahead.Asks() || ++m_aheadLook % kEvery) return;
    PushCoreGuardPair got[4 * kEvery]; uint32_t n = 0;
    if (m_api->takeGuardPairs(m_core, got, uint32_t(sizeof got[0]), uint32_t(std::size(got)), &n) != PUSHCORE_OK) return;
    for (uint32_t i = 0; i < n; ++i) m_ahead.Saw({ got[i].filmTime100ns, got[i].change, got[i].light });
}

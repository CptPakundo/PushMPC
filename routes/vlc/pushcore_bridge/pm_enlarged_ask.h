// pm_enlarged_ask.h: what an output's wish for enlarged pictures (pm_enlarged.h) says to the bridge now, and when that is news for Auto: the size, the user's own model, a wish
// that is gone for a moment, a class that may not switch again yet, a film that gets none any more. No plan, core or device here: pm_pushcore.cpp asks and acts.
#pragma once
#include <utility>
#include "pm_enlarged.h"
#include "../../../logic/auto/anime_switch.h"

namespace pmpc {

class EnlargedAsk {
public:
    // the wish as the output says it now. True: as before for the time being, the output makes its scaler anew or a window is dragged; no reason for another graph, and one again behind it
    bool Gone(const pm_enlarged_wish& now, double nowS)
    {
        constexpr double kGoneS = 3;   // NIS's shaders, made beside the film, take about a second, longer on a full PC
        if (now.width || !m_wish.width) { m_goneS = 0; return false; }
        if (!m_goneS) m_goneS = nowS;
        if (nowS - m_goneS < kGoneS) return true;
        m_goneS = 0;
        return false;
    }
    bool Another(const pm_enlarged_wish& now) const { return now.width && m_wish.width && now.film != m_wish.film; }   // the output shows the next film
    void Take(const pm_enlarged_wish& now)
    {
        if (now.width != m_wish.width || now.height != m_wish.height || now.model != m_wish.model || now.driver != m_wish.driver) m_news = true;
        m_wish = now;
    }
    const pm_enlarged_wish& Wish() const { return m_wish; }
    bool Wanted() const { return m_wish.width && !m_none; }
    bool Pinned() const { return m_wish.model >= 0; }   // the user's own model, for every picture

    // the measured class switches the upscaler at once the first time, then no sooner than gapS after the last one (anime_switch.h)
    bool ClassDue(double nowS, double gapS) const { return pm::SwitchDue(!m_switched, m_switchedS, nowS, gapS); }
    void Switched(double nowS) { m_switched = true; m_switchedS = nowS; }
    void ClassAgain(double nowS, double gapS) { if (m_switched && ClassDue(nowS, gapS)) m_switched = false, m_news = true; }

    // the card has no memory for one, or nobody draws them: none in this film any more, until the user changes a setting
    void NoMore() { m_none = m_news = true; }
    void User() { m_none = m_said = false; }
    bool SaysNoRoom() { return !std::exchange(m_said, true); }   // once a film
    void NextFilm() { m_none = m_switched = m_said = false; m_news = true; }   // what the last one was refused, and when its picture was measured another, says nothing of this one

    bool News() const { return m_news; }                 // something changed since Auto was asked with it
    void Asked() { m_news = false; }

private:
    pm_enlarged_wish m_wish{};
    double m_goneS = 0, m_switchedS = 0;                 // since when the output does not ask, 0: it does; the last switch
    bool m_news = false, m_switched = false, m_none = false, m_said = false;
};

}  // namespace pmpc

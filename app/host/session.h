// The life of the app's process. Opened by the user: its window, then, while a player plays with it, the icon beside the clock alone. Started
// by a player (kTrayStart): that icon alone. No window and no player = the end, at once. Nothing here waits or looks by the clock: every
// step follows a click, a start or the live table's notice. Os = platform.h's calls (main.cpp; a scripted one in tests/contract/app_tray.cpp).
#pragma once
#include "tray_menu.h"

namespace pm { namespace app {

template <class Os, class Store> class Session {
    bool m_wanted = false, m_quit = false, m_shown = false, m_played = false;   // m_played: a player was there at the last look
public:
    void Open() { if (m_shown) Os::Forward(); else { m_wanted = true; Os::EndLoop(); } }   // the icon, its first row, another start
    void Look()   // the live table changed
    {
        const bool plays = Os::Playing();
        if (m_played && !plays) Os::PlayersGone();
        m_played = plays;
        if (!m_shown && !plays) Os::EndLoop();
    }
    void Pick(const TrayItem& x)
    {
        if (x.does == TrayItem::Open) Open();
        else if (x.does == TrayItem::Quit) { m_quit = true; Os::EndLoop(); }
        else WriteRow<Store>(x.row, x.value);   // the page hears of it as of any other program's write
    }
    // window() = one window from its making to its close; icon = this desktop has a place for one, and this run may use it
    template <class Window> void Run(bool open, bool icon, Window window)
    {
        m_played = Os::Playing();
        for (m_wanted = open; !m_quit;) {
            if (m_wanted) { m_wanted = false; m_shown = true; window(); m_shown = false; }
            else if (icon && Os::Playing()) Os::Loop();
            else if (Os::Release()) m_wanted = true;   // a start was turned away while this one was ending
            else return;
        }
    }
};

} }  // namespace pm::app

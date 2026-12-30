// Module "app_tray": the tray's menu and the life of the app's process (app/host/tray_menu.h, session.h), each from a script of what happens: what the user
// clicks, what another start asks, which player plays. No window, no icon, no clock.
#include "logic_test.h"
#include "app/host/session.h"

using namespace pm; using namespace pm::app;
namespace {
struct Memory {   // a store of its own
    using Settings = pm::Settings;
    static inline Settings now;
    static Settings Load() { return now; }
    static AppGpu Gpu() { return {}; }
    template <class F> static StoreSave Update(F&& fn) { fn(now); return StoreSave::Ok; }
    static void Follow(Settings&, const Settings&) {}
};
// 'w' a window runs, 't' the icon's loop runs, 'f' the window came forward, 'r' the mark was given back, 'p' the last player ended: what is loaded may go in; each loop runs the script's next step
struct Fake {
    static inline std::string log; static inline int playing = 0; static inline bool asked = false, ended = false;
    static inline std::vector<std::function<void()>> script;
    static bool Playing() { return playing > 0; }
    static void Forward() { log += 'f'; }
    static void EndLoop() { ended = true; }
    static void PlayersGone() { log += 'p'; }
    static bool Release() { const bool a = asked; asked = false; if (!a) log += 'r'; return a; }
    static void Wait(char what)
    {
        log += what;
        for (ended = false; !ended;) {
            if (script.empty()) { log += '!'; throw 0; }   // it waits with nothing left that could happen
            const auto step = script.front(); script.erase(script.begin()); step();
        }
    }
    static void Loop() { Wait('t'); }
};
using S = Session<Fake, Memory>;
std::string Life(bool open, bool icon, int playing, std::function<std::vector<std::function<void()>>(S&)> script)
{
    S s; Fake::log.clear(); Fake::playing = playing; Fake::asked = false; Fake::script = script(s);
    try { s.Run(open, icon, [] { Fake::Wait('w'); }); } catch (int) {}
    return Fake::log;
}
std::string Shown(const std::vector<TrayItem>& m)
{
    std::string t;
    for (const TrayItem& x : m) t += (x.menu.empty() ? "" : x.menu + " > ") + (x.mark < 0 ? "" : x.mark ? "[x] " : "[ ] ") + x.text + "\n";
    return t;
}
#define ROW(name, got, want) do { const std::string g = got; CHECK_MSG(g == (want), "%s: got %s", name, g.c_str()); } while (0)
}  // namespace

LOGIC_MODULE(app_tray)
{
    const auto close = [] { Fake::EndLoop(); };
    const auto start = [](S& s) { return [&s] { ++Fake::playing; s.Look(); }; };
    const auto stop = [](S& s) { return [&s] { --Fake::playing; s.Look(); }; };
    const auto open = [](S& s) { return [&s] { s.Open(); }; };
    const auto quit = [](S& s) { return [&s] { s.Pick({ TrayItem::Quit }); }; };
    ROW("tray: a window closed with no player ends the program", Life(true, true, 0, [&](S&) { return std::vector<std::function<void()>>{ close }; }), "wr");
    ROW("tray: a window closed while a player plays leaves the icon, the last player's end ends it", Life(true, true, 1, [&](S& s) { return std::vector<std::function<void()>>{ start(s), close, stop(s), stop(s) }; }), "wtpr");
    ROW("tray: the player's end leaves an open window alone", Life(true, true, 1, [&](S& s) { return std::vector<std::function<void()>>{ stop(s), close }; }), "wpr");
    ROW("tray: started by a player = the icon alone, gone with the player", Life(false, true, 1, [&](S& s) { return std::vector<std::function<void()>>{ stop(s) }; }), "tpr");
    ROW("tray: started by a player that is gone already = nothing", Life(false, true, 0, [&](S&) { return std::vector<std::function<void()>>{}; }), "r");
    ROW("tray: a desktop without a place for the icon: the close ends it, player or not", Life(true, false, 1, [&](S&) { return std::vector<std::function<void()>>{ close }; }), "wr");
    ROW("tray: Open from the icon makes a window, again = it comes forward", Life(false, true, 1, [&](S& s) { return std::vector<std::function<void()>>{ open(s), open(s), close, stop(s) }; }), "twftpr");
    ROW("tray: Quit ends it from the icon and from the window, player or not", Life(false, true, 1, [&](S& s) { return std::vector<std::function<void()>>{ quit(s) }; }) + " " + Life(true, true, 1, [&](S& s) { return std::vector<std::function<void()>>{ quit(s) }; }), "t w");
    ROW("tray: a start while the last window goes gets a window", Life(true, true, 0, [&](S&) { return std::vector<std::function<void()>>{ [] { Fake::asked = true; Fake::EndLoop(); }, close }; }), "wwr");

    Memory::now = {};
    const std::vector<TrayItem> menu = TrayMenu<Memory>();
    ROW("tray: the menu", Shown(menu), "Open PushMP\n[x] Enable PushMPC\nAuto preset > [x] Auto (Prefer visuals)\nAuto preset > [ ] Prefer visuals\nAuto preset > [ ] Prefer smoothness\nQuit\n");
    S s;
    for (const TrayItem& x : menu) if (x.does == TrayItem::Set && x.mark != (x.row == settings::kRow_preset)) s.Pick(x);   // the switch, and the choice not taken
    ROW("tray: a pick is stored and the next menu shows it", Shown(TrayMenu<Memory>()), "Open PushMP\n[ ] Enable PushMPC\nAuto preset > [ ] Auto (Prefer visuals)\nAuto preset > [ ] Prefer visuals\nAuto preset > [x] Prefer smoothness\nQuit\n");
}

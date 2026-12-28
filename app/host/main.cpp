// The companion app's host: one window, one page, one bridge (design v4 s1), and the icon beside the clock (session.h says when which is there).
#include "page.h"
#include "platform.h"
#include "requests.h"
#include "session.h"
#include "../../platform/os/live_watch.h"
#include "../../platform/os/updates.h"
#include <future>
#include <webview/webview.h>   // last: on Linux it brings X11's macros (Bool, Status, None)

namespace {
struct HostWindow {   // goes after the web view that is made in it
    void* at = pm::app::os::MakeWindow();
    ~HostWindow() { pm::app::os::OnClosed({}); pm::app::os::Close(); }
};
std::function<void()> g_read;   // the page reads again
std::future<void> g_put;   // what is loaded goes in: the start of it, off the window's thread; the program's end waits for that start
struct Here {   // session.h's Os
    static bool Playing() { return !pm::live::List().empty(); }
    static void Forward() { pm::app::os::Show(); if (g_read) g_read(); }   // the one who asks finds what is stored now
    static void Loop() { pm::app::os::Loop(); }
    static void EndLoop() { pm::app::os::EndLoop(); }
    static bool Release() { return pm::app::os::Release(); }
    static void PlayersGone() { g_put = std::async(std::launch::async, pm::PutUpdate); }
};
struct Reading { ~Reading() { g_read = {}; pm::app::os::OnReadAgain({}); } };   // goes before the view it calls
constexpr std::string_view kCheckStart = "--check";   // opens the page without showing it, says whether it read the settings and the presets (asked for once the settings are drawn), ends (setup and the cloud ask so)
bool g_check = false;
size_t g_pageRead = 0;   // characters of the presets' reply
void ShowPage(const std::string& page)
{
    using namespace pm::app;
    HostWindow window;
    webview::webview view(false, window.at);
    const Reading reading;
    os::OnClosed([&] { view.terminate(); });
    os::Fill(view.widget().value());
    view.bind("pmRequest", [&](const std::string& message) {
        const std::string reply = Serve(kRequests, message);
        if (g_check && reply.find("\"presets\":[{") != reply.npos) { pm::JValue v; std::string err; if (pm::JsonParse(reply, v, err)) g_pageRead = reply.size(); view.terminate(); }
        return reply;
    }).ensure_ok();
    g_read = [&] { view.eval("window.dispatchEvent(new Event('pm-read'))"); };
    os::OnReadAgain(g_read);
    const pm::live::Watch playing([&] { view.dispatch([&] { view.eval("window.dispatchEvent(new Event('pm-live'))"); }); });   // a player said something new
    view.set_html(page).ensure_ok();
    if (!g_check) { os::Show(); pm::AskUpdate(); ComponentsMeasure<Components>({}); }   // the first start measures this PC, a later one tries at most one thing (logic/measure/trial.h)
    view.run().ensure_ok();
}
}  // namespace

static int Run(std::string_view word)
{
    using namespace pm::app;
    const bool byPlayer = word == pm::kTrayStart;
    g_check = word == kCheckStart;
    if (!os::Claim(word.empty())) return 0;
    int rc = 0;
    try {
        const std::string page = BuildPage("app.html");
        if (page.empty()) throw std::runtime_error("a page file is missing from this build");
        Session<Here, Store> session;
        os::OnStart([&] { session.Open(); });
        const bool icon = !os::Hidden() && !g_check && os::TrayOn(TrayMenu<Store>, [&](const TrayItem& x) { session.Pick(x); });
        std::optional<pm::live::Watch> players;
        if (icon) players.emplace([&] { os::Post([&] { session.Look(); }); });
        session.Run(!byPlayer, icon, [&] { ShowPage(page); });
    } catch (const std::exception& e) { if (g_check) std::puts(e.what()); else os::Fail(e.what()); rc = 1; }
    os::TrayOff();
    if (g_put.valid()) g_put.wait();
    if (g_check && !rc && g_pageRead) std::printf("the page reads the settings and the presets (%zu characters)\n", g_pageRead);
    else if (g_check && !rc) { std::puts("the page did not read the settings"); rc = 1; }
    return rc;
}
#ifdef _WIN32
int WINAPI wWinMain(HINSTANCE, HINSTANCE, LPWSTR words, int) { return Run(pm::stored::Bytes(words)); }
#else
int main(int n, char** words) { return Run(n > 1 ? words[1] : ""); }
#endif

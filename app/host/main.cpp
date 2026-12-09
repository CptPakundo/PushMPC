// The companion app's host: one window, one page, one bridge (design v4 s1). Everything ends with the window.
#include <webview/webview.h>
#include "page.h"
#include "platform.h"
#include "requests.h"

static int Run()
{
    using namespace pm::app;
    if (!os::Claim()) return 0;
    try {
        const std::string page = BuildPage("app.html");
        if (page.empty()) throw std::runtime_error("a page file is missing from this build");
        webview::webview view(false, os::MakeWindow());
        os::Fill(view.widget().value());
        view.bind("pmRequest", [](const std::string& message) { return Serve(kRequests, message); }).ensure_ok();
        os::OnSecondStart([&] { view.eval("window.dispatchEvent(new Event('pm-shown'))"); });
        view.set_html(page).ensure_ok();
        os::Show();
        view.run().ensure_ok();
        os::OnSecondStart({});
    } catch (const std::exception& e) { os::Fail(e.what()); return 1; }
    return 0;
}
#ifdef _WIN32
int WINAPI wWinMain(HINSTANCE, HINSTANCE, LPWSTR, int) { return Run(); }
#else
int main() { return Run(); }
#endif

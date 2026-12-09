// What the host (main.cpp) needs from an operating system; one platform_<os>.cpp each. Nothing here knows about pages,
// requests or settings.
#pragma once
#include <functional>
#include <string>

namespace pm { namespace app { namespace os {

// this process is the only one of its settings root: true. Else the running one is told (OnReadAgain) and this is false
bool Claim();
// makes the program window, not shown yet, and returns the native handle the web view goes into
void* MakeWindow();
// the web view's own native part, kept as large as the window
void Fill(void* view);
// shows the window (a run with kEnvNoWindow set stays hidden, and so do its messages)
void Show();
// f runs on the window's thread when what the page shows may be out of date: the settings store changed (whoever wrote, removed
// or made it), a screen came, went or changed, or another start was turned away and this window came forward. The watch is set
// before f runs, so a read from f on misses nothing. Nothing is watched before this call, after f = {} or without the window.
void OnReadAgain(std::function<void()> f);
// the window cannot open: tells the user why
void Fail(const std::string& why);

} } }  // namespace pm::app::os

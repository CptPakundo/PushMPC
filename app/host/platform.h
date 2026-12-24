// What the host (main.cpp) needs from an operating system; one platform_<os> file each (Linux and macOS share platform_posix.cpp). Nothing
// here knows about pages, requests or settings. Every f runs on the window's thread.
#pragma once
#include <functional>
#include <string>
#include <vector>
#include "../../platform/os/app_start.h"   // AppHidden

namespace pm { namespace app { struct TrayItem; namespace os {

// a run with kEnvNoWindow set shows nothing: no window, no message, no icon
inline bool Hidden() { return AppHidden(); }

// this process is the only one of its settings root: true. Else false, and with ask the running one is asked for its window (OnStart)
bool Claim(bool ask);
// a later start, or the system's own "open it again", asks for the window
void OnStart(std::function<void()> f);
// gives the mark of the one process back: false. A start that asked meanwhile: true, and the mark stays
bool Release();

// makes the program window, not shown yet, and returns the native handle the web view goes into
void* MakeWindow();
// the web view's own native part, kept as large as the window
void Fill(void* view);
// shows the window; one that shows already comes to the front
void Show();
// what the page shows may be out of date: the settings store changed (whoever wrote, removed or made it), or a screen came, went or changed
// (Windows, whose page lists the screens). The watch is set before f runs, so a read from f on misses nothing. Nothing is watched before
// this call, after f = {} or without the window.
void OnReadAgain(std::function<void()> f);
// f ends the window's loop: it runs when the user closes the window (hidden by then) and at EndLoop. Close then takes the window, after
// the web view in it.
void OnClosed(std::function<void()> f);
void Close();
// the window cannot open: tells the user why
void Fail(const std::string& why);

#ifndef _WIN32   // Windows: platform/os/diagnostics.h, which the filter's About page uses too
// the text on the clipboard: true
bool Copy(const std::string& text);
#endif

// the thread's loop while there is no window, and the end of whichever loop runs
void Loop();
void EndLoop();
// from any thread
void Post(std::function<void()> f);
// the icon beside the clock, there from here to TrayOff: its menu is asked for when it opens, pick gets the row the user took (a plain
// click = the first). false = this desktop has no place for one
bool TrayOn(std::function<std::vector<TrayItem>()> menu, std::function<void(const TrayItem&)> pick);
void TrayOff();

} } }  // namespace pm::app::os

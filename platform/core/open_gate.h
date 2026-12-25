// open_gate.h: a new graph's open that a test holds in the stub core (PUSHCORE_STUB_FULL_HOLD) while the running graph plays on, and a player's calls
// watched by name meanwhile. A call that waits for the open is red because the open was still held when the call should have been back: no time judges a
// green run. Shared by the tests of mpv's module, VapourSynth's host and VLC's bridge. TEST-ONLY, as platform/store/own_root.h: no product unit includes this.
#pragma once
#include <windows.h>
#include <atomic>
#include <format>
#include <string>
#include <thread>
#include "change_over.h"   // kOpenBoundMs

namespace pm::test {

class OpenGate {
    static constexpr DWORD kLookMs = 20;
    static constexpr ULONGLONG kRedRunMs = 60000, kStuckCallMs = ULONGLONG(pm::kOpenBoundMs / 2);   // how long a red run waits; a call inside for half the time the engine gives an open
    static constexpr int kPictures = 5;
public:
    static void Hold(bool on) { SetEnvironmentVariableA("PUSHCORE_STUB_FULL_HOLD", on ? "1" : nullptr); }
    static uint32_t Held()   // the opens that wait in the stub now
    {
        const auto f = reinterpret_cast<uint32_t (*)()>(GetProcAddress(GetModuleHandleW(L"pushcore.dll"), "pushcore_stub_held"));
        return f ? f() : 0u;
    }
    static bool AwaitHeld() { for (const ULONGLONG t0 = GetTickCount64(); !Held() && GetTickCount64() - t0 < kRedRunMs; Sleep(kLookMs)) {} return Held() > 0; }   // before that the worker may not have begun

    template <class F> auto Call(const char* name, F&& call) { m_name = name; m_since = GetTickCount64(); const auto rc = call(); m_since = 0; return rc; }
    const char* Waited() { return m_waited.exchange(nullptr); }   // the call that waited for a held open; none: nullptr

    // a change that needs a new graph, whose open does not end before `pictures` went through every call. play: one picture; over: the new graph took the
    // old one's place. "" = the open began beside the running graph, still ran when the calls were back, and none of them waited for it
    template <class Change, class Over, class Play> std::string Beside(Change&& change, Over&& over, Play&& play, int pictures = kPictures)
    {
        const auto until = [&](auto&& there) { for (const ULONGLONG t0 = GetTickCount64(); !there() && GetTickCount64() - t0 < kRedRunMs; Sleep(kLookMs)) play(); };
        Hold(true); change();
        until([&] { return Held() || over(); });
        const bool began = Held() && !over();
        for (int i = 0; i < pictures; ++i) play();
        const bool opens = Held() && !over(); const char* const call = Waited();
        Hold(false); until(over);
        return began && opens && !call ? "" : std::format("the new graph's open began beside the running one: {}; it still ran when the calls were back: {}; a call waited for it: {}", began, opens, call ? call : "none");
    }
private:
    std::atomic<ULONGLONG> m_since = 0; std::atomic<const char*> m_name = "", m_waited = nullptr;
    // a call inside for that long while an open is held never comes back by itself: let the open go, so that the test ends
    std::jthread m_escape{ [this](std::stop_token end) {
        for (; !end.stop_requested(); Sleep(kLookMs))
            if (const ULONGLONG since = m_since; since && Held() && GetTickCount64() - since > kStuckCallMs) { m_waited = m_name.load(); Hold(false); m_since = 0; }
    } };
};

}  // namespace pm::test

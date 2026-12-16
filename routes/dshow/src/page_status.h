// What the filter tells its property pages (one process, one DLL): the status text, Auto's notes, the GPU it runs on, "settings saved".
#pragma once
#include <windows.h>
#include <atomic>
#include <mutex>
#include <string>
#include "logic/auto/caps.h"                   // pm::Gpu
#include "platform/display/reader.h"          // pm::HostName
#include "routes/dshow/src/PushMpcExtras.h"

// status for the property page (one process, one DLL): the latest filter's state, refreshed about once a second
struct PageStatus {
    std::wstring state = std::wstring(L"Not used yet in this ") + pm::HostName() + L" session.";
    std::wstring live;                                   // fps, GPU time, display, drops
    std::wstring smoother, sharper, cleanUp, sdrToHdr;   // "Now: ..." notes
    std::wstring deband;                                 // Advanced: "Deband now: ..."
};
extern std::mutex g_statusLock;
extern PageStatus g_page;
extern std::atomic<uint32_t> g_settingsSerial; // the page saved new settings: re-read them now
extern pm::Gpu g_gpu;            // the GPU the last filter runs on (the page greys out what it cannot run); g_statusLock
extern bool g_gpuKnown;
void SetStatus(const std::wstring& s);
void SetLive(const std::wstring& s);
void SetNotes(const std::wstring& a, const std::wstring& b, const std::wstring& c, const std::wstring& d, const std::wstring& e = {});
PageStatus PageSnapshot();

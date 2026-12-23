// What the DirectShow host tools share (late_reload_host, sink_host, dshow_graph_test): a COM holder, a filter's free pin, the class ids, and
// this process's filter log.
#pragma once
#include <windows.h>
#include <dshow.h>
#include <string>
#include "../../../engine/include/pushmpc/pm_data_root.h"

inline constexpr CLSID kPushMpc = { 0x798D4EC3, 0xE59C, 0x4A4E, { 0xA2, 0xEE, 0xC8, 0x04, 0xAE, 0xAE, 0x04, 0xCC } };   // PushMPC Filter (routes/dshow/src/ids.h)
inline constexpr CLSID kMpcVr = { 0x71F080AA, 0x8661, 0x4093, { 0xB1, 0x5E, 0x4F, 0x69, 0x03, 0xE7, 0x7D, 0x0A } };

template <class T> struct Com {
    T* p = nullptr;
    ~Com() { if (p) p->Release(); }
    T** operator&() { return &p; }
    T* operator->() const { return p; }
    explicit operator bool() const { return p != nullptr; }
};

inline IPin* FindPin(IBaseFilter* f, PIN_DIRECTION want, bool unconnected = true)
{
    Com<IEnumPins> e;
    if (FAILED(f->EnumPins(&e))) return nullptr;
    IPin* pin = nullptr;
    while (e->Next(1, &pin, nullptr) == S_OK) {
        PIN_DIRECTION d; pin->QueryDirection(&d);
        Com<IPin> peer;
        if (d == want && (!unconnected || FAILED(pin->ConnectedTo(&peer)))) return pin;
        pin->Release();
    }
    return nullptr;
}

// <data root>/logs/filter-<date>-<time>-<pid>.log
inline std::wstring FilterLog()
{
    const std::wstring dir = pm::DataPath(L"logs\\");
    if (dir.empty()) return dir;
    WIN32_FIND_DATAW fd{};
    const std::wstring pat = dir + L"filter-2*-" + std::to_wstring(GetCurrentProcessId()) + L".log";
    HANDLE h = FindFirstFileW(pat.c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return std::wstring();
    FindClose(h);
    return dir + fd.cFileName;
}

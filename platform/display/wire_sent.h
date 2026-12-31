// What Windows sends to each active screen (its wire format: SDR, HDR10, HDR10+, Dolby Vision low latency), from WinRT's DisplayManager:
// a read-only copy of the system's display state, no screen is taken and nothing is set. Windows 10 1809 on; found at run time, so an older
// Windows, a remote session or a refusal say nothing (Sent::Unknown). The words: logic/hdr/tier.h.
// Used by the watcher (hdr_watch.h) on its own thread, for a screen that has Dolby Vision. One object per thread, gone on the same thread.
#pragma once
#include "../../logic/hdr/tier.h"

#ifdef _WIN32
#include "../os/win.h"   // windows.h lean, without min / max
#include <windows.devices.display.core.h>
#include <wrl/client.h>
#undef small   // rpcndr.h, behind the WinRT header, says "#define small char": it must not reach whoever includes this file
#include <cstdio>
#include <iterator>
#include <map>
#include <string>

namespace pm::hdr {

namespace core = ABI::Windows::Devices::Display::Core;
inline std::string ScreenKey(long adapterHigh, unsigned long adapterLow, uint32_t target)   // TierRecord::key: Windows' numbers of the adapter and the output
{
    char k[64]; std::snprintf(k, sizeof(k), "%08lx%08lx:%u", static_cast<unsigned long>(adapterHigh), adapterLow, target);
    return k;
}

class WireReader {
public:
    WireReader()
    {
        const HMODULE m = LoadLibraryExW(L"combase.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);   // never unloaded: the player holds it as well
        if (!m) return;
        const auto init = reinterpret_cast<HRESULT(WINAPI*)(int)>(GetProcAddress(m, "RoInitialize"));
        const auto get = reinterpret_cast<HRESULT(WINAPI*)(HSTRING, REFIID, void**)>(GetProcAddress(m, "RoGetActivationFactory"));
        const auto text = reinterpret_cast<HRESULT(WINAPI*)(PCWSTR, UINT32, HSTRING_HEADER*, HSTRING*)>(GetProcAddress(m, "WindowsCreateStringReference"));
        m_uninit = reinterpret_cast<void(WINAPI*)()>(GetProcAddress(m, "RoUninitialize"));
        if (!init || !get || !text || !m_uninit) return;
        m_ours = SUCCEEDED(init(1));   // 1 = many threads; a thread that is something else already stays that
        static constexpr wchar_t kClass[] = L"Windows.Devices.Display.Core.DisplayManager";
        HSTRING_HEADER head; HSTRING name = nullptr;
        if (SUCCEEDED(text(kClass, UINT32(std::size(kClass) - 1), &head, &name))) get(name, __uuidof(core::IDisplayManagerStatics), reinterpret_cast<void**>(m_make.GetAddressOf()));
    }
    ~WireReader() { m_make.Reset(); if (m_ours) m_uninit(); }
    WireReader(const WireReader&) = delete;
    WireReader& operator=(const WireReader&) = delete;

    std::map<std::string, Sent> Read() const   // by ScreenKey; empty: nothing told
    {
        using Microsoft::WRL::ComPtr;
        std::map<std::string, Sent> out;
        ComPtr<core::IDisplayManager> mgr; ComPtr<core::IDisplayManagerResultWithState> got; ComPtr<core::IDisplayState> state;
        if (!m_make || FAILED(m_make->Create(core::DisplayManagerOptions_None, &mgr)) || !mgr) return out;
        ComPtr<ABI::Windows::Foundation::Collections::IVectorView<core::DisplayView*>> views; unsigned nv = 0;
        if (SUCCEEDED(mgr->TryReadCurrentStateForAllTargets(&got)) && got && SUCCEEDED(got->get_State(&state)) && state && SUCCEEDED(state->get_Views(&views)) && views) views->get_Size(&nv);
        for (unsigned v = 0; v < nv; ++v) {
            ComPtr<core::IDisplayView> view; ComPtr<ABI::Windows::Foundation::Collections::IVectorView<core::DisplayPath*>> paths; unsigned np = 0;
            if (SUCCEEDED(views->GetAt(v, &view)) && view && SUCCEEDED(view->get_Paths(&paths)) && paths) paths->get_Size(&np);
            for (unsigned p = 0; p < np; ++p) {
                ComPtr<core::IDisplayPath> path; ComPtr<core::IDisplayTarget> target; ComPtr<core::IDisplayAdapter> adapter; ComPtr<core::IDisplayWireFormat> wire;
                ABI::Windows::Graphics::DisplayAdapterId id = {}; UINT32 number = 0; core::DisplayWireFormatHdrMetadata meta = {}; core::DisplayWireFormatEotf eotf = {};
                if (SUCCEEDED(paths->GetAt(p, &path)) && path && SUCCEEDED(path->get_Target(&target)) && target && SUCCEEDED(target->get_Adapter(&adapter)) && adapter
                    && SUCCEEDED(adapter->get_Id(&id)) && SUCCEEDED(target->get_AdapterRelativeId(&number)) && SUCCEEDED(path->get_WireFormat(&wire)) && wire
                    && SUCCEEDED(wire->get_HdrMetadata(&meta)) && SUCCEEDED(wire->get_Eotf(&eotf)))
                    out[ScreenKey(long(id.HighPart), static_cast<unsigned long>(id.LowPart), number)] = SentOf(int(meta), int(eotf));
            }
        }
        if (ComPtr<ABI::Windows::Foundation::IClosable> c; SUCCEEDED(mgr.As(&c))) c->Close();
        return out;
    }

private:
    Microsoft::WRL::ComPtr<core::IDisplayManagerStatics> m_make;
    void(WINAPI* m_uninit)() = nullptr;
    bool m_ours = false;
};

}  // namespace pm::hdr
#endif

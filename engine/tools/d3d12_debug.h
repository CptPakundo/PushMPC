// d3d12_debug.h: the D3D12 debug layer and what it says, for a test program of the core (pushcore_gpu_harness)
// Test switch PUSHMPC_TEST_D3D12_DEBUG=1: the D3D12 debug layer for every D3D12 device this process makes (pushcore's included;
// enabled before pushcore loads) and a DBWIN listener thread that prints this process's debug output as "DBG: " lines. At exit:
// "D3D12DEBUG listener=<ok> errors=<n> corruption=<n> allocatorReset=<n>" (allocatorReset = ID3D12CommandAllocator::Reset while
// the GPU still runs the allocator, COMMAND_ALLOCATOR_SYNC). Needs the Graphics Tools (D3D12SDKLayers.dll).
#pragma once
#include <windows.h>
#include <d3d12.h>
#include <wrl/client.h>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>

namespace d3d12debug {
inline std::atomic<int> g_dbgErrors{0}, g_dbgCorruption{0}, g_dbgAllocReset{0}, g_dbgListener{0}, g_dbgLayer{0};
inline std::atomic<bool> g_dbgStop{false};
inline HANDLE g_dbgBufReady = nullptr, g_dbgDataReady = nullptr, g_dbgMap = nullptr, g_dbgThread = nullptr;
inline const char* g_dbgView = nullptr;
inline void summary() {
    // stop the listener first and close the DBWIN objects: output during the exit's DLL detach then finds no listener
    // (otherwise each line waits 10 s for a thread the exit has already ended)
    if (g_dbgThread) {
        g_dbgStop = true; SetEvent(g_dbgDataReady);
        WaitForSingleObject(g_dbgThread, 2000); CloseHandle(g_dbgThread); g_dbgThread = nullptr;
        if (g_dbgView) UnmapViewOfFile(g_dbgView);
        CloseHandle(g_dbgMap); CloseHandle(g_dbgDataReady); CloseHandle(g_dbgBufReady);
    }
    std::printf("D3D12DEBUG layer=%d listener=%d errors=%d corruption=%d allocatorReset=%d\n", g_dbgLayer.load(), g_dbgListener.load(),
                g_dbgErrors.load(), g_dbgCorruption.load(), g_dbgAllocReset.load());
    std::fflush(stdout);
}
inline void start() {
    HANDLE bufReady = CreateEventW(nullptr, FALSE, FALSE, L"DBWIN_BUFFER_READY");
    HANDLE dataReady = CreateEventW(nullptr, FALSE, FALSE, L"DBWIN_DATA_READY");
    HANDLE map = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, 4096, L"DBWIN_BUFFER");
    const bool fresh = GetLastError() != ERROR_ALREADY_EXISTS;
    const char* view = map ? static_cast<const char*>(MapViewOfFile(map, FILE_MAP_READ, 0, 0, 4096)) : nullptr;
    if (bufReady && dataReady && view && fresh) {
        const DWORD me = GetCurrentProcessId();
        g_dbgBufReady = bufReady; g_dbgDataReady = dataReady; g_dbgMap = map; g_dbgView = view;
        std::thread listener([=] {
            SetEvent(bufReady);
            while (WaitForSingleObject(dataReady, INFINITE) == WAIT_OBJECT_0 && !g_dbgStop) {
                DWORD pid = 0; std::memcpy(&pid, view, sizeof(pid));
                if (pid == me) {
                    const std::string line(view + 4, strnlen(view + 4, 4092));
                    if (line.find("P85-DBWIN-CHECK") != std::string::npos) g_dbgListener = 1;
                    if (line.find("D3D12 ERROR") != std::string::npos) ++g_dbgErrors;
                    if (line.find("D3D12 CORRUPTION") != std::string::npos) ++g_dbgCorruption;
                    if (line.find("CommandAllocator::Reset") != std::string::npos || line.find("COMMAND_ALLOCATOR_SYNC") != std::string::npos) ++g_dbgAllocReset;
                    static int printed = 0;   // every line up to 400, then only errors and corruption
                    if (printed++ < 400 || line.find("D3D12 ERROR") != std::string::npos || line.find("D3D12 CORRUPTION") != std::string::npos)
                        std::printf("DBG: %s%s", line.c_str(), line.empty() || line.back() != '\n' ? "\n" : "");
                }
                SetEvent(bufReady);
            }
        });
        DuplicateHandle(GetCurrentProcess(), listener.native_handle(), GetCurrentProcess(), &g_dbgThread, SYNCHRONIZE, FALSE, 0);
        listener.detach();
    } else std::printf("D3D12DEBUG: no DBWIN listener (another debug-output listener is running or the objects failed)\n");
    if (HMODULE d3d12 = LoadLibraryW(L"d3d12.dll")) {
        using GetDebugFn = HRESULT(WINAPI*)(REFIID, void**);
        if (auto get = reinterpret_cast<GetDebugFn>(GetProcAddress(d3d12, "D3D12GetDebugInterface"))) {
            Microsoft::WRL::ComPtr<ID3D12Debug> dbg;
            if (SUCCEEDED(get(IID_PPV_ARGS(&dbg)))) { dbg->EnableDebugLayer(); g_dbgLayer = 1; }
        }
    }
    OutputDebugStringA("P85-DBWIN-CHECK harness debug-output listener\n");
    std::atexit(summary);
}
}  // namespace d3d12debug

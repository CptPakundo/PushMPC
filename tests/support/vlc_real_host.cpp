// vlc_real_host: a real VLC 3 in this process, for tests/e2e/vlc-real.py: its window is never shown, its sound goes nowhere, its settings are the defaults and nothing is stored.
// It does what the words behind it say, one after the other, and prints a line of JSON for each "say":
//   vlc_real_host <log file> <VLC options, "|" between them> <step>...
//   play:<uri>  wait:<ms>  until:<film>:<pictures>:<ms> (so many of it are shown, for so long at most)  till:<ms>:<words> (they stand in the log)
//   seek:<ms>  choose (the last sound, the last subtitles, a speed, delays)  pause  resume  stop  say:<name>  watch:<ms>:<name>
//   look:<ms>:<name>:<x>:<y>  what the window holds at that place (thousandths of its size) when VLC shows the next picture: red, green, blue
//   size:<w>:<h>  the window's size
//   lose: the graphics device of PushMPC's video output is said to be gone: GetDeviceRemovedReason answers so for that one, in this process alone. No device is lost
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <dbghelp.h>
#include <tlhelp32.h>
#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <sstream>
#include <string>
#include <vector>
#include <wrl/client.h>
extern "C" int poll(struct pollfd*, unsigned, int);   // VLC's header wants its name
#include <vlc_common.h>
#include <vlc_input.h>
#include <vlc_input_item.h>
#include <vlc_playlist.h>
#include <vlc_variables.h>
#include "../../routes/vlc/pushcore_bridge/pm_status.h"
#include "../../routes/vlc/src/vlc_owned.h"
#undef min
#undef max
extern "C" {   // libvlc's own calls: its header does not go with the core's
struct libvlc_instance_t;
libvlc_instance_t* libvlc_new(int, const char* const*);
void libvlc_release(libvlc_instance_t*);
int libvlc_add_intf(libvlc_instance_t*, const char*);
void libvlc_log_set(libvlc_instance_t*, void (*)(void*, int, const void*, const char*, va_list), void*);
}

namespace {

FILE* g_log; ULONGLONG g_t0; std::atomic<ULONGLONG> g_step{ 0 }, g_quits{ 0 };   // when the step under way began; when VLC was to quit
 std::mutex g_lines; std::string g_said; std::atomic<int> g_devices{ 0 }, g_wrong{ 0 };
playlist_t* g_list; libvlc_int_t* g_vlc;
void Line(void*, int level, const void*, const char* fmt, va_list ap)
{
    constexpr int kError = 4; char b[2048]; vsnprintf(b, sizeof(b), fmt, ap);
    if (std::strstr(b, "Created the D3D11 device")) ++g_devices;
    if (level == kError && std::strstr(b, "PushMPC")) ++g_wrong;
    const std::lock_guard l(g_lines); g_said += b; g_said += '\n';
    std::fprintf(g_log, "[%6llu] %d %s\n", GetTickCount64() - g_t0, level, b); std::fflush(g_log);
}
LONG CALLBACK Crash(EXCEPTION_POINTERS* e)   // where it broke, by module and offset: a symbol tool takes those
{
    constexpr DWORD kHeap = 0xC0000374;   // STATUS_HEAP_CORRUPTION: another C library's memory was freed
    if (e->ExceptionRecord->ExceptionCode != EXCEPTION_ACCESS_VIOLATION && e->ExceptionRecord->ExceptionCode != kHeap) return EXCEPTION_CONTINUE_SEARCH;
    constexpr int kMost = 24, kExit = 9; void* at[kMost]; const int n = CaptureStackBackTrace(0, kMost, at, nullptr); std::printf("FAIL VLC broke at");
    for (int i = -1; i < n; ++i) {
        void* const a = i < 0 ? e->ExceptionRecord->ExceptionAddress : at[i]; HMODULE m = nullptr; char name[MAX_PATH] = "";
        if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, static_cast<LPCSTR>(a), &m)) GetModuleFileNameA(m, name, MAX_PATH);
        const char* const file = std::strrchr(name, '\\'); std::printf(" %s+0x%llx", file ? file + 1 : name, static_cast<unsigned long long>(static_cast<char*>(a) - reinterpret_cast<char*>(m)));
    }
    std::printf("\n"); std::fflush(stdout); ExitProcess(kExit);
}

std::string Place(DWORD64 a)   // module and offset
{
    HMODULE m = nullptr; char name[MAX_PATH] = ""; if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<LPCSTR>(a), &m)) GetModuleFileNameA(m, name, MAX_PATH);
    char b[MAX_PATH + 32]; const char* const file = std::strrchr(name, '\\'); snprintf(b, sizeof(b), " %s+0x%llx", file ? file + 1 : name, static_cast<unsigned long long>(a - reinterpret_cast<DWORD64>(m))); return b;
}
// VLC takes too long to end: where each of its threads stands, by module and offset, into the log
void Threads()
{
    constexpr int kFrames = 18; static const bool ready = SymInitialize(GetCurrentProcess(), nullptr, TRUE) != 0; const HANDLE all = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0); THREADENTRY32 e = {}; e.dwSize = sizeof(e);
    std::vector<std::pair<DWORD, std::vector<DWORD64>>> stacks; stacks.reserve(256);
    for (BOOL more = Thread32First(all, &e); more && ready; more = Thread32Next(all, &e)) {
        if (e.th32OwnerProcessID != GetCurrentProcessId() || e.th32ThreadID == GetCurrentThreadId()) continue;
        const HANDLE t = OpenThread(THREAD_ALL_ACCESS, FALSE, e.th32ThreadID); if (!t) continue;
        std::vector<DWORD64> at; at.reserve(kFrames); alignas(16) CONTEXT c = {}; c.ContextFlags = CONTEXT_FULL; SuspendThread(t);   // nothing is allocated while it stands: it may hold the heap
        if (GetThreadContext(t, &c)) {
            STACKFRAME64 f = {}; f.AddrPC.Offset = c.Rip; f.AddrFrame.Offset = c.Rbp; f.AddrStack.Offset = c.Rsp; f.AddrPC.Mode = f.AddrFrame.Mode = f.AddrStack.Mode = AddrModeFlat;
            for (int i = 0; i < kFrames && StackWalk64(IMAGE_FILE_MACHINE_AMD64, GetCurrentProcess(), t, &f, &c, nullptr, SymFunctionTableAccess64, SymGetModuleBase64, nullptr) && f.AddrPC.Offset; ++i) at.push_back(f.AddrPC.Offset);
        }
        ResumeThread(t); CloseHandle(t); stacks.emplace_back(e.th32ThreadID, at);
    }
    CloseHandle(all); const std::lock_guard l(g_lines);
    for (const auto& [id, at] : stacks) { std::string s; for (const DWORD64 a : at) s += Place(a); std::fprintf(g_log, "[%6llu] thread %lu:%s\n", GetTickCount64() - g_t0, id, s.c_str()); }
    std::fflush(g_log);
}

// the device PushMPC's output asks after, and the one that is said to be gone
using Reason = HRESULT(STDMETHODCALLTYPE*)(ID3D11Device*);
Reason g_real; std::atomic<ID3D11Device*> g_asked{ nullptr };
constexpr GUID kGone = { 0x5c2f0a11, 0x7d1e, 0x4c55, { 0x9b, 0x02, 0x31, 0x6a, 0x40, 0xd8, 0x90, 0x21 } };   // on the device itself: the next one may lie at its address
HRESULT STDMETHODCALLTYPE Told(ID3D11Device* d)
{
    HMODULE from = nullptr; GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, static_cast<LPCWSTR>(__builtin_return_address(0)), &from);
    if (from && from == GetModuleHandleW(L"libpushmpc_d3d11_plugin.dll")) g_asked = d;
    char yes = 0; UINT n = sizeof(yes); return SUCCEEDED(d->GetPrivateData(kGone, &n, &yes)) && yes ? DXGI_ERROR_DEVICE_REMOVED : g_real(d);
}
// what the window holds, taken as VLC hands it to Windows: a window nobody sees has no picture anywhere else. A small field around the place asked for, on average
struct Look { std::atomic<bool> wanted{ false }, there{ false }; double x = 0, y = 0; int rgb[3] = {}, w = 0, h = 0; } g_look;
void Take(IDXGISwapChain* s)
{
    using Microsoft::WRL::ComPtr;
    if (!g_look.wanted.exchange(false)) return;
    ComPtr<ID3D11Device> dev; ComPtr<ID3D11DeviceContext> ctx; ComPtr<ID3D11Texture2D> back, read;
    if (FAILED(s->GetDevice(IID_PPV_ARGS(&dev))) || FAILED(s->GetBuffer(0, IID_PPV_ARGS(&back)))) return;
    dev->GetImmediateContext(&ctx); D3D11_TEXTURE2D_DESC d; back->GetDesc(&d); d.Usage = D3D11_USAGE_STAGING; d.BindFlags = d.MiscFlags = 0; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    D3D11_MAPPED_SUBRESOURCE m; if (FAILED(dev->CreateTexture2D(&d, nullptr, &read))) return;
    ctx->CopyResource(read.Get(), back.Get()); if (FAILED(ctx->Map(read.Get(), 0, D3D11_MAP_READ, 0, &m))) return;
    constexpr int kHalf = 4; const int x = std::clamp(int(g_look.x * d.Width), kHalf, int(d.Width) - kHalf), y = std::clamp(int(g_look.y * d.Height), kHalf, int(d.Height) - kHalf); long sum[3] = {};
    for (int j = y - kHalf; j < y + kHalf; ++j) for (int i = x - kHalf; i < x + kHalf; ++i) {
        const uint32_t p = reinterpret_cast<const uint32_t*>(static_cast<const uint8_t*>(m.pData) + size_t(j) * m.RowPitch)[i];
        if (d.Format == DXGI_FORMAT_R10G10B10A2_UNORM) { sum[0] += (p & 1023) / 4; sum[1] += (p >> 10 & 1023) / 4; sum[2] += (p >> 20 & 1023) / 4; }
        else { const bool bgr = d.Format == DXGI_FORMAT_B8G8R8A8_UNORM || d.Format == DXGI_FORMAT_B8G8R8X8_UNORM; sum[bgr ? 2 : 0] += p & 255; sum[1] += p >> 8 & 255; sum[bgr ? 0 : 2] += p >> 16 & 255; }
    }
    ctx->Unmap(read.Get(), 0); for (int c = 0; c < 3; ++c) g_look.rgb[c] = int(sum[c] / (4 * kHalf * kHalf)); g_look.w = int(d.Width); g_look.h = int(d.Height); g_look.there = true;
}
using Shows = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*, UINT, UINT); using Shows1 = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain1*, UINT, UINT, const DXGI_PRESENT_PARAMETERS*);
Shows g_shows; Shows1 g_shows1;
HRESULT STDMETHODCALLTYPE Shown(IDXGISwapChain* s, UINT every, UINT flags) { Take(s); return g_shows(s, every, flags); }
HRESULT STDMETHODCALLTYPE Shown1(IDXGISwapChain1* s, UINT every, UINT flags, const DXGI_PRESENT_PARAMETERS* p) { Take(s); return g_shows1(s, every, flags, p); }
void* Swap(void* object, int slot, void* with)   // all objects of a kind share the table
{
    void** const at = &(*static_cast<void***>(object))[slot]; DWORD was = 0; void* const old = *at; VirtualProtect(at, sizeof(void*), PAGE_READWRITE, &was); *at = with; VirtualProtect(at, sizeof(void*), was, &was); return old;
}
bool Patch(HWND window)   // ours stay, so their tables do
{
    ID3D11Device* d = nullptr; constexpr int kGetDeviceRemovedReason = 39, kPresent = 8, kPresent1 = 22;
    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_VIDEO_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, &d, nullptr, nullptr))) return false;
    g_real = reinterpret_cast<Reason>(Swap(d, kGetDeviceRemovedReason, reinterpret_cast<void*>(&Told)));
    using Microsoft::WRL::ComPtr; ComPtr<IDXGIDevice> dxgi; ComPtr<IDXGIAdapter> card; ComPtr<IDXGIFactory2> make; IDXGISwapChain1* chain = nullptr;
    DXGI_SWAP_CHAIN_DESC1 c = {}; c.Width = c.Height = 64; c.Format = DXGI_FORMAT_B8G8R8A8_UNORM; c.SampleDesc.Count = 1; c.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT; c.BufferCount = 2; c.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    if (FAILED(d->QueryInterface(IID_PPV_ARGS(&dxgi))) || FAILED(dxgi->GetAdapter(&card)) || FAILED(card->GetParent(IID_PPV_ARGS(&make))) || FAILED(make->CreateSwapChainForHwnd(d, window, &c, nullptr, nullptr, &chain))) return false;
    g_shows = reinterpret_cast<Shows>(Swap(chain, kPresent, reinterpret_cast<void*>(&Shown))); g_shows1 = reinterpret_cast<Shows1>(Swap(chain, kPresent1, reinterpret_cast<void*>(&Shown1)));
    return true;
}

HWND g_window;
struct Input {   // what plays now, held
    input_thread_t* in = playlist_CurrentInput(g_list);
    ~Input() { if (in) vlc_object_release(in); }
    std::string Film() const
    {
        char* const uri = in ? input_item_GetURI(input_GetItem(in)) : nullptr; if (!uri) return {};
        const std::string film = std::strrchr(uri, '/') ? std::strrchr(uri, '/') + 1 : uri; VlcFree(uri); return film;
    }
    void Counts(long long& shown, long long& heard) const   // pictures and blocks of sound so far
    {
        shown = heard = 0; if (!in) return;
        input_item_t* const it = input_GetItem(in); vlc_mutex_lock(&it->lock);
        if (it->p_stats) { vlc_mutex_lock(&it->p_stats->lock); shown = it->p_stats->i_displayed_pictures; heard = it->p_stats->i_played_abuffers; vlc_mutex_unlock(&it->p_stats->lock); }
        vlc_mutex_unlock(&it->lock);
    }
};
void Say(const std::string& name, const std::string& more = {})
{
    const Input p; long long shown, heard; p.Counts(shown, heard); const std::string film = p.Film();
    const auto i = [&](const char* n) { return p.in ? static_cast<long long>(var_GetInteger(p.in, n)) : -1; };
    std::printf("{\"say\": \"%s\", \"ms\": %llu, \"film\": \"%s\", \"time\": %lld, \"state\": %lld, \"rate\": %.2f, \"sound\": %lld, \"subtitles\": %lld, \"sound_delay\": %lld, \"subtitles_delay\": %lld, \"shown\": %lld, \"heard\": %lld, \"devices\": %d, \"errors\": %d, \"scaler\": %d%s}\n",
                name.c_str(), GetTickCount64() - g_t0, film.c_str(), i("time") / 1000, i("state"), p.in ? double(var_GetFloat(p.in, "rate")) : 0.0, i("audio-es"), i("spu-es"), i("audio-delay") / 1000, i("spu-delay") / 1000, shown, heard,
                int(g_devices), int(g_wrong), int(var_GetInteger(g_vlc, PM_STATUS_SCALER)), more.c_str());
    std::fflush(stdout);
}
template <class Each> void For(DWORD ms, Each&& each)   // or until each says true
{
    constexpr DWORD kLookMs = 5;
    for (const ULONGLONG t0 = GetTickCount64(); GetTickCount64() - t0 < ms; Sleep(kLookMs)) { MSG m; while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&m); if (each()) return; }
}
void Watch(DWORD ms, const std::string& name)   // the film's clock meanwhile: how long it stood at most, and its longest step on and back
{
    long long last = -1, on = 0, back = 0; ULONGLONG moved = GetTickCount64(), stood = 0;
    For(ms, [&] {
        const Input p; const long long t = p.in ? static_cast<long long>(var_GetInteger(p.in, "time") / 1000) : -1; const ULONGLONG now = GetTickCount64();
        if (t != last) { if (last >= 0) on = std::max(on, t - last), back = std::max(back, last - t); stood = std::max(stood, now - moved); moved = now; last = t; }
        return false;
    });
    Say(name, ", \"stood\": " + std::to_string(std::max(stood, GetTickCount64() - moved)) + ", \"on\": " + std::to_string(on) + ", \"back\": " + std::to_string(back));
}
void Choose()
{
    const Input p; if (!p.in) return;
    for (const char* cat : { "audio-es", "spu-es" }) {
        vlc_value_t all; if (var_Change(p.in, cat, VLC_VAR_GETCHOICES, &all, nullptr)) continue;
        if (all.p_list->i_count) var_SetInteger(p.in, cat, all.p_list->p_values[all.p_list->i_count - 1].i_int);
        var_FreeList(&all, nullptr);
    }
    constexpr float kRate = 1.25f; constexpr int64_t kSound = 120000, kSubtitles = 80000;   // us
    var_SetFloat(p.in, "rate", kRate); var_SetInteger(p.in, "audio-delay", kSound); var_SetInteger(p.in, "spu-delay", kSubtitles);
}
bool Do(const std::string& step)
{
    const size_t at = step.find(':'); const std::string what = step.substr(0, at), with = at == step.npos ? "" : step.substr(at + 1);
    if (what == "play") { input_item_t* const it = input_item_New(with.c_str(), nullptr); playlist_AddInput(g_list, it, true, true); input_item_Release(it); }
    else if (what == "wait") For(DWORD(std::atoi(with.c_str())), [] { return false; });
    else if (what == "until") {
        std::istringstream in(with); std::string film, pictures, ms; std::getline(in, film, ':'); std::getline(in, pictures, ':'); std::getline(in, ms);
        For(DWORD(std::atoi(ms.c_str())), [&] { const Input p; long long shown, heard; p.Counts(shown, heard); return p.Film() == film && shown >= std::atoll(pictures.c_str()); });
    }
    else if (what == "till") { const std::string words = with.substr(with.find(':') + 1); For(DWORD(std::atoi(with.c_str())), [&] { const std::lock_guard l(g_lines); return g_said.find(words) != g_said.npos; }); }
    else if (what == "watch") Watch(DWORD(std::atoi(with.c_str())), with.substr(with.find(':') + 1));
    else if (what == "say") Say(with);
    else if (what == "seek") { const Input p; if (p.in) var_SetInteger(p.in, "time", std::atoll(with.c_str()) * 1000); }
    else if (what == "choose") Choose();
    else if (what == "pause") playlist_Pause(g_list);
    else if (what == "resume") playlist_Resume(g_list);
    else if (what == "stop") playlist_Stop(g_list);
    else if (what == "lose") { const char yes = 1; if (ID3D11Device* const d = g_asked) d->SetPrivateData(kGone, sizeof(yes), &yes); }
    else if (what == "size") { int w = 0, h = 0; if (sscanf(with.c_str(), "%d:%d", &w, &h) != 2) return false; SetWindowPos(g_window, nullptr, 0, 0, w, h, SWP_NOACTIVATE | SWP_NOMOVE | SWP_NOZORDER); }
    else if (what == "look") {
        std::istringstream in(with); std::string ms, name, x, y; std::getline(in, ms, ':'); std::getline(in, name, ':'); std::getline(in, x, ':'); std::getline(in, y);
        constexpr double kWhole = 1000; g_look.x = std::atof(x.c_str()) / kWhole; g_look.y = std::atof(y.c_str()) / kWhole; g_look.there = false; g_look.wanted = true;
        For(DWORD(std::atoi(ms.c_str())), [] { return g_look.there.load(); });
        const bool there = g_look.there; Say(name, there ? ", \"rgb\": [" + std::to_string(g_look.rgb[0]) + ", " + std::to_string(g_look.rgb[1]) + ", " + std::to_string(g_look.rgb[2]) + "], \"window\": [" + std::to_string(g_look.w) + ", " + std::to_string(g_look.h) + "]" : "");
    }
    else return false;
    return true;
}

}  // namespace

int main(int argc, char** argv)
{
    constexpr int kArgs = 3, kW = 3840, kH = 2160;
    if (argc <= kArgs || !std::getenv("PUSHMPC_REG_ROOT")) { std::printf("FAIL started by hand it would use the settings of whoever starts it: tests/e2e/vlc-real.py starts it\n"); return 2; }
    g_t0 = GetTickCount64(); AddVectoredExceptionHandler(1, Crash);
    if (!(g_log = std::fopen(argv[1], "w"))) return 2;
    g_step = g_t0; CloseHandle(CreateThread(nullptr, 0, [](void*) -> DWORD {   // nothing moves for so long: where every thread stands goes into the log, sooner once VLC is to quit
        constexpr ULONGLONG kStands = 60000, kQuits = 3000, kAgain = 10000;
        for (ULONGLONG said = 0;; Sleep(500)) { const ULONGLONG now = GetTickCount64(), late = g_quits ? kQuits : kStands; if (now - g_step > late && now - said > kAgain) Threads(), said = GetTickCount64(); }
    }, nullptr, 0, nullptr));
    WNDCLASSW wc = {}; wc.lpfnWndProc = DefWindowProcW; wc.hInstance = GetModuleHandleW(nullptr); wc.lpszClassName = L"vlc_real_host"; RegisterClassW(&wc);
    const auto Window = [&] { return CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, wc.lpszClassName, L"", WS_POPUP, 0, 0, kW, kH, nullptr, nullptr, wc.hInstance, nullptr); };   // never shown, and what VLC makes lies in it
    const HWND window = g_window = Window(); if (!Patch(Window())) { std::printf("NOT EXERCISED: no graphics card here\n"); return 0; }
    std::vector<std::string> words = { "--ignore-config", "--aout=adummy", "--no-video-title-show", "--dummy-quiet", "--no-media-library", "--no-metadata-network-access", "--no-auto-preparse", "--verbose=2" };
    { std::istringstream more(argv[2]); for (std::string w; std::getline(more, w, '|');) if (!w.empty()) words.push_back(w); }
    std::vector<const char*> options; for (const std::string& w : words) options.push_back(w.c_str());
    libvlc_instance_t* const vlc = libvlc_new(int(options.size()), options.data()); if (!vlc) { std::printf("FAIL no VLC\n"); return 1; }
    libvlc_log_set(vlc, Line, nullptr); g_vlc = *reinterpret_cast<libvlc_int_t**>(vlc);   // an instance's first member
    var_Create(g_vlc, "drawable-hwnd", VLC_VAR_INTEGER); var_SetInteger(g_vlc, "drawable-hwnd", intptr_t(window));   // the outputs' window, as a program that embeds VLC gives it
    if (libvlc_add_intf(vlc, "dummy")) { std::printf("FAIL no interface\n"); return 1; }
    vlc_list_t* const kids = vlc_list_children(g_vlc);
    for (int i = 0; i < kids->i_count; ++i) { auto* const o = static_cast<vlc_object_t*>(kids->p_values[i].p_address); if (!std::strcmp(o->obj.object_type, "playlist")) g_list = reinterpret_cast<playlist_t*>(o); }
    vlc_list_release(kids); if (!g_list) { std::printf("FAIL no playlist\n"); return 1; }
    for (int i = kArgs; i < argc; ++i) if (g_step = GetTickCount64(); !Do(argv[i])) { std::printf("FAIL unknown step %s\n", argv[i]); return 1; }
    g_quits = g_step = GetTickCount64();   // a person quits
    const ULONGLONG t0 = GetTickCount64(); libvlc_release(vlc); std::printf("{\"say\": \"quit\", \"took\": %llu}\n", GetTickCount64() - t0); std::fflush(stdout);
    return 0;
}

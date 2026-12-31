// SPDX-License-Identifier: GPL-3.0-or-later
// output_stand.h: PushMPC's Direct3D 11 output for VLC without VLC: the output's own files (direct3d11.c and what it calls) between a film a test plays and a
// swap chain of a window nobody sees. The stand-ins do what VLC 3.0.24's own do, as far as the output can tell. The output is opened through its module entry, on
// the test's device and chain (VLC's own way in for a program that brings them). Three things are the test's: what the bridge answers, the window's screen, the options.
#pragma once
#include <windows.h>
#include <d3d11_1.h>
#include <dxgi1_6.h>
#include <wrl/client.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include <vlc_common.h>
#include <vlc_codec.h>
#undef snprintf    // VLC's header makes MinGW's names of them, which namespace std has not
#undef vsnprintf
#undef swprintf
#include <vlc_es.h>
#include <vlc_fourcc.h>
#include <vlc_input.h>
#include <vlc_modules.h>
#include <vlc_picture_pool.h>
#include <vlc_playlist.h>
#include <vlc_plugin.h>
#include <vlc_subpicture.h>
#include <vlc_url.h>
#include <vlc_variables.h>
#include <vlc_vout_display.h>
#include "../vlc3/modules/video_chroma/d3d11_fmt.h"
#include "pm_bridge_d3d11.h"
#include "pm_again_d3d11.h"

namespace stand {
using Microsoft::WRL::ComPtr;

inline std::string log;                         // the lines since the test emptied it
inline std::map<std::string, std::string> texts;   // VLC's text options; a missing one is not there
inline std::map<std::string, int64_t> numbers;     // ... and its numbers: options, and variables somebody made (var_Create)
inline std::map<const vlc_object_t*, std::vector<vlc_object_t*>> under;   // VLC's tree, as far as the output looks into it
struct Held { picture_t pic; int refs; void (*end)(picture_t*); };
inline int alive = 0;                           // pictures nobody gave back
inline picture_t* New(const video_format_t& f)
{
    Held* h = static_cast<Held*>(std::calloc(1, sizeof(Held)));
    h->refs = 1; h->pic.format = f; ++alive;
    if (const vlc_chroma_description_t* d = vlc_fourcc_GetChromaDescription(f.i_chroma)) {
        h->pic.i_planes = int(d->plane_count);
        for (int i = 0; i < h->pic.i_planes; ++i) {
            plane_t& p = h->pic.p[i];
            p.i_lines = p.i_visible_lines = int(f.i_height * d->p[i].h.num / d->p[i].h.den);
            p.i_pixel_pitch = int(d->pixel_size);
            p.i_pitch = p.i_visible_pitch = int(f.i_width * d->p[i].w.num / d->p[i].w.den * d->pixel_size);
        }
    }
    return &h->pic;
}
inline picture_t* NewFilled(const video_format_t& f)
{
    picture_t* p = New(f);
    for (int i = 0; i < p->i_planes; ++i) p->p[i].p_pixels = static_cast<uint8_t*>(std::calloc(size_t(p->p[i].i_pitch), size_t(p->p[i].i_lines)));
    reinterpret_cast<Held*>(p)->end = [](picture_t* q) { for (int i = 0; i < q->i_planes; ++i) std::free(q->p[i].p_pixels); std::free(q); };
    return p;
}
// VLC's playlist and what plays in it, as far as the output asks them. `asked`: what was asked of the film, in its order, for the test to do as VLC would
struct Input { vlc_object_t o = {}; input_item_t* item = nullptr; int64_t at = 90 * CLOCK_FREQ; bool seeks = true, paused = false; float rate = 1; int64_t picture = 0, sound = 1, subtitles = -1; };
struct Playlist {
    bool there = false;   // the film's output belongs to a playlist
    Input films[2]; Input* now = &films[0]; std::mutex lock; std::string asked; int calls = 0;
    input_item_t entries[3] = {};
    Playlist() { for (int i = 0; i < 2; ++i) films[i].o.obj.object_type = "input", films[i].item = &entries[i]; }
    Input* Of(const vlc_object_t* o) { for (Input& f : films) if (o == &f.o) return &f; return nullptr; }
};
inline Playlist list;
inline int film = 0;   // the films that played outside the playlist: each has an item of its own
inline bool gone = false, back = true;          // the graphics device, as the output is told: this one gone, a card that makes others
inline video_palette_t palette = {};            // of the display's format, VLC's own
inline mtime_t ahead = 0;                       // VLC's clock, put forward
[[noreturn]] inline void Never(const char* what) { std::printf("FAIL: the output called %s, which this stand has not\n", what); std::exit(1); }
}  // namespace stand

extern "C" {
void vlc_Log(vlc_object_t*, int, const char*, const char*, unsigned, const char*, const char* fmt, ...)
{
    char b[1024]; va_list ap; va_start(ap, fmt); std::vsnprintf(b, sizeof(b), fmt, ap); va_end(ap);
    stand::log += b; stand::log += '\n';
}
int config_GetType(const char*) { return 0; }
int (var_Inherit)(vlc_object_t*, const char* name, int type, vlc_value_t* v)
{
    std::memset(v, 0, sizeof(*v));
    if ((type & VLC_VAR_CLASS) == VLC_VAR_STRING) { const auto t = stand::texts.find(name); if (t == stand::texts.end()) return VLC_ENOVAR; v->psz_string = strdup(t->second.c_str()); return VLC_SUCCESS; }
    const auto n = stand::numbers.find(name);
    if (n == stand::numbers.end()) return VLC_ENOVAR;
    if ((type & VLC_VAR_CLASS) == VLC_VAR_BOOL) v->b_bool = n->second != 0; else if ((type & VLC_VAR_CLASS) == VLC_VAR_FLOAT) v->f_float = float(n->second); else v->i_int = n->second;
    return VLC_SUCCESS;
}
int (var_Create)(vlc_object_t*, const char* name, int) { stand::numbers.try_emplace(name, 0); return VLC_SUCCESS; }
void (var_Destroy)(vlc_object_t*, const char* name) { stand::numbers.erase(name); }
int (var_SetChecked)(vlc_object_t* o, const char* name, int, vlc_value_t v) { if (stand::list.Of(o)) { stand::list.asked += std::string(" ") + name + " " + std::to_string(v.i_int / CLOCK_FREQ) + ";"; return VLC_SUCCESS; } const auto n = stand::numbers.find(name); if (n == stand::numbers.end()) return VLC_ENOVAR; n->second = v.i_int; return VLC_SUCCESS; }
int (var_GetChecked)(vlc_object_t* o, const char* name, int type, vlc_value_t* v)
{
    const stand::Input* const f = stand::list.Of(o); if (!f) return (var_Inherit)(o, name, type, v);
    std::memset(v, 0, sizeof(*v)); const std::string_view n = name;
    if (n == "time") v->i_int = f->at; else if (n == "state") v->i_int = f->paused ? PAUSE_S : PLAYING_S; else if (n == "can-seek") v->b_bool = f->seeks; else if (n == "rate") v->f_float = f->rate; else if (n == "video-es") v->i_int = f->picture; else if (n == "audio-es") v->i_int = f->sound; else if (n == "spu-es") v->i_int = f->subtitles;
    return VLC_SUCCESS;
}
bool module_exists(const char*) { return false; }
mtime_t mdate(void) { LARGE_INTEGER f, c; QueryPerformanceFrequency(&f); QueryPerformanceCounter(&c); return stand::ahead + mtime_t(double(c.QuadPart) * 1e6 / double(f.QuadPart)); }
void libvlc_free(void* p) { std::free(p); }
void (vlc_object_release)(vlc_object_t*) {}
void* (vlc_object_hold)(vlc_object_t* o) { return o; }
vlc_list_t* (vlc_list_children)(vlc_object_t* o)
{
    const auto at = stand::under.find(o); const std::vector<vlc_object_t*> all = at == stand::under.end() ? std::vector<vlc_object_t*>() : at->second;
    vlc_list_t* l = static_cast<vlc_list_t*>(std::calloc(1, sizeof(vlc_list_t))); l->i_count = int(all.size()); l->p_values = static_cast<vlc_value_t*>(std::calloc(all.size() + 1, sizeof(vlc_value_t)));
    for (size_t i = 0; i < all.size(); ++i) l->p_values[i].p_address = all[i];
    return l;
}
void vlc_list_release(vlc_list_t* l) { std::free(l->p_values); std::free(l); }
void vlc_mutex_init(vlc_mutex_t*) {}
void vlc_mutex_destroy(vlc_mutex_t*) {}
void vlc_mutex_lock(vlc_mutex_t*) {}
void vlc_mutex_unlock(vlc_mutex_t*) {}
void vlc_cond_init(vlc_cond_t*) {}
void vlc_cond_destroy(vlc_cond_t*) {}
void vlc_cond_signal(vlc_cond_t*) {}
void vlc_cond_wait(vlc_cond_t*, vlc_mutex_t*) { stand::Never("vlc_cond_wait"); }
int vlc_clone(vlc_thread_t*, void* (*)(void*), void*, int) { stand::Never("vlc_clone"); }
void vlc_join(vlc_thread_t, void**) { stand::Never("vlc_join"); }
int vlc_savecancel(void) { return 0; }
void vlc_restorecancel(int) {}
input_thread_t* playlist_CurrentInput(playlist_t*) { const std::lock_guard l(stand::list.lock); ++stand::list.calls; return stand::list.there && stand::list.now ? reinterpret_cast<input_thread_t*>(&stand::list.now->o) : nullptr; }
int input_Control(input_thread_t* in, int what, ...)
{
    if (what != INPUT_RESTART_ES) stand::Never("another request of the film");
    va_list a; va_start(a, what); const int track = va_arg(a, int); va_end(a);
    stand::list.asked += "film " + std::to_string(stand::list.Of(reinterpret_cast<vlc_object_t*>(in)) - stand::list.films) + (track == -VIDEO_ES ? ": picture anew;" : ": track " + std::to_string(track) + ";"); return VLC_SUCCESS;
}
input_item_t* input_GetItem(input_thread_t* in) { static input_item_t none[2] = {}; stand::Input* const f = stand::list.Of(reinterpret_cast<vlc_object_t*>(in)); return f ? f->item : in ? &none[stand::film % 2] : nullptr; }   // no local file, nothing known of it
mtime_t input_item_GetDuration(input_item_t*) { return 0; }
char* input_item_GetURI(input_item_t*) { return nullptr; }
char* vlc_uri2path(const char*) { return nullptr; }
const vlc_chroma_description_t* vlc_fourcc_GetChromaDescription(vlc_fourcc_t c)
{
    static const vlc_chroma_description_t yuv = { 3, { { { 1, 1 }, { 1, 1 } }, { { 1, 2 }, { 1, 2 } }, { { 1, 2 }, { 1, 2 } } }, 1, 8 }, yuv10 = { 3, { { { 1, 1 }, { 1, 1 } }, { { 1, 2 }, { 1, 2 } }, { { 1, 2 }, { 1, 2 } } }, 2, 10 }, nv12 = { 2, { { { 1, 1 }, { 1, 1 } }, { { 1, 1 }, { 1, 2 } } }, 1, 12 }, card = {}, rgba = { 1, { { { 1, 1 }, { 1, 1 } } }, 4, 32 };
    return c == VLC_CODEC_D3D11_OPAQUE || c == VLC_CODEC_D3D11_OPAQUE_10B ? &card : c == VLC_CODEC_I420 ? &yuv : c == VLC_CODEC_I420_10L ? &yuv10 : c == VLC_CODEC_NV12 ? &nv12 : c == VLC_CODEC_RGBA || c == VLC_CODEC_BGRA || c == VLC_CODEC_RGBA10 ? &rgba : nullptr;
}
bool vlc_fourcc_IsYUV(vlc_fourcc_t c) { return c == VLC_CODEC_I420 || c == VLC_CODEC_I420_10L; }
bool vlc_fourcc_AreUVPlanesSwapped(vlc_fourcc_t, vlc_fourcc_t) { return false; }
static const vlc_fourcc_t kNoFourcc[] = { 0 };
const vlc_fourcc_t* vlc_fourcc_GetYUVFallback(vlc_fourcc_t) { return kNoFourcc; }
const vlc_fourcc_t* vlc_fourcc_GetRGBFallback(vlc_fourcc_t) { return kNoFourcc; }
void plane_CopyPixels(plane_t* to, const plane_t* from) { for (int y = 0; y < std::min(to->i_visible_lines, from->i_visible_lines); ++y) std::memcpy(to->p_pixels + ptrdiff_t(y) * to->i_pitch, from->p_pixels + ptrdiff_t(y) * from->i_pitch, size_t(std::min(to->i_visible_pitch, from->i_visible_pitch))); }
void picture_CopyPixels(picture_t* to, const picture_t* from) { for (int i = 0; i < from->i_planes; ++i) plane_CopyPixels(&to->p[i], &from->p[i]); }
picture_t* picture_NewFromFormat(const video_format_t* f) { return stand::NewFilled(*f); }
picture_t* picture_NewFromResource(const video_format_t* f, const picture_resource_t* r) { picture_t* p = stand::New(*f); p->p_sys = r->p_sys; reinterpret_cast<stand::Held*>(p)->end = r->pf_destroy; return p; }
void picture_Release(picture_t* p) { stand::Held* h = reinterpret_cast<stand::Held*>(p); if (--h->refs == 0) { --stand::alive; h->end ? h->end(p) : std::free(p); } }
void subpicture_Delete(subpicture_t*) {}   // the test's own
struct picture_pool_t { std::vector<picture_t*> held; };   // nobody takes a picture of the output's: the test brings the film's
picture_pool_t* picture_pool_NewExtended(const picture_pool_configuration_t* c) { return new picture_pool_t{ { c->picture, c->picture + c->picture_count } }; }
picture_pool_t* picture_pool_NewFromFormat(const video_format_t*, unsigned) { return new picture_pool_t; }
void picture_pool_Release(picture_pool_t* p) { for (picture_t* x : p->held) picture_Release(x); delete p; }
void vout_display_PlacePicture(vout_display_place_t* at, const video_format_t*, const vout_display_cfg_t* cfg, bool) { *at = { 0, 0, cfg->display.width, cfg->display.height }; }   // the film fills the window
int vlc_entry__3_0_0f(vlc_set_cb, void*);   // the output's module
}

namespace stand {

struct Module { int (*open)(vlc_object_t*) = nullptr; void (*close)(vlc_object_t*) = nullptr; };
inline int Declared(void* to, void*, int what, ...)   // VLC's vlc_set_cb: what the module says of itself
{
    Module& in = *static_cast<Module*>(to); static int place;
    va_list a; va_start(a, what);
    if (what == VLC_MODULE_CREATE) *va_arg(a, void**) = &place;
    else if (what == VLC_CONFIG_CREATE) { (void)va_arg(a, int); *va_arg(a, void**) = &place; }
    else if (what == VLC_MODULE_CB_OPEN || what == VLC_MODULE_CB_CLOSE) {
        (void)va_arg(a, const char*); void* const f = va_arg(a, void*);
        if (what == VLC_MODULE_CB_OPEN) in.open = reinterpret_cast<int (*)(vlc_object_t*)>(f); else in.close = reinterpret_cast<void (*)(vlc_object_t*)>(f);
    }
    va_end(a);
    return 0;
}
inline const Module& Output()
{
    static const Module m = [] { Module x; vlc_entry__3_0_0f(Declared, &x); return x; }();
    return m;
}

// ---- the bridge and the screen, as the test says
inline pm_pc_hdr_info answer = { sizeof(pm_pc_hdr_info), PM_PC_HDR_OFF, 0, 0, 0, 0 };
inline int asked = 0;                           // how often the output asked the bridge
inline std::wstring screen = L"screen 1"; inline bool screenHdr = false; inline uint32_t screenW = 1920, screenH = 1080;
inline void Bridge()
{
    pmv::B.tried = true; pmv::B.dll = GetModuleHandleW(nullptr); pmv::B.abi = PM_PC_ABI;
    const auto there = [](auto& f) { f = reinterpret_cast<std::remove_reference_t<decltype(f)>>(reinterpret_cast<void*>(&Never)); };   // it is there, and nobody calls it
    there(pmv::B.fns.open); there(pmv::B.fns.push); there(pmv::B.fns.pollTex); there(pmv::B.fns.close); there(pmv::B.fns.describe);
    pmv::B.fns.hdr = [](const pm_pc_cfg* c, pm_pc_hdr_info* out, char* err, size_t n) { ++asked; *out = answer; if (out->method == PM_PC_HDR_RTX && !c->rtx_hdr) out->method = PM_PC_HDR_CURVE; std::snprintf(err, n, "as the test says: %d", out->method); return 0; };
    PM_DeviceGone = [](ID3D11Device* dev) { return gone ? DXGI_ERROR_DEVICE_REMOVED : dev->GetDeviceRemovedReason(); }; PM_DeviceBack = [] { return back; };
    pmv::LookAt = [](HWND) { pm::ScreenLook l; l.mon = reinterpret_cast<HMONITOR>(1); wcsncpy(l.mi.szDevice, screen.c_str(), CCHDEVICENAME - 1); l.d.hdr = screenHdr; l.d.hdrRead = true; l.d.width = screenW; l.d.height = screenH; return l; };
}

extern std::vector<uint32_t> rtx;   // rtx_stand.cpp
template <class F> F Put(void* object, int place, F with)   // into the table of the object's calls; what stood there
{
    void** const at = *static_cast<void***>(object) + place; DWORD was;
    VirtualProtect(at, sizeof(*at), PAGE_READWRITE, &was); const F old = reinterpret_cast<F>(*at); *at = reinterpret_cast<void*>(with); VirtualProtect(at, sizeof(*at), was, &was); return old;
}
// the window's screen as VLC asks Windows for it: this PC's first one, which says what screenHdr says (WARP's windows are on none; a PC without any: VLC takes what the chain can)
inline ComPtr<IDXGIOutput6> monitor;
inline void OnScreen(IDXGIFactory2* all, IDXGISwapChain* chain)
{
    enum { kGetContainingOutput = 15, kGetDesc1 = 27 };   // their places in IDXGISwapChain, IDXGIOutput6
    using Desc = HRESULT(STDMETHODCALLTYPE*)(IDXGIOutput6*, DXGI_OUTPUT_DESC1*); using On = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*, IDXGIOutput**); static Desc its;
    if (monitor) return;
    ComPtr<IDXGIAdapter1> a; ComPtr<IDXGIOutput> o;
    for (UINT i = 0; !monitor && SUCCEEDED(all->EnumAdapters1(i, &a)); ++i) if (SUCCEEDED(a->EnumOutputs(0, &o))) o.As(&monitor);
    if (!monitor) return;
    its = Put(monitor.Get(), kGetDesc1, Desc([](IDXGIOutput6* self, DXGI_OUTPUT_DESC1* to) -> HRESULT { const HRESULT hr = its(self, to); to->ColorSpace = screenHdr ? DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020 : DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709; return hr; }));
    Put(chain, kGetContainingOutput, On([](IDXGISwapChain*, IDXGIOutput** to) -> HRESULT { *to = monitor.Get(); (*to)->AddRef(); return S_OK; }));
}

struct Seen { DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN; std::vector<uint32_t> px; bool operator==(const Seen&) const = default; };   // the window's picture, its pixels as they lie there

// a film: 4:2:0 codes of 8 or 10 bit, from the processor or, card, as the graphics card's decoder gives them
struct Source {
    unsigned w, h; bool card = false, ten = false, full = false;
    video_color_space_t space = COLOR_SPACE_BT709; video_transfer_func_t transfer = TRANSFER_FUNC_BT709; unsigned light = 0;   // light: the brightest of its master, nits (0: it does not say)
    video_color_primaries_t primaries() const { return space == COLOR_SPACE_BT2020 ? COLOR_PRIMARIES_BT2020 : COLOR_PRIMARIES_BT709; }
};
struct Yuv { std::vector<uint16_t> y, u, v; };   // the codes, u and v at half the size each way
inline Yuv Grey(const std::vector<uint8_t>& luma) { return { { luma.begin(), luma.end() }, std::vector<uint16_t>(luma.size() / 4, 128), std::vector<uint16_t>(luma.size() / 4, 128) }; }

// the film open in a window of w x h
class Film {
public:
    Film(ID3D11Device* dev, unsigned w, unsigned h, const Source& src) : m_dev(dev), m_w(w), m_h(h), m_src(src)
    {
        dev->GetImmediateContext(&m_ctx);
        static const ATOM made = [] { WNDCLASSW c = {}; c.lpfnWndProc = DefWindowProcW; c.lpszClassName = L"pm_output_stand"; return RegisterClassW(&c); }();
        m_wnd = CreateWindowExW(0, reinterpret_cast<LPCWSTR>(ULONG_PTR(made)), L"", WS_POPUP, 0, 0, int(w), int(h), nullptr, nullptr, nullptr, nullptr);   // never shown
        ComPtr<IDXGIDevice> dd; ComPtr<IDXGIAdapter> a; ComPtr<IDXGIFactory2> f;
        dev->QueryInterface(IID_PPV_ARGS(&dd)); dd->GetAdapter(&a); a->GetParent(IID_PPV_ARGS(&f));
        const bool deep = answer.method != PM_PC_HDR_OFF || src.transfer != TRANSFER_FUNC_BT709 || (src.ten && src.card);   // as the output opens its own (direct3d11.c SwapChainFormat)
        DXGI_SWAP_CHAIN_DESC1 s = {};
        s.Width = w; s.Height = h; s.Format = deep ? DXGI_FORMAT_R10G10B10A2_UNORM : DXGI_FORMAT_R8G8B8A8_UNORM; s.SampleDesc.Count = 1; s.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT; s.BufferCount = 3; s.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
        f->CreateSwapChainForHwnd(dev, m_wnd, &s, nullptr, nullptr, &m_chain); OnScreen(f.Get(), m_chain.Get());
        static const GUID width = { 0xf1b59347, 0x1643, 0x411a, { 0xad, 0x6b, 0xc7, 0x80, 0x17, 0x7a, 0x06, 0xb6 } }, height = { 0x6ea976a0, 0x9d60, 0x4bb7, { 0xa5, 0xa9, 0x7d, 0xd1, 0x18, 0x7f, 0xc9, 0xbd } };   // direct3d11.c GUID_SWAPCHAIN_WIDTH, _HEIGHT
        m_chain->SetPrivateData(width, sizeof(w), &w); m_chain->SetPrivateData(height, sizeof(h), &h);
        numbers["winrt-swapchain"] = int64_t(m_chain.Get()); numbers["winrt-d3dcontext"] = int64_t(m_ctx.Get());
        numbers["pushmpc-d3d11-hw-blending"] = 1; texts.try_emplace("pushmpc-d3d11-upscale", "auto"); texts.try_emplace("pushmpc-d3d11-hdr", "auto");
        m_cfg.display.width = w; m_cfg.display.height = h; m_cfg.display.sar = { 1, 1 }; m_cfg.is_display_filled = true; m_cfg.zoom.num = m_cfg.zoom.den = 1;
        video_format_t& v = m_vd.source;
        v.i_chroma = !src.card ? (src.ten ? VLC_CODEC_I420_10L : VLC_CODEC_I420) : src.ten ? VLC_CODEC_D3D11_OPAQUE_10B : VLC_CODEC_D3D11_OPAQUE;
        v.i_width = v.i_visible_width = src.w; v.i_height = v.i_visible_height = src.h; v.i_sar_num = v.i_sar_den = 1; v.i_frame_rate = 24; v.i_frame_rate_base = 1;
        Mean(v, src); m_pool = v;
        ++film; m_player.obj.object_type = "player"; m_input.obj.object_type = "input"; decoder_t& dec = m_decs[0]; dec.obj.object_type = "decoder"; m_vd.obj.parent = &m_player; if (list.there) m_player.obj.object_type = "playlist";
        dec.fmt_out.i_cat = VIDEO_ES; dec.fmt_out.video = v; under[&m_player] = { VLC_OBJECT(&m_vd), &m_input }; under[&m_input] = { VLC_OBJECT(&dec) };
        m_vd.fmt = v; m_vd.fmt.p_palette = &palette; m_vd.cfg = &m_cfg; m_vd.obj.object_type = "vout display"; m_vd.obj.force = true;
        m_vd.owner.event = [](vout_display_t*, int, va_list) {};
        open = Output().open(VLC_OBJECT(&m_vd)) == VLC_SUCCESS;
        if (open) m_vd.pool(&m_vd, 3);
    }
    ~Film() { Close(); under.erase(&m_player); under.erase(&m_input); if (m_wnd) DestroyWindow(m_wnd); }
    // the next film of the list, of the same size and chroma: VLC keeps the output, its source and its pictures, and only the decoder is another one
    void Next(const Source& src) { ++film; m_src = src; decoder_t& d = m_decs[++m_films % 2]; d = m_decs[(m_films + 1) % 2]; Mean(d.fmt_out.video, src); under[&m_input] = { VLC_OBJECT(&d) }; }
    // the picture that stands is drawn once more, as VLC does for a subtitle or a new size of the window
    Seen Again(const Yuv& codes) { m_at -= CLOCK_FREQ / 24; return Show(codes); }
    void Crop(unsigned top) { m_vd.source.i_y_offset = top; m_vd.source.i_visible_height = m_src.h - 2 * top; }   // the user's, in the film
    void Close() { if (open && m_vd.fmt.p_palette != &palette) Never("video_format_Clean on VLC's own format"); if (open) Output().close(VLC_OBJECT(&m_vd)); open = false; }
    // the next picture as VLC's video thread shows it; sub: over it (null: none). What the window holds then
    Seen Show(const Yuv& codes, subpicture_t* sub = nullptr)
    {
        if (m_src.light) Light(m_pool, m_src);   // a decoder writes it into the pool's picture where its film has it, and nobody takes it out again
        picture_t* p = m_src.card ? Decoded(codes) : NewFilled(m_pool);
        p->date = m_at += CLOCK_FREQ / 24;
        const std::vector<uint16_t>* const plane[] = { &codes.y, &codes.u, &codes.v };
        if (!m_src.card)
            for (int i = 0; i < 3; ++i) for (size_t k = 0; k < plane[i]->size(); ++k) { const size_t w = m_src.w / (i ? 2 : 1); uint8_t* const row = p->p[i].p_pixels + k / w * size_t(p->p[i].i_pitch); if (m_src.ten) reinterpret_cast<uint16_t*>(row)[k % w] = (*plane[i])[k]; else row[k % w] = uint8_t((*plane[i])[k]); }
        m_vd.manage(&m_vd);
        m_vd.prepare(&m_vd, p, sub);
        Seen s = Window();
        m_vd.display(&m_vd, p, sub);
        return s;
    }
    std::function<void(ID3D11Texture2D*)> with;   // what a filter in front does with the next pictures' textures
    bool open = false, strange = false, bare = false;   // the next pictures from the card: strange: say a format no scaler knows; bare: lie where the driver's processor takes none

private:
    static void Light(video_format_t& v, const Source& s) { constexpr uint32_t kUnit = 10000; v.mastering = {}; v.mastering.max_luminance = s.light * kUnit; v.lighting.MaxCLL = uint16_t(s.light); }
    static void Mean(video_format_t& v, const Source& s) { v.transfer = s.transfer; v.primaries = s.primaries(); v.space = s.space; v.b_color_range_full = s.full; Light(v, s); }
    picture_t* Decoded(const Yuv& codes)
    {
        const size_t one = m_src.ten ? 2 : 1, luma = codes.y.size();
        std::vector<uint8_t> px(luma * 3 / 2 * one);
        const auto put = [&](size_t i, uint16_t code) { if (m_src.ten) reinterpret_cast<uint16_t*>(px.data())[i] = uint16_t(code << 6); else px[i] = uint8_t(code); };
        for (size_t i = 0; i < luma; ++i) put(i, codes.y[i]);
        for (size_t i = 0; i < codes.u.size(); ++i) { put(luma + i * 2, codes.u[i]); put(luma + i * 2 + 1, codes.v[i]); }
        D3D11_TEXTURE2D_DESC d = {}; d.Width = m_src.w; d.Height = m_src.h; d.MipLevels = d.ArraySize = 1; d.Format = m_src.ten ? DXGI_FORMAT_P010 : DXGI_FORMAT_NV12; d.SampleDesc.Count = 1; d.BindFlags = D3D11_BIND_SHADER_RESOURCE | (bare || strange ? 0 : D3D11_BIND_DECODER);
        ComPtr<ID3D11Texture2D> t;
        if (FAILED(m_dev->CreateTexture2D(&d, nullptr, &t))) { d.BindFlags = D3D11_BIND_SHADER_RESOURCE; m_dev->CreateTexture2D(&d, nullptr, &t); }   // WARP has none for a decoder
        m_ctx->UpdateSubresource(t.Get(), 0, nullptr, px.data(), UINT(m_src.w * one), 0);
        if (with) with(t.Get());
        picture_t* p = New(m_pool); picture_sys_t* s = static_cast<picture_sys_t*>(std::calloc(1, sizeof(picture_sys_t)));
        for (int i = 0; i < 2; ++i) {   // each plane's view of the array slice, as VLC's decoder makes them
            D3D11_SHADER_RESOURCE_VIEW_DESC v = {}; v.Format = m_src.ten ? (i ? DXGI_FORMAT_R16G16_UNORM : DXGI_FORMAT_R16_UNORM) : i ? DXGI_FORMAT_R8G8_UNORM : DXGI_FORMAT_R8_UNORM; v.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DARRAY; v.Texture2DArray.MipLevels = 1; v.Texture2DArray.ArraySize = 1;
            m_dev->CreateShaderResourceView(t.Get(), &v, &s->resourceView[i]);
        }
        s->texture[0] = t.Detach(); s->context = m_ctx.Get(); s->context->AddRef(); s->formatTexture = strange ? DXGI_FORMAT_R8_UNORM : d.Format;
        p->p_sys = s;
        reinterpret_cast<Held*>(p)->end = [](picture_t* q) { ReleasePictureSys(q->p_sys); std::free(q->p_sys); std::free(q); };
        return p;
    }
    Seen Window()
    {
        ComPtr<ID3D11Texture2D> b, r; m_chain->GetBuffer(0, IID_PPV_ARGS(&b));
        D3D11_TEXTURE2D_DESC d; b->GetDesc(&d);
        Seen s; s.format = d.Format; s.px.resize(size_t(m_w) * m_h);
        d.Usage = D3D11_USAGE_STAGING; d.BindFlags = 0; d.MiscFlags = 0; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        m_dev->CreateTexture2D(&d, nullptr, &r); m_ctx->CopyResource(r.Get(), b.Get());
        D3D11_MAPPED_SUBRESOURCE m = {};
        if (SUCCEEDED(m_ctx->Map(r.Get(), 0, D3D11_MAP_READ, 0, &m))) { for (unsigned y = 0; y < m_h; ++y) std::memcpy(&s.px[size_t(y) * m_w], static_cast<const uint8_t*>(m.pData) + size_t(y) * m.RowPitch, size_t(m_w) * 4); m_ctx->Unmap(r.Get(), 0); }
        return s;
    }
    ComPtr<ID3D11Device> m_dev; ComPtr<ID3D11DeviceContext> m_ctx; ComPtr<IDXGISwapChain1> m_chain; HWND m_wnd = nullptr;
    unsigned m_w, m_h; Source m_src; mtime_t m_at = VLC_TS_0;
    vout_display_cfg_t m_cfg = {}; vout_display_t m_vd = {}; video_format_t m_pool = {};
    vlc_object_t m_player = {}, m_input = {}; decoder_t m_decs[2] = {}; int m_films = 0;
};

// a subtitle of one region, R G B A
struct Subtitle {
    Subtitle(int x, int y, unsigned w, unsigned h)
    {
        video_format_t f = {}; f.i_chroma = VLC_CODEC_RGBA; f.i_width = f.i_visible_width = w; f.i_height = f.i_visible_height = h; f.i_sar_num = f.i_sar_den = 1; f.transfer = TRANSFER_FUNC_SRGB; f.primaries = COLOR_PRIMARIES_SRGB;
        r.fmt = f; r.p_picture = NewFilled(f); r.i_x = x; r.i_y = y; r.i_alpha = 255; s.p_region = &r;
    }
    ~Subtitle() { picture_Release(r.p_picture); }
    subpicture_t* Over(unsigned w, unsigned h) { s.i_original_picture_width = int(w); s.i_original_picture_height = int(h); return &s; }
    subpicture_region_t r = {}; subpicture_t s = {};
};

}  // namespace stand

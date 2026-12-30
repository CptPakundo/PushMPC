// SPDX-License-Identifier: GPL-3.0-or-later
#include <vlc_common.h>
#include <vlc_input.h>
#include <vlc_playlist.h>
#include <vlc_variables.h>
#undef min                      // windows.h's (the build force-includes winsock2.h)
#undef max
#include <atomic>
#include <cstring>
#include <wrl/client.h>
#include "pm_again_d3d11.h"
#include "../../../../../../../platform/gpu/adapter.h"

namespace {

constexpr mtime_t kApart = 60 * CLOCK_FREQ;     // a new output that loses its device this soon after the last loss: something loses it again and again, and going on would only go round
constexpr mtime_t kLook = CLOCK_FREQ / 2;       // between two looks for a card
constexpr mtime_t kCard = 30 * CLOCK_FREQ;      // while a driver is exchanged Windows draws with its own; no card within this: the film goes on on what there is
constexpr mtime_t kTracks = 3 * CLOCK_FREQ;     // until then a film's tracks are known
constexpr mtime_t kStays = 20 * CLOCK_FREQ;     // an output that stays for so long after the asking is not closed any more
constexpr UINT kMicrosoft = 0x1414;             // the maker of Windows' own drawing
std::atomic<mtime_t> s_lost{ 0 };               // the last loss a film went on after

bool CardThere()
{
    const HMODULE dll = GetModuleHandleW(L"d3d11.dll");
    const auto make = dll ? reinterpret_cast<PFN_D3D11_CREATE_DEVICE>(reinterpret_cast<void *>(GetProcAddress(dll, "D3D11CreateDevice"))) : nullptr;
    Microsoft::WRL::ComPtr<ID3D11Device> device; pm::GpuAdapter card;
    return make && SUCCEEDED(make(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, nullptr)) && pm::AdapterOfDevice(device.Get(), card) && card.vendor != kMicrosoft;
}
playlist_t *ListOf(vlc_object_t *o)
{
    while (o && std::strcmp(o->obj.object_type, "playlist")) o = o->obj.parent;
    return reinterpret_cast<playlist_t *>(o);
}

} // namespace

pm_gone_fn PM_DeviceGone = [](ID3D11Device *d) { return d->GetDeviceRemovedReason(); };
pm_back_fn PM_DeviceBack = CardThere;

bool PM_Again(vlc_object_t *output, ID3D11Device *device, pm_again *a)
{
    constexpr mtime_t kNever = INT64_MAX;
    const mtime_t now = mdate();
    playlist_t *const list = a->gone && now >= a->next ? ListOf(output) : nullptr;
    if (!a->gone) {
        const HRESULT why = PM_DeviceGone(device);
        if (SUCCEEDED(why)) return false;
        *a = { true, a->opened, now, now, {}, 0 };
        const mtime_t last = s_lost;
        playlist_t *const l = ListOf(output);
        if (!l) { a->next = kNever; msg_Err(output, "PushMPC: the graphics device is gone (0x%08lx), and the program that plays the film has to open it again", static_cast<unsigned long>(why)); }
        else if (last && a->opened > last && now - last < kApart) {   // this film rests; the next one, with this output kept for it, is asked
            msg_Err(output, "PushMPC: the graphics device is gone (0x%08lx) for the second time in %d s: open the film again to see it", static_cast<unsigned long>(why), int((now - last) / CLOCK_FREQ));
            if (input_thread_t *const in = playlist_CurrentInput(l)) { a->asked[0] = in; a->asked[1] = input_GetItem(in); a->rests = true; vlc_object_release(in); }
        }
        else { msg_Warn(output, "PushMPC: the graphics device is gone (0x%08lx), with the decoder's pictures on it: the film's picture comes back as soon as there is one", static_cast<unsigned long>(why)); s_lost = now; }
        return true;
    }
    if (!list) return true;
    a->next = now + kLook;
    input_thread_t *const in = playlist_CurrentInput(list);   // held; the list lives as long as an output of its does: VLC's quitting waits for its thread, which closes them
    if (!in) return true;                                     // between two films
    const void *const film = input_GetItem(in);               // the input's address alone says nothing: the next one may lie there
    const bool another = a->asked[0] != in || a->asked[1] != film;
    if (var_GetInteger(in, "video-es") >= 0) a->none = 0; else if (!a->none) a->none = now;
    if (another && a->none) {                                 // sound with VLC's visualisation: no picture track to start anew, and a seek would only be heard. A film just chosen has none yet
        if (now - a->none < kTracks) { vlc_object_release(in); return true; }
        msg_Info(output, "PushMPC: what plays has no picture track of its own: its picture comes back with the next title");
        a->asked[0] = in; a->asked[1] = film; a->rests = true;
    }
    else if (another && (PM_DeviceBack() || now - a->lost > kCard)) {
        const mtime_t at = var_GetInteger(in, "time");
        input_Control(in, INPUT_RESTART_ES, -VIDEO_ES);
        if (at > 0 && var_GetBool(in, "can-seek")) var_SetInteger(in, "time", at);   // so that the new decoder starts on a whole picture; without, the next one it finds
        msg_Info(output, "PushMPC: the film's picture starts anew on a new graphics device, at %d s", int(at / CLOCK_FREQ));
        a->asked[0] = in; a->asked[1] = film; a->when = now; a->rests = false;
    }
    else if (!another && !a->rests && now - a->when > kStays) {   // asked once, and this output is still there: asking again would only seek again
        msg_Warn(output, "PushMPC: the film's picture did not start anew: open the film again to see it");
        a->rests = true;
    }
    vlc_object_release(in);
    return true;
}

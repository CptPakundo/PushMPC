// SPDX-License-Identifier: GPL-3.0-or-later
// PushMPC: the film goes on after the graphics device was lost (the driver restarted or was exchanged). VLC's decoder works on the output's own device, so its
// pictures went with it. The output asks the film's input for VLC's own restart of the video track: the decoder and this output close, and both open anew on a new
// device. All else goes on as it is: sound, subtitles, their delays, the speed, a pause, a programme, a title. Nothing here waits, and nothing outlives the output.
#ifndef PM_AGAIN_D3D11_H
#define PM_AGAIN_D3D11_H
#include <vlc_common.h>
#include <d3d11.h>
#ifdef __cplusplus
extern "C" {
#endif
/* an output's own part of it, all 0 at its open but for `opened` */
struct pm_again {
    bool        gone;       /* the device is gone: nothing is drawn any more */
    mtime_t     opened;     /* when this output opened */
    mtime_t     lost;       /* when it was gone */
    mtime_t     next;       /* no look before that */
    const void *asked[2];   /* the input that was asked, with its film, and when: once each; another one, with this output kept for it, is asked too */
    mtime_t     when;
    mtime_t     none;       /* since when what plays shows no picture track; 0: it does */
    bool        rests;      /* nothing more is asked of that one, and the log says so */
};
typedef HRESULT (*pm_gone_fn)(ID3D11Device *);
typedef bool (*pm_back_fn)(void);
extern pm_gone_fn PM_DeviceGone;                 /* failed: the device is gone, and why; a test says it itself */
extern pm_back_fn PM_DeviceBack;                 /* a graphics card makes devices again; a test says it itself */
/* at each turn of VLC's video thread, also when no picture comes any more. True: the device is gone */
bool PM_Again(vlc_object_t *output, ID3D11Device *, struct pm_again *);
#ifdef __cplusplus
}
#endif
#endif

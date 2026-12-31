// warm_state.h: the process warm state of the core, one owner for what the instances of one process share and keep warm between
// opens: the graph lock, the NGX core cache (with the device it holds and its one user), the kept VideoSuperRes models and the
// fast start (pushcore_prewarm / prewarm2) that fills them before the first open. Its code stands in warm_state.cpp.
//
// MPC-HC opens one file after another, each with a new renderer and D3D11 device, but D3D12 devices are per-adapter singletons:
// the NGX core of the last graph (NGX Init is ~2.6 s of a 3.3 s open) stays alive with a reference on its D3D12 device, and the
// next graph on the same device borrows it (NgxCoreCache's own rules: same key, no live parameters, device not removed). One
// instance at a time may use it; a second concurrent instance gets a private cache. Graph build and teardown are serialised
// process-wide (graphLock) because NgxCoreCache is single-threaded by design.
#pragma once
#include "engine/src/core_types.h"
#include <mutex>
#include <string>

namespace pushmpc::core::warm {

extern std::timed_mutex graphLock;   // graph build and teardown, process-wide
// The process NGX core cache for `user` on `device` when no instance holds it (the caller holds graphLock); nullptr = it is
// held: the caller uses its private cache.
veyra::ngx::NgxCoreCache* borrowCache(const void* user, ID3D12Device* device);
// The borrower's close (graphLock held): the NGX core stays warm for the next file, unless the device is gone.
void returnCache(bool deviceLost);
// `user` raised a fault and is not closed: the cache stays with it, for good, and the next graph gets a new one. Needs no lock
void leaveCache(const void* user);
// P25: the kept VideoSuperRes models of `device` go (a lost device)
void purgeVfx(ID3D12Device* device, const char* why);

// Fast start: its three exports (pushcore_prewarm / prewarm2 / prewarmRelease) stand in warm_state.cpp
void logPrewarm();       // the prewarm's note into the open's log (the log file is opened there)
void openDone();         // a successful open: releasePrewarm, and later graphs wait for a running NGX prewarm

}  // namespace pushmpc::core::warm

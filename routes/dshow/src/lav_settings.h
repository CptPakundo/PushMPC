// LAV Video's settings interface (LAVFilters' include/LAVVideoSettings.h, GPL-2.0-or-later): the double-rate
// deinterlacer for a file measured interlaced. The header comes from the pinned LAVFilters tag at configure time
// (scripts/lav-pin.json, -DPUSHMPC_FETCH_LAV=ON in CI); without it the filter keeps stepping aside for such files.
// The one place that sets PM_HAVE_LAV: the filter class has members that depend on it, so every file must see the same value.
#pragma once
#include <windows.h>
#include <unknwn.h>
#if __has_include(<LAVVideoSettings.h>)
#include <LAVVideoSettings.h>
#define PM_HAVE_LAV 1
#pragma message("PushMpcFilter: compiled with LAV Video's settings interface (LAVVideoSettings.h): the double-rate deinterlacer path is in")
#else
#define PM_HAVE_LAV 0
#pragma message("PushMpcFilter: compiled WITHOUT LAVVideoSettings.h: interlaced files pass through for the renderer to deinterlace")
#endif

// The stored settings: platform/store/registry.h. This name stays for its includers until the folder move (plan step d03).
// S13: and THE Windows loader of every route (the filter, its page, mpv, VLC, VapourSynth, the app): the stored settings with the
// user's Auto policy set bound (policy_files.h Bind over the data root's policy folder, once per process). The hosts' typed and
// settings.ini loaders bind in vsplugin/src/platform.h StoredSettings.
#pragma once
#include "platform/store/registry.h"
#include "platform/store/policy_files.h"
#include "pushmpc/include/pushmpc/pm_data_root.h"

namespace pm {
inline Settings LoadUserSettings() { policy_files::Bind(DataPath(L"policy")); return LoadSettings(); }
}  // namespace pm

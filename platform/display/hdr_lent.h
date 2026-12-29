// HDR10+ Gaming, what this PC has lent: where the records lie, and giving back what players that are gone left behind, without a player
// (the helper, platform/os/keeper.h; a player does it through its controller). The rule: logic/hdr/gaming.h GiveBackLeft.
#pragma once
#include "hdr_watch.h"

#ifdef _WIN32
#include "../gpu/nvidia/hdr_gaming.h"
#include "../os/crash_store.h"
#include "../os/process.h"

namespace pm::hdr {

// null: no data folder, or a run in a settings root of its own (pm_root.h: a test, a trial), which has no screen and no driver
inline std::shared_ptr<ICrashStore> LentRecords()
{
    const std::wstring folder = DefaultCrashRoot();
    return pm::Root() != names::kRegRoot || folder.empty() ? nullptr : std::make_shared<FileCrashStore>(folder);
}
inline GivenBack GiveBackLent()
{
    const auto records = LentRecords();
    if (!records || records->Load().empty()) return {};   // nothing lent: the driver is not even loaded
    NvapiBackend driver;
    const auto live = ReadActiveDisplays();
    return GiveBackLeft(driver, *records, [](const CrashRecord& r) { return ProcessAlive(r.ownerPid, r.ownerStart); },
                        [&](const std::string& key) { for (const auto& a : live) if (a.record.key == key) return a.gdi; return std::string(); }, true);
}

}  // namespace pm::hdr
#endif

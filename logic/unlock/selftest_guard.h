// The crash guard of a community unlock's self-test (DmlVfg, HelixFg, HlxFsr4, the DLSS-G port): pure rules only.
// While a self-test runs, HKCU ...\SelfTest\<Name> "Running" names its owner "<key>|<pid>|<process start>" (start: the
// process creation FILETIME, so a reused pid is not taken for the owner). At a graph's open the record decides:
//   no record, or another card / driver / port version's  -> Start: this process owns the test now
//   this key, owner process alive (this process or another) -> Wait: no own test and no crash record; the owner records
//   this key, owner gone (or an old record without a pid)   -> Crash: the earlier self-test ended its player process
// engine/include/pushmpc/unlocks.h (GuardOpen) keeps one owner per process per unlock; routes/dshow/tools/auto_test checks these rows.
#pragma once
#include <cstdint>
#include <cwchar>
#include <string>

namespace pm::unlock {

struct GuardOwner { std::wstring key; uint32_t pid = 0; uint64_t start = 0; };
enum class GuardStep { Start, Wait, Crash };

inline std::wstring FormatOwner(const GuardOwner& o)
{
    return o.key + L"|" + std::to_wstring(o.pid) + L"|" + std::to_wstring(o.start);
}
// "<key>" alone (the format before 12-08) parses with pid 0: no owner to ask, so it reads as a crash
inline GuardOwner ParseOwner(const std::wstring& v)
{
    GuardOwner o;
    const size_t b = v.rfind(L'|'), a = b == std::wstring::npos || b == 0 ? std::wstring::npos : v.rfind(L'|', b - 1);
    if (a == std::wstring::npos) { o.key = v; return o; }
    o.key = v.substr(0, a);
    o.pid = uint32_t(std::wcstoul(v.c_str() + a + 1, nullptr, 10));
    o.start = std::wcstoull(v.c_str() + b + 1, nullptr, 10);
    return o;
}
// ownerAlive: the record's pid runs now with the same start time (the caller asks the OS; its own process counts)
inline GuardStep DecideGuard(const GuardOwner& rec, const std::wstring& key, bool ownerAlive)
{
    if (rec.key.empty() || rec.key != key) return GuardStep::Start;
    return rec.pid != 0 && ownerAlive ? GuardStep::Wait : GuardStep::Crash;
}

// the crash reason up to 12-08; its FAIL records may come from two graphs of one process (not a crash): re-tested once
inline constexpr const wchar_t* kOldCrashReason = L"an earlier self-test did not finish (the player closed unexpectedly)";
inline constexpr const wchar_t* kCrashReason = L"an earlier self-test did not finish (its player process ended while it ran)";

}  // namespace pm::unlock

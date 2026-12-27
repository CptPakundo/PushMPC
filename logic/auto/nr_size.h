// logic/auto/nr_size.h - Neural Rendering's work sizes: one row per size policy of the engine, and the one size parser the policy
// reader declares (NrSizeDeclared). Pure data, no cost model: the policy reader (ladder.h) and the cost model (nr_cost.h) both read it.
#pragma once
#include <cstddef>
#include <iterator>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include "../settings/settings.h"                         // kNrSizeNative
#include "../../engine/include/pushmpc/pushcore_abi.h"   // PUSHCORE_NR_SIZE_REALTIME / _AUTO

namespace pm {

// The engine's size policies (pipeline::NrSizePolicy), one row each
struct NrSize { int policy, boxH; const wchar_t* label; };   // boxH: the height of the 16:9 box it fits the input into, 0 = none
inline constexpr int kNrSizeRealtime = 0, kNrSize480 = 2, kNrSize720 = 3, kNrSize900 = 4, kNrSize1440 = 5, kNrSizeAuto = 6;   // the engine's numbers; kNrSizeNative: settings.h
inline constexpr NrSize kNrSizes[] = { { kNrSizeRealtime, 1080, L"1080p" }, { kNrSizeNative, 0, L"native" }, { kNrSize480, 480, L"480p" }, { kNrSize720, 720, L"720p" },
    { kNrSize900, 900, L"900p" }, { kNrSize1440, 1440, L"1440p" }, { kNrSizeAuto, 1080, L"1080p" } };
constexpr bool NrSizesInOrder() { for (size_t i = 0; i < std::size(kNrSizes); ++i) if (kNrSizes[i].policy != int(i)) return false; return true; }
static_assert(NrSizesInOrder() && kNrSizeRealtime == int(PUSHCORE_NR_SIZE_REALTIME) && kNrSizeAuto == int(PUSHCORE_NR_SIZE_AUTO), "kNrSizes: index = the engine's number");
// the policy's row; null = a manual percent + 100 (125..200) or no policy
inline constexpr const NrSize* NrSizeOf(int size) { return size >= 0 && size < int(std::size(kNrSizes)) ? &kNrSizes[size] : nullptr; }

// NRS7 / S11: NR priority Performance's work-size steps are the policy data's nr.size levels, largest first (types.json, push.nr:
// native, 5 = 1440p, realtime = the 1080p box). Auto lowers NR's work size along these before any frame generation multiplier step-down;
// NR priority Visuals and a size the presets do not set (Custom / an older core: the engine's default) never move. The one size
// parser: an engine number, or native / realtime (-1: none). The reader declares these natives (NrSizeDeclared, policy.h Declared),
// so a level it cannot read fails the parse at start with its reason.
inline int NrSizeParse(std::string_view v) { return v == "native" ? kNrSizeNative : v == "realtime" ? kNrSizeRealtime : v.size() == 1 && NrSizeOf(v[0] - '0') ? v[0] - '0' : -1; }
inline std::pair<const std::string, std::set<std::string>> NrSizeDeclared()
{
    std::set<std::string> n{ "native", "realtime" };
    for (size_t i = 0; i < std::size(kNrSizes); ++i) n.insert(std::to_string(i));
    return { "nr.size/push.nr", n };
}

} // namespace pm

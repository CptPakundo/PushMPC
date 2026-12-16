// logic/auto/decide_text.h - the plan's text: the formatter the hosts that show Auto's notes (the why line, the OSD, the logs) plan
// with. decide.h words each note beside its rule and formats it through Tx::F; this is the one PlanText, std::format with the
// format string checked at compile time. Only text users include it (Windows hosts); the plan core stays free of <format>.
#pragma once
#include <format>
#include <string>
#include <utility>
#include "decide.h"

namespace pm {

struct PlanText {
    template <class... A> static std::wstring F(std::wformat_string<A...> f, A&&... a) { return std::format(f, std::forward<A>(a)...); }
};
// decide.h AnimeStepKept's answer in words: "" = kept; else why not, in the preset's own name (its data)
inline std::wstring AnimeStepText(const Settings& s, const AnimeStep& a)
{
    if (!a.gaveWayAt) return {};
    return PlanText::F(L"{} keeps {}x with {} (the anime upscaler would lower frame generation to {}x)", stored::Wide(policy::OrderOf(s.preset).policy.name),
                       a.multiplier, UpRowOf(a.kept).full, a.gaveWayAt);
}

} // namespace pm

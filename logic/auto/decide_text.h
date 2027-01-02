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
// decide.h AnimeStepKept's answer in words: "" = the plan takes it; else why not, in the preset's own name (its data)
inline std::wstring AnimeStepText(const Settings& s, const AnimeStep& a)
{
    if (a.arms) return {};
    const auto frames = [&](const Choice& c) { return a.own.multiplier == a.with.multiplier ? std::format(L"{}x {} {}", c.multiplier, ShownWord(settings::kWords_fgMethod, int(c.fgMethod)), QualityName(c.fgMethod, c.fgQuality)) : std::format(L"{}x", c.multiplier); };
    const std::wstring keeps = PlanText::F(L"{} keeps {} with {}", stored::Wide(policy::OrderOf(s.preset).policy.name), frames(a.own), UpRowOf(a.own.srMethod).full);
    return frames(a.own) == frames(a.with) ? keeps : keeps + PlanText::F(L" (the anime upscaler would lower frame generation to {})", frames(a.with));
}

} // namespace pm

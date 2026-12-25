// logic/update/trial.h: what the engine's self-test says of each method of a part, and what an update may not take away. Pure.
//   One word per method: kPass (it opened and its picture is whole), kRefused (its files are there and it does not start, or makes no
//   picture), kNone (no files here, or not for this card), kDeviceLost (the graphics device was gone by then: nothing is said of the method). kInUse is the host's own word (Beside). The self-test writes "<word>; <its reason>" (engine/src/part_selftest.cpp).
#pragma once
#include "../../engine/include/pushmpc/pm_components.h"   // the words
#include "../json.h"
#include <algorithm>
#include <cctype>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>

namespace pm::update {
inline constexpr const char* kSayBusy = "other programs used the graphics card while it was tried";   // why new files go back without a verdict
inline constexpr const char *kPass = "pass", *kRefused = "refused", *kNone = "none", *kDeviceLost = "device lost", *kInUse = "in use", *kMethodField = "methods.";
using Methods = std::map<std::string, std::string>;   // "<part>/<method>" -> "<word>; <reason>"

inline bool Passes(const std::string& said) { return said.rfind(kPass, 0) == 0; }
inline bool Refuses(const std::string& said) { return said.rfind(kRefused, 0) == 0; }
inline bool InUse(const std::string& said) { return said.rfind(kInUse, 0) == 0; }
inline bool Unsaid(const std::string& said) { return said.rfind(kDeviceLost, 0) == 0 || InUse(said); }
// what a card said while other programs used it: a method that ran, runs; that one did not is no verdict
inline Methods Beside(Methods m, bool others) {
    if (others) for (auto& [method, said] : m) if (Refuses(said)) said = std::string(kInUse) + "; other programs used the graphics card (" + said + ")";
    return m;
}
// The core's own start-up check by the same rule: where the graphics card's step of it fails (ofCard: this exit code says so) beside other programs, it is asked once more; so again =
// busy, no verdict. ask: its exit code, and whether other programs used the card meanwhile
struct Start { int code = -1; bool busy = false; };
template <class Ask, class OfCard> Start AskStart(const Ask& ask, const OfCard& ofCard) {
    for (bool again = false;; again = true) { const auto [code, others] = ask(); if (!ofCard(code) || !others || again) return { code, others && ofCard(code) }; }
}
// a self-test's report; one that was cut short (a crash, the time limit) is no report: nothing passed
inline Methods MethodsOf(const std::string& report)
{
    Methods m; JValue v; std::string err;
    if (!JsonParse(report, v, err) || v.type != JValue::Object) return m;
    for (const auto& [key, said] : v.o) if (key.rfind(kMethodField, 0) == 0 && said.type == JValue::String) m[key.substr(std::string(kMethodField).size())] = said.s;
    return m;
}
// A name in the catalogue's `methods`: "<part>/<method>", or "<part>/<method>=<runtime>": the files are in use only while the method itself says that it runs on that one (the
// first words of its own name for it; a method that took another one says the other's). "core" is the part of the methods that open a maker's file inside the core
inline std::string MethodOf(const std::string& name) { return name.substr(0, name.find('=')); }
inline bool RunsOn(const std::string& name, std::string_view says) {
    const size_t at = name.find('='); const std::string_view on = at == name.npos ? std::string_view() : std::string_view(name).substr(at + 1);
    return says.size() >= on.size() && std::equal(on.begin(), on.end(), says.begin(), [](char a, char b) { return std::tolower(uint8_t(a)) == std::tolower(uint8_t(b)); });
}
// the one yardstick of what a newer version may not do, for the self-test (Judge) and for a player's note (operations.h TakeNotes): it ran with the files before and does not with these
inline bool TakenAway(bool ran, bool runs) { return ran && !runs; }
// of these names alone: what is said of another method is not about the files in question, and neither is a pass on another runtime. A whole report of a core that does not have one of them
// says so; a trial that was cut short still says nothing
inline Methods Only(const Methods& m, const std::set<std::string>& names) {
    Methods r;
    if (!m.empty()) for (const std::string& n : names) {
        const auto i = m.find(MethodOf(n)); const std::string on = i == m.end() ? "" : i->second.substr((std::min)(i->second.size(), i->second.find("; ") + 2));
        r[n] = i == m.end() ? std::string(kNone) + "; this core does not have it" : Passes(i->second) && !RunsOn(n, on) ? std::string(kNone) + "; it ran on " + on : i->second;
    }
    return r;
}
// what the trials say of new files, the worst last: no method of theirs could be tried, before or after (not for this card, no test of it); they run; no
// answer, the new trial or the installed files' own was cut short or lost the graphics device and nothing shows that they run; a method that ran with the installed files does not run
// any more. Each method stands for itself, whatever the others say, and one that did not pass here before does not count
enum class Said { Untried, Runs, Silent, Lost };
struct Word { Said said = Said::Untried; std::string why; std::map<std::string, Methods> words = {}; std::string card = {}; };   // why, card: of Lost, and where; words: by card, what passed with the new files or was refused there
inline Word Judge(const Methods& before, const Methods& after, const std::string& card = "")
{
    Word w; w.card = card; std::set<std::string> ran; bool open = false;   // open: a device went away under a method that counts, and nothing shows that it runs
    for (const auto& [method, said] : after) { if (Passes(said)) ran.insert(method); if (Passes(said) || Refuses(said)) w.words[card][method] = said; }
    for (const auto& [method, said] : before) {
        const auto now = after.find(method); const bool lost = now != after.end() && Unsaid(now->second);
        if (Unsaid(said) ? !ran.count(method) : lost && Passes(said)) { open = true; continue; }
        if (TakenAway(Passes(said), now != after.end() && Passes(now->second))) w.why += (w.why.empty() ? "" : "; ") + method + " no longer works (" + (now == after.end() ? "its trial did not end" : now->second) + ")";
    }
    w.said = !w.why.empty() ? Said::Lost : open ? Said::Silent : !ran.empty() ? Said::Runs : after.empty() || before.empty() ? Said::Silent : Said::Untried;   // a whole report names every method, also one that is not for this card
    return w;
}
inline Word Worst(Word a, Word b) { if (b.said > a.said) std::swap(a, b); for (auto& [card, m] : b.words) a.words[card].merge(m); return a; }
// The one rule of who stays. PushMPC's own release (Counts, asked by ReleaseTrial): "" = passed, nullopt = not counted, it goes in all the same (it was tested by us, and what is refused
// would also lack its repairs), else why it goes back. A maker's version (newest.h) goes in when nothing speaks against it (Stays), and has passed only when it Runs
inline std::optional<std::string> Counts(const Word& w) { return w.said == Said::Silent ? std::nullopt : std::optional(w.why); }
inline bool Stays(const Word& w) { return w.said < Said::Silent; }
// The trials around an exchange of files: what the methods that run on them (served: their names in the catalogue, by the engine's part) do before, and what they do after.
// Run: the self-test of these methods alone on one card, in a process of its own; a report that was cut short is empty, and is asked for again, as one is that said nothing of a method.
// They run on the card a video plays on, the first of Cards, and on every other one where one of them ran before: a card that never ran them has no say
using Cards = std::vector<std::string>;
inline bool Ran(const Methods& m) { return std::any_of(m.begin(), m.end(), [](const auto& kv) { return Passes(kv.second); }); }
struct Trials {
    using Served = std::map<std::string, std::set<std::string>>;
    using Run = std::function<Methods(const std::string& card, const std::string& part, const std::set<std::string>& methods)>;
    Trials() : Trials(Cards{ "" }) {}
    explicit Trials(Cards on) : cards(std::move(on)) {}
    Cards cards;
    void Before(const Served& served, const Run& run) { for (const std::string& card : cards) for (const auto& [part, names] : served) if (Methods& m = had_[{ card, names }]; m.empty() || std::any_of(m.begin(), m.end(), [](const auto& kv) { return Unsaid(kv.second); })) m = run(card, part, Of(names)); }
    Word After(const Served& served, const Run& run) {
        Word w; decltype(had_) now;
        for (const std::string& card : cards) for (const auto& [part, names] : served) if (w.said != Said::Lost) {
            const Methods had = Only(had_[{ card, names }], names); if (card != cards.front() && !Ran(had)) continue;
            Methods& m = now[{ card, names }]; m = run(card, part, Of(names)); w = Worst(std::move(w), Judge(had, Only(m, names), card));
        }
        if (Stays(w)) had_ = std::move(now);   // what they do now is what the next files are held to; else the old files come back, and with them what they could do
        return w;
    }
private:
    static std::set<std::string> Of(const std::set<std::string>& names) { std::set<std::string> r; for (const std::string& n : names) r.insert(MethodOf(n)); return r; }
    std::map<std::pair<std::string, std::set<std::string>>, Methods> had_;   // by card and names
};
// The same around an exchange of PushMPC's own files, on the same cards, for one unit and the methods it answers for (names; none = all of the unit's): only what ran before is asked for again, so a unit
// whose methods are not for this card costs one start. What loses the graphics device is asked once more: a driver may have been busy. Lost again with the new files = it does not run
// here; with the files that were here = nothing is said against the new ones. Refused twice beside other programs (Beside): they go back too, but that is no verdict (Later)
class ReleaseTrial {
public:
    using Ask = std::function<Methods(const std::string& card, const std::set<std::string>& names)>;
    explicit ReleaseTrial(Cards cards = { "" }) : cards_(std::move(cards)) {}
    void Before(const std::set<std::string>& names, const Ask& ask) { for (const std::string& card : cards_) had_[card] = Twice(card, names, ask); }
    std::optional<std::string> After(const Ask& ask) {
        std::optional<std::string> all = "";
        for (const std::string& card : cards_) if (const Methods& had = had_[card]; card == cards_.front() || Ran(had)) {
            const auto one = On(card, had, ask); if (one && !one->empty()) return busy_ = false, one;
            if (!one) all.reset();
        }
        return busy_ ? std::optional<std::string>(kSayBusy) : all;
    }
    bool Later() const { return busy_; }
private:
    std::optional<std::string> On(const std::string& card, const Methods& had, const Ask& ask) {
        std::set<std::string> ran; for (const auto& [method, said] : had) if (Passes(said)) ran.insert(method);
        if (ran.empty()) return Counts(Judge(had, had));
        Methods now = Twice(card, ran, ask);
        for (auto& [method, said] : now) if (InUse(said)) busy_ = true; else if (Unsaid(said)) said = std::string(kRefused) + "; " + components::kSayDeviceLost;
        return Counts(Judge(had, now));
    }
    static Methods Twice(const std::string& card, const std::set<std::string>& names, const Ask& ask) {
        Methods m = ask(card, names); std::set<std::string> lost;
        for (const auto& [method, said] : m) if (Unsaid(said)) lost.insert(method);
        if (!lost.empty()) for (auto& [method, said] : ask(card, lost)) m[method] = std::move(said);
        return m;
    }
    Cards cards_; std::map<std::string, Methods> had_; bool busy_ = false;
};
}  // namespace pm::update

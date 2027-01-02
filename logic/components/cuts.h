// logic/components/cuts.h: on how many evenings a clock ended the self-test of one version of a part, PushMPC's own and the makers' alike. The one owner of that number: it stands in the
// install record (taken.h Newest::cut) by part and version, so nothing that rewrites, drops or fetches a waiting update again loses it. The update loop asks and writes it at the moment of the
// cut (update.h Checks), the trial of a maker's version (newest.h) and the self-test of methods nobody asked about (the updater's measure.cpp) the same way. What follows from it: update/trial.h.
//   An evening   one date of the PC's own, or what follows the last cut within kApartH hours, midnight or not; a day after its first cut it is over in any case. Many tries in it count once: a
//                full PC stays full for a while. A clock that was set back counts nothing and starts the evening anew
// What follows from it for one that goes in all the same, untested, stands beside it (Newest::untested), until that version has passed: what says how the updates are (the updater's SetStatus) adds it
#pragma once
#include "../../engine/include/pushmpc/pm_names.h"   // kSayCardLater
#include "taken.h"
#include "../update/trial.h"   // Clears
#include <ctime>

namespace pm { namespace components {
struct When { int64_t at = 0; std::string day; };   // seconds, and the date the PC shows
inline When Now() {
    const std::time_t t = std::time(nullptr); std::tm here{};
#ifdef _WIN32
    localtime_s(&here, &t);
#else
    localtime_r(&t, &here);
#endif
    char day[16] = {}; std::strftime(day, sizeof day, "%Y-%m-%d", &here); return { int64_t(t), day };
}
inline bool SameEvening(const Cut& c, const When& now) {
    constexpr int64_t kHour = 3600, kApartH = 6, kDayH = 24;
    return now.at < c.last || now.day == c.day || (now.at - c.last < kApartH * kHour && now.at - c.from < kDayH * kHour);
}
// evenings before the present one: what gives a test more time (trial.h Seconds)
inline int CutsBefore(const Newest& n, const std::string& id, const std::string& version, const When& now) {
    const auto c = n.cut.find(id); if (c == n.cut.end() || c->second.version != version) return 0;
    return (std::max)(0, c->second.evenings - int(SameEvening(c->second, now)));
}
inline bool CutTonight(const Newest& n, const std::string& id, const std::string& version, const When& now) { const auto c = n.cut.find(id); return c != n.cut.end() && c->second.version == version && SameEvening(c->second, now); }
// it happened now; the evenings with this one
inline int NoteCut(Newest& n, const std::string& id, const std::string& version, const When& now) {
    Cut& c = n.cut[id];
    if (c.version != version || c.evenings < 1) c = { version, 1, now.at, now.at, now.day };
    else if (now.at < c.last) c.from = c.last = now.at, c.day = now.day;
    else if (SameEvening(c, now)) c.last = now.at;
    else c = { version, c.evenings + 1, now.at, now.at, now.day };
    return c.evenings;
}
// the same on the record; the caller holds the store's lock
inline int NoteCut(const fs::path& root, const std::string& id, const std::string& version, const When& now) { State s = Load(root); Newest n = NewestOf(s); const int evenings = NoteCut(n, id, version, now); Put(s, n); Save(root, s); return evenings; }
// the test of this version ran to its end; what stands against another one stays
inline bool ForgetCut(Newest& n, const std::string& id, const std::string& version) { const auto c = n.cut.find(id); if (c == n.cut.end() || c->second.version != version) return false; n.cut.erase(c); return true; }
inline void ForgetCuts(const fs::path& root, const std::vector<std::pair<std::string, std::string>>& parts) { State s = Load(root); Newest n = NewestOf(s); bool gone = false; for (const auto& [id, version] : parts) gone = ForgetCut(n, id, version) || gone; if (gone) { Put(s, n); Save(root, s); } }
inline void NoteUntested(const fs::path& root, const std::string& id, const Untested& u) { State s = Load(root); Newest n = NewestOf(s); n.untested[id] = u; Put(s, n); Save(root, s); }
// that version passed; tried: its methods too, or it has none (update/trial.h Clears)
inline void ForgetUntested(const fs::path& root, const std::string& id, const std::string& version, bool tried) { State s = Load(root); Newest n = NewestOf(s); const auto u = n.untested.find(id); if (u == n.untested.end() || u->second.version != version || !update::Clears(u->second.why, tried)) return; n.untested.erase(u); Put(s, n); Save(root, s); }
// of what is installed now (version of an id): a sentence for each
template <class Version> std::string SayUntested(const Newest& n, const Version& installed) {
    std::string all; bool after = false;
    for (const auto& [id, u] : n.untested) if (installed(id) == u.version) { if (u.why == update::kAfter) after = true; else all += " The " + id + " " + u.version + " went in without a passed self-test: " + u.why + "."; }
    return all + (after ? std::string(" ") + names::kSayCardLaterA : "");
}
} }  // namespace pm::components

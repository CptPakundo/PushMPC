// logic/components/tested.h: what the engine's self-test says of each method on this PC, and who is to be asked. The self-test's word (logic/update/trial.h) goes
// where every reader of a refusal looks: the record of the engine's part that brings the method (installed.h Refusal), for these files, core, driver and card. So the
// core's list, its graph, Auto and the app leave such a method out, for every player. Pure. Contract: tests/contract/tested.cpp
//   Untested   the methods nobody has asked about with the files that lie here now: of an engine part whose own files are new all it brings, else those whose maker's
//              files are. The host asks (app/updater/src/measure.cpp) and keeps count of it by the keys
//   Laid       the files of the makers' parts that lie here, by the record: another answer after a run = it put files in. What is said of them (a pass, a refusal, a trial) is none
//   TakeWords  its words into the records: "refused" is a refusal, "pass" takes the test's own one on that card back; any other word says nothing. What a player found stays
#pragma once
#include "operations.h"

namespace pm { namespace components {
struct Asking { std::string part; std::set<std::string> methods; std::vector<std::string> keys; };   // methods: "<part>/<method>"; none = all the part brings. keys: one per file set asked about
inline std::string TestedKey(const std::string& name, const std::string& files) { constexpr size_t kEnough = 16; return "self-test " + name + " " + files.substr(0, kEnough); }

inline std::vector<Asking> Untested(const State& s, const std::function<bool(const std::string& key)>& known, std::span<const Item> cat = kCatalogue) {
    std::vector<Asking> all;
    const auto files = [&](const std::string& id) { const Record* r = Find(s, id); return r && r->status == Status::Installed && !r->moving && !r->files.empty() ? FilesId(*r) : std::string(); };
    std::map<std::string, std::vector<std::string>> on;   // a method, and the files it lives on: its makers'
    for (const Item& it : cat) if (const std::string f = files(it.id); !f.empty()) for (const auto& [part, names] : Served({ it.id }, cat)) for (const std::string& n : names) on[update::MethodOf(n)].push_back(f);
    std::set<std::string> parts; for (const auto& [method, f] : on) parts.insert(method.substr(0, method.find('/')));
    const auto brings = [](const std::string& part) { return std::any_of(std::begin(kRows), std::end(kRows), [&](const Row& r) { return part == r.id && r.check == Check::PartMethods; }); };   // a part of the engine with methods of its own: some run on no maker's file of the list
    for (const Row& r : kRows) if (brings(r.id)) parts.insert(r.id);
    for (const std::string& part : parts) {
        const std::string own = files(part); if (own.empty()) continue;
        Asking a{ part, {}, {} }; const bool whole = brings(part) && !known(TestedKey(part, own));
        if (whole) a.keys.push_back(TestedKey(part, own));
        for (auto& [method, f] : on) if (method.starts_with(part + "/")) {
            std::sort(f.begin(), f.end()); Sha256 h; h.Update(own.data(), own.size()); for (const std::string& x : f) h.Update(x.data(), x.size());
            if (const std::string key = TestedKey(method, h.HexUpper()); whole || !known(key)) { a.keys.push_back(key); if (!whole) a.methods.insert(method); }
        }
        if (!a.keys.empty()) all.push_back(std::move(a));
    }
    return all;
}
inline std::map<std::string, std::string> Laid(const State& s, std::span<const Item> cat = kCatalogue) {   // PushMPC's own units have manifests, which tell it of those (updater.cpp)
    std::map<std::string, std::string> r; for (const auto& [id, x] : s) if (!x.files.empty() && std::none_of(cat.begin(), cat.end(), [&, &id = id](const Item& it) { return id == it.id && Unit(it); })) r[id] = FilesId(x);
    return r;
}
inline void TakeWords(State& s, const On& on, const update::Methods& words, const std::string& date) {
    for (const auto& [name, said] : words) {
        const size_t cut = name.find('/'); const auto r = s.find(name.substr(0, cut)); const bool no = update::Refuses(said);
        if (cut == name.npos || r == s.end() || r->second.files.empty() || (!no && !update::Passes(said))) continue;
        const std::string method = update::MethodOf(name.substr(cut + 1)); const size_t why = said.find("; ");
        std::erase_if(r->second.refused, [&](const Refusal& y) { return y.judged() && y.method == method && Fits(y.card, on.card); });
        if (no) r->second.refused.push_back({ FilesId(r->second), r->second.version, on.core, on.driver, date, why == said.npos ? "it did not pass its self-test" : said.substr(why + 2), "", method, {}, on.card });
    }
}
} }  // namespace pm::components

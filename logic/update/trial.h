// logic/update/trial.h: what the engine's self-test says of each method of a part, and what an update may not take away. Pure.
//   One of three words per method: kPass (it opened and its picture is whole), kRefused (its files are there and it does not start, or makes no
//   picture), kNone (no files here, or not for this card). The self-test writes "<word>; <its reason>" (engine/src/part_selftest.cpp).
#pragma once
#include "../json.h"
#include <map>
#include <string>

namespace pm::update {
inline constexpr const char *kPass = "pass", *kRefused = "refused", *kNone = "none", *kMethodField = "methods.";
using Methods = std::map<std::string, std::string>;   // "<part>/<method>" -> "<word>; <reason>"

inline bool Passes(const std::string& said) { return said.rfind(kPass, 0) == 0; }
// a self-test's report; one that was cut short (a crash, the time limit) is no report: nothing passed
inline Methods MethodsOf(const std::string& report)
{
    Methods m; JValue v; std::string err;
    if (!JsonParse(report, v, err) || v.type != JValue::Object) return m;
    for (const auto& [key, said] : v.o) if (key.rfind(kMethodField, 0) == 0 && said.type == JValue::String) m[key.substr(std::string(kMethodField).size())] = said.s;
    return m;
}
// the methods that passed with the installed files and do not with the new ones, with the new reason; "" = none. Each stands for itself, whatever
// the others say; one that did not pass here before does not count, and so a trial that ran out of time counts only if the installed files passed in it
inline std::string Lost(const Methods& before, const Methods& after)
{
    std::string lost;
    for (const auto& [method, said] : before) {
        if (!Passes(said)) continue;
        const auto now = after.find(method);
        if (now == after.end() || !Passes(now->second)) lost += (lost.empty() ? "" : "; ") + method + " no longer works (" + (now == after.end() ? "its trial did not end" : now->second) + ")";
    }
    return lost;
}
}  // namespace pm::update

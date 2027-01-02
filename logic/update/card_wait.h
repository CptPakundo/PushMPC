// logic/update/card_wait.h: what waits for a free graphics card. A self-test that uses the card begins by itself only while no other program uses it and no film plays (platform/os/load_look.h
// FreeCard), and ends when somebody begins to. Until then nothing of it is in use: the files that were here go on. That it waits is one value (the updater's kCardWaits, in the registry below its key):
//   begins   a test could not begin, or had to stand aside. The same value while another one comes: what waits is the newest, since when is the first
//   goes on  over a restart: at the end of a player, at a logon, or when Windows says that the PC is idle (task.cpp), never by a process that sits and looks
//   ends     with a run that found nothing left to try, or with the uninstall, which takes the key and the task
// After kLongDays the app says so and offers to try it now: that is a person's word, and only then a test runs beside others (trial.h Beside). Pure; contract: tests/contract/update.cpp
#pragma once
#include "../json.h"
#include <cstdint>
#include <string>

namespace pm::update {
inline constexpr const char *kWaitsUpdate = "update", *kWaitsParts = "parts", *kWaitsMethods = "methods";   // what: an update of PushMPC's own, makers' newer parts, the test of parts that are in use already
struct CardWait {
    std::string what; int64_t since = 0, last = 0; bool asked = false;   // since, last: seconds, the first time it could not begin and the newest, which is always another one (so a run sees whether anything had to wait again); asked: a person wants it, so it goes on with automatic updates off too
    static constexpr int kLongDays = 7;
    explicit operator bool() const { return !what.empty(); }
    bool Long(int64_t now) const { constexpr int64_t kDay = 24 * 3600; return !what.empty() && now - since >= kLongDays * kDay; }
    void Note(const std::string& which, bool person, int64_t now) { if (what.empty() || since > now) since = now; what = which; last = now > last ? now : last + 1; asked = asked || person; }
};
inline std::string WaitText(const CardWait& w) { return !w ? "" : "{\"what\": \"" + JsonEscape(w.what) + "\", \"since\": " + std::to_string(w.since) + ", \"last\": " + std::to_string(w.last) + ", \"asked\": " + (w.asked ? "true" : "false") + "}"; }
inline CardWait WaitFrom(const std::string& text) {
    CardWait w; JValue v; std::string err; if (!JsonParse(text, v, err) || v.type != JValue::Object) return w;
    const auto whole = [&](const char* key) { const JValue* x = v.get(key); return x && x->type == JValue::Number ? int64_t(x->n) : int64_t(0); };
    w.what = v.str("what"); w.since = whole("since"); w.last = whole("last"); w.asked = v.boolean("asked");
    return w;
}
}  // namespace pm::update

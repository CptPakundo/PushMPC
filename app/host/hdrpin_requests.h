// The HDR calibration requests of the bridge (bridge.h): the page's model (app/ui/hdrpin.js documents it) and its changes.
// The rule, the pick and the store are logic/hdr/profile_pin.h; the mode is the setting HdrPin, written through
// settings.write. Pins = the PC: { Screens(); os (PinOs); Load(st); Update(fn); GiveBack(all) } (pins_win.h; a made-up PC in
// the contract). Reading and picking never write to the OS: a player does that at its start; only giveBack does.
// Mode Off asks the OS nothing about colour: no profile is listed and no default is read.
#pragma once
#include <algorithm>
#include <cmath>
#include <tuple>
#include "../../logic/hdr/profile_pin.h"
#include "settings_requests.h"

namespace pm { namespace app {

inline constexpr const char* kPinModes[] = { "off", "player", "everywhere" };   // the page's words; order = hdr::PinMode = the words of the setting

// the screens the page shows, in the order the OS lists them
template <class Pins> std::vector<display::Display> PinScreens(const Pins& pc, const hdr::PinStore& st)
{
    std::vector<std::vector<display::ScreenId>> same;
    for (const auto& p : st.pairings) same.push_back(p.aliases);
    return display::Resolve(pc.Screens(), same);
}
// identical screens are numbered from left to right
inline std::string PinScreenName(const std::vector<display::Display>& all, size_t i)
{
    const auto& me = all[i];
    std::string name = me.f.edid.name.empty() ? "Screen" : me.f.edid.name;
    int n = 1, same = 0;
    for (size_t j = 0; j < all.size(); ++j) {
        const auto &o = all[j].f.edid, &m = me.f.edid;
        if (j == i || o.name != m.name) continue;
        ++same;
        const auto at = [](const display::Display& d, size_t k) { return std::tuple(d.f.desktop.left, d.f.desktop.top, k); };
        n += at(all[j], j) < at(me, i);
    }
    return same ? name + " " + std::to_string(n) : name;
}

struct GaveBack { const char* state = "idle"; std::vector<std::string> failed; };
template <class Store, class Pins> Reply PinModel(const char* error = nullptr, const GaveBack& gave = {})
{
    using namespace hdr;
    const int mode = std::clamp(Store::Load().hdrPin, 0, int(std::size(kPinModes)) - 1);
    const Pins pc;
    PinStore st;
    const bool read = Pins::Load(st);
    const auto screens = PinScreens(pc, st);
    const auto profiles = mode ? pc.os.profiles() : std::vector<Profile>();
    const auto list = [](const auto& v, auto one) { std::string o; for (const auto& x : v) o += (o.empty() ? "" : ",") + one(x); return "[" + o + "]"; };
    const std::string offer = list(profiles, [](const Profile& p) { return "{\"name\":" + Text(p.name) + ",\"peakNits\":" + std::to_string(std::lround(p.lum.peakNits)) + "}"; });
    std::string rows;
    for (size_t i = 0; i < screens.size(); ++i) {
        const auto& d = screens[i];
        const char* blocked = PinBlocked(d);
        const PinOs::Now now = mode && !blocked ? pc.os.now(i) : PinOs::Now{};
        const PinDecision rule = DecidePin(PinMode(mode), PinEvent::MidPlay, st.pairings, profiles, ToLiveScreen(d, now, st.records));
        const Pairing* pick = blocked ? nullptr : FindPairing(st.pairings, d.f.edid, d.f.attachment);
        const Profile* known = pick ? FindProfile(profiles, pick->profile) : nullptr;   // the list's spelling
        rows += std::string(rows.empty() ? "" : ",") + "{\"id\":" + Text(d.f.attachment) + ",\"name\":" + Text(PinScreenName(screens, i))
              + ",\"edidMaxNits\":" + std::to_string(std::lround(d.f.edidPeak)) + ",\"profiles\":" + (blocked ? "[]" : offer)
              + ",\"chosen\":" + Text(known ? known->name : pick ? pick->profile : "")
              + ",\"decision\":\"" + (rule.act == PinAct::AskKeepMine ? "askKeepMine" : rule.inPlace ? "pinned" : "none")
              + "\",\"windowsProfile\":" + Text(now.osDefault) + ",\"blocked\":" + (blocked ? Text(blocked) : "null") + "}";
    }
    const bool saved = std::any_of(st.records.begin(), st.records.end(), [](const PinRecord& r) { return r.snapshotTaken; });   // an earlier Windows profile to give back
    if (!error && !read) error = "reset";   // damaged: the next change starts a new store and keeps the old one beside it
    return { std::string("{\"mode\":\"") + kPinModes[mode] + "\",\"screens\":[" + rows + "],\"giveBack\":{\"saved\":" + (saved ? "true" : "false") + ",\"state\":\"" + gave.state
           + "\",\"failedScreens\":" + list(gave.failed, [](const std::string& s) { return Text(s); }) + "},\"error\":" + (error ? Text(error) : "null") + "}" };
}

template <class Store, class Pins> Reply HdrPinRead(const JValue&) { return PinModel<Store, Pins>(); }

// args: ONE of {"mode"} | {"screen","profile"} | {"screen","keep"} | {"screen","switchBack"} | {"giveBack"} -> the new model
template <class Store, class Pins> Reply HdrPinChange(const JValue& args)
{
    using namespace hdr;
    const auto text = [&](const char* k) { const JValue* v = args.get(k); return v && v->type == JValue::String ? &v->s : nullptr; };
    const auto yes = [&](const char* k) { const JValue* v = args.get(k); return v && v->type == JValue::Bool && v->b; };
    const auto setMode = [](hdr::PinMode m) {
        const auto row = std::find_if(std::begin(settings::kTable), std::end(settings::kTable), [](const Desc& d) { return std::string_view(d.field) == "hdrPin"; });
        const auto str = [](const char* s) { JValue v; v.type = JValue::String; v.s = s; return v; };
        JValue a;
        a.type = JValue::Object; a.o = { { "key", str(row->key) }, { "value", str(row->words[int(m)].word) } };
        return SettingsWrite<Store>(a).error == nullptr;
    };
    if (const std::string* mode = text("mode")) {
        for (int m = 0; m < int(std::size(kPinModes)); ++m) if (*mode == kPinModes[m]) return PinModel<Store, Pins>(setMode(PinMode(m)) ? nullptr : "busy");
        return { {}, kBadValue };
    }
    if (yes("giveBack")) {
        if (!setMode(PinMode::Off)) return PinModel<Store, Pins>("busy");   // Off first: no player pins again meanwhile
        bool all = true;
        const PinSave r = Pins::GiveBack(all);
        GaveBack gave;
        PinStore left;
        if (r == PinSave::Ok || r == PinSave::Unchanged) gave.state = all ? "done" : "partial";
        if (!all && Pins::Load(left)) for (const auto& x : left.records) if (x.snapshotTaken) gave.failed.push_back(x.instance);
        return PinModel<Store, Pins>(PinSaveNote(r), gave);
    }
    const std::string *screen = text("screen"), *profile = text("profile");
    const bool keep = yes("keep"), back = yes("switchBack");
    if (!screen || screen->empty() || (profile != nullptr) + keep + back != 1) return { {}, kBadArgs };
    if (!Store::Load().hdrPin) return { {}, kBadValue };   // Off: the page offers no pick
    bool taken = false;
    const PinSave r = Pins::Update([&](PinStore& st) {
        const Pins pc;   // inside the lock: a screen may have gone while it waited
        const auto screens = PinScreens(pc, st);
        const auto profiles = pc.os.profiles();
        for (size_t i = 0; i < screens.size(); ++i) {
            const auto& d = screens[i];
            if (!SameText(d.f.attachment, *screen) || PinBlocked(d)) continue;
            const PinOs::Now now = pc.os.now(i);
            const Pairing* had = FindPairing(st.pairings, d.f.edid, d.f.attachment);
            const std::string want = profile ? *profile : keep ? now.osDefault : had ? had->profile : "";
            const Profile* p = FindProfile(profiles, want);
            if (!p && !want.empty() && !keep) return false;   // not installed; a kept default that is no HDR calibration = None
            return taken = PickOnScreen(st, d, now, p ? p->name : "", pc.os.clock());
        }
        return false;
    });
    if (!taken && !PinSaveNote(r)) return { {}, kBadValue };
    return PinModel<Store, Pins>(PinSaveNote(r));
}

} }  // namespace pm::app

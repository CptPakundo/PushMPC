// logic_test module "hdr_pin": the HDR calibration profile pin rule (logic/hdr/profile_pin.h) as one table, plus the
// profile luminance parser on a profile built here. Neutral fixtures only (no real makers, names or file names).
#include "logic_test.h"
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <algorithm>
#include <iterator>
#include <map>
#include <sstream>
#include <string>
#include <vector>
#include "../../logic/hdr/profile_pin.h"
#include "../pin_seed.h"
#include "../../platform/store/own_root.h"

using namespace pm::hdr;
using pm::RegTexts; using pm::VrrRow; namespace vrr = pm::vrr;
namespace display = pm::display;

namespace {
// a minimal ICC buffer: header ("acsp" at 36), tag table, an MHC2 tag and a lumi tag (big endian, s15Fixed16)
std::vector<uint8_t> Icc(double minNits, double peakNits, double lumi, bool corruptOffset = false)
{
    std::vector<uint8_t> b(132 + 24 + 36 + 20, 0);
    auto put = [&](size_t o, uint32_t v) { b[o] = uint8_t(v >> 24); b[o + 1] = uint8_t(v >> 16); b[o + 2] = uint8_t(v >> 8); b[o + 3] = uint8_t(v); };
    auto fx = [](double v) { return uint32_t(int32_t(v * 65536.0 + 0.5)); };
    std::memcpy(&b[36], "acsp", 4);
    put(128, 2);
    const size_t mhc2 = 156, lum = 192;
    std::memcpy(&b[132], "MHC2", 4); put(136, corruptOffset ? 100000 : uint32_t(mhc2)); put(140, 36);
    std::memcpy(&b[144], "lumi", 4); put(148, uint32_t(lum)); put(152, 20);
    std::memcpy(&b[mhc2], "MHC2", 4); put(mhc2 + 8, 2); put(mhc2 + 12, fx(minNits)); put(mhc2 + 16, fx(peakNits));
    std::memcpy(&b[lum], "XYZ ", 4); put(lum + 12, fx(lumi));
    return b;
}
}  // namespace

LOGIC_MODULE(hdr_pin)
{
    // ---- parser: known answer, bounds, not-a-profile ----
    { auto b = Icc(0.0125, 1234.5, 1230); const ProfileLum l = ParseProfileLum(b.data(), b.size());
      CHECK(l.mhc2); CHECK(l.peakNits > 1234.499 && l.peakNits < 1234.501); CHECK(l.minNits > 0.0124 && l.minNits < 0.0126); CHECK(l.lumiNits > 1229.99 && l.lumiNits < 1230.01); }
    { auto b = Icc(0.01, 1000, 1000, true); CHECK(!ParseProfileLum(b.data(), b.size()).mhc2); }
    { auto b = Icc(0.01, 1000, 1000); b[36] = 'x'; CHECK(!ParseProfileLum(b.data(), b.size()).mhc2); CHECK(!ParseProfileLum(nullptr, 0).mhc2); }

    // ---- identity from an EDID base block: maker "ABC" = 1,2,3 packed; product 0x1234; serial 4242; name + serial text ----
    { std::vector<uint8_t> e(128, 0);
      for (int i = 1; i < 7; ++i) e[i] = 0xff;
      e[8] = (1 << 2) | (2 >> 3); e[9] = uint8_t((2 << 5) | 3); e[10] = 0x34; e[11] = 0x12; e[12] = 0x92; e[13] = 0x10;
      auto desc = [&](int d, uint8_t tag, const char* t) { e[d + 3] = tag; size_t i = 0; for (; t[i]; ++i) e[d + 5 + i] = uint8_t(t[i]); if (i < 13) e[d + 5 + i] = 0x0A; };
      desc(72, 0xFC, "Screen X"); desc(90, 0xFF, "SN-77");
      unsigned sum = 0; for (int i = 0; i < 127; ++i) sum += e[i]; e[127] = uint8_t(256 - (sum & 0xff));
      const EdidCaps c = ParseEdid(e.data(), e.size()); const ScreenId& id = c.id;
      CHECK(c.valid); CHECK_EQ(c.hash, Fnv1a64(e.data(), e.size()));   // the watcher's record hash: still the whole buffer
      CHECK_EQ(id.maker, std::string("ABC")); CHECK_EQ(id.product, 0x1234); CHECK_EQ(id.serial, 4242u);
      CHECK_EQ(id.name, std::string("Screen X")); CHECK_EQ(id.serialText, std::string("SN-77")); CHECK(ParseEdid(e.data(), 100).id.maker.empty()); e[127] ^= 1; CHECK(ParseEdid(e.data(), e.size()).id.maker.empty()); }

    // ---- identity: monitor (serial string), TV with two product codes and a fixed dummy binary serial ----
    const ScreenId mon{ "AAA", "Monitor A", "SN-0001", 0, 0x1111 };
    const ScreenId tv1{ "BBB", "TV B", "", 4242, 0x2222 }, tv2{ "BBB", "TV B", "", 4242, 0x2223 };
    const ScreenId other{ "BBB", "TV B", "", 4243, 0x2222 }, noName{ "CCC", "", "", 0, 0x3333 };
    CHECK(SameScreen(tv1, tv2));                         // product code is loose
    CHECK(!SameScreen(tv1, other));                      // serial differs
    CHECK(!SameScreen(mon, tv1));
    CHECK(SameScreen(ScreenId{ "AAA", "monitor a", "SN-0001", 7, 0x9999 }, mon));   // name case, string serial wins
    CHECK(!SameScreen(noName, ScreenId{ "CCC", "", "", 0, 0x3334 }));               // no name: product code decides

    const std::vector<Profile> profiles = {
        { "mon-cal.icc", { true, 1000, 0.01, 1000 }, 100 },
        { "tv-cal.icc", { true, 1400, 0.005, 1390 }, 100 },
        { "tv-bright.icc", { true, 10000, 0.005, 10000 }, 100 },
        { "fresh-cal.icc", { true, 1500, 0.01, 1500 }, 500 },     // made after the picks (confirmedAt 200)
        { "old-unpaired.icc", { true, 800, 0.01, 800 }, 50 },
        { "sdr-only.icc", { false, 0, 0, 0 }, 100 },
    };
    const std::vector<Pairing> pairs = { { { mon }, "mon-cal.icc", 200 }, { { tv1 }, "TV-CAL.icc", 200 } };
    const std::vector<Pairing> brightTv = { { { tv1 }, "tv-bright.icc", 200 } };
    auto live = [](ScreenId id, std::string def, std::string inst = "i1") { LiveScreen s; s.id = id; s.osDefault = def; s.rec.instance = inst; return s; };

    struct Row { const char* what; PinMode mode; PinEvent ev; const std::vector<Pairing>* pairs; LiveScreen s;
                 PinAct act; bool snap; const char* profile; NumbersFrom from; double peak; int backs = 0; };
    LiveScreen tvTaken = live(tv2, "", "i2"); tvTaken.rec.snapshotTaken = true;
    LiveScreen cloneS = live(mon, "tv-cal.icc"); cloneS.clone = true;
    LiveScreen noApi = live(mon, "tv-cal.icc"); noApi.api = false;
    LiveScreen sysScope = live(mon, "tv-cal.icc"); sysScope.userScope = false;
    LiveScreen fought = live(mon, "old-unpaired.icc"); fought.rec.lastWritten = "mon-cal.icc"; fought.rec.lastWrittenAt = 300; fought.rec.changeBacks = 2;
    LiveScreen repaired = fought; repaired.rec.lastWrittenAt = 100; repaired.rec.changeBacks = 5;   // the pick (200) is newer
    const Row rows[] = {
        { "monitor already right", PinMode::Everywhere, PinEvent::PlayerStart, &pairs, live(mon, "MON-CAL.icc"), PinAct::None, false, "", NumbersFrom::Pin, 1000 },
        { "monitor list holds the TV's profile as default: write the pin", PinMode::Everywhere, PinEvent::PlayerStart, &pairs, live(mon, "tv-cal.icc"), PinAct::Write, true, "mon-cal.icc", NumbersFrom::Pin, 1000 },
        { "TV identity 1, empty live list: snapshot then write", PinMode::Everywhere, PinEvent::ScreenAppears, &pairs, live(tv1, ""), PinAct::Write, true, "tv-cal.icc", NumbersFrom::Pin, 1400 },
        { "TV identity 2 (other product code, new instance)", PinMode::Everywhere, PinEvent::ScreenAppears, &pairs, live(tv2, "", "i2"), PinAct::Write, true, "tv-cal.icc", NumbersFrom::Pin, 1400 },
        { "instance already snapshotted: no second record", PinMode::Everywhere, PinEvent::ScreenAppears, &pairs, tvTaken, PinAct::Write, false, "tv-cal.icc", NumbersFrom::Pin, 1400 },
        { "10,000-nit profile used as stored", PinMode::Everywhere, PinEvent::PlayerStart, &brightTv, live(tv2, ""), PinAct::Write, true, "tv-bright.icc", NumbersFrom::Pin, 10000 },
        { "no confirmed pick: nothing", PinMode::Everywhere, PinEvent::PlayerStart, &pairs, live(other, "tv-cal.icc"), PinAct::None, false, "", NumbersFrom::Os, 0 },
        { "newer calibration in no pairing: ask, follow the OS", PinMode::Everywhere, PinEvent::PlayerStart, &pairs, live(mon, "fresh-cal.icc"), PinAct::AskKeepMine, false, "fresh-cal.icc", NumbersFrom::OsDefaultProfile, 1500 },
        { "older unpaired default (hand-swap leftover): write", PinMode::Everywhere, PinEvent::PlayerStart, &pairs, live(mon, "old-unpaired.icc"), PinAct::Write, true, "mon-cal.icc", NumbersFrom::Pin, 1000 },
        { "changed back since our write: ask, do not fight", PinMode::Everywhere, PinEvent::PlayerStart, &pairs, fought, PinAct::AskKeepMine, false, "old-unpaired.icc", NumbersFrom::Pin, 1000, 3 },
        { "re-paired since our write: record reset, write", PinMode::Everywhere, PinEvent::PlayerStart, &pairs, repaired, PinAct::Write, true, "mon-cal.icc", NumbersFrom::Pin, 1000, 0 },
        { "clone mode: own numbers only", PinMode::Everywhere, PinEvent::PlayerStart, &pairs, cloneS, PinAct::None, false, "", NumbersFrom::Pin, 1000 },
        { "OS calls missing: own numbers only", PinMode::Everywhere, PinEvent::PlayerStart, &pairs, noApi, PinAct::None, false, "", NumbersFrom::Pin, 1000 },
        { "system scope: never elevate", PinMode::Everywhere, PinEvent::PlayerStart, &pairs, sysScope, PinAct::None, false, "", NumbersFrom::Pin, 1000 },
        { "mid-play: no write", PinMode::Everywhere, PinEvent::MidPlay, &pairs, live(mon, "tv-cal.icc"), PinAct::None, false, "", NumbersFrom::Pin, 1000 },
        { "PushMPC-only mode", PinMode::OwnNumbers, PinEvent::PlayerStart, &pairs, live(mon, "tv-cal.icc"), PinAct::None, false, "", NumbersFrom::Pin, 1000 },
        { "off", PinMode::Off, PinEvent::PlayerStart, &pairs, live(mon, "tv-cal.icc"), PinAct::None, false, "", NumbersFrom::Os, 0 },
    };
    for (const Row& r : rows) {
        const PinDecision d = DecidePin(r.mode, r.ev, *r.pairs, profiles, r.s);
        const bool ok = d.act == r.act && d.snapshotFirst == r.snap && (r.act == PinAct::None || SameText(d.profile, r.profile))
            && d.from == r.from && d.peakNits == r.peak && d.changeBacks == r.backs;
        logic_test::Report(lt_counts_, ok, r.what, __FILE__, __LINE__, ok ? "" : std::string("got act ") + std::to_string(int(d.act)) + " snap " + std::to_string(d.snapshotFirst)
            + " backs " + std::to_string(d.changeBacks) + " profile " + d.profile + " from " + std::to_string(int(d.from)) + " peak " + std::to_string(d.peakNits) + " (" + d.why + ")");
    }
    // a pick whose profile has no MHC2 is never used
    const std::vector<Pairing> sdrPick = { { { mon }, "sdr-only.icc", 200 } };
    CHECK(DecidePin(PinMode::Everywhere, PinEvent::PlayerStart, sdrPick, profiles, live(mon, "")).from == NumbersFrom::Os);

    // ---- the one store: identity arm (Save -> Load -> Save byte-identical) + known answer (every field, a 146-byte list (base64 pad)
    // with every byte value mod 256, escapes in names, two aliases, a written set); malformed text = empty store ----
    { PinStore st; st.pairings = { { { tv1, ScreenId{ "BBB", "TV\tB%", "", 4242, 0x2223 } }, "tv cal.icc", 1765000000123, "DISPLAY\\X\t1" } };
      PinRecord r; r.instance = "DISPLAY\\X\\1"; r.lastWritten = "tv cal.icc"; r.written = { "tv cal.icc", "a%b.icc" }; r.lastWrittenAt = 1765000000456;
      r.changeBacks = 3; r.snapshotTaken = r.listPresent = true; for (int i = 0; i < 146; ++i) r.list.push_back(uint8_t(i * 7 + 1)); r.prevDefault = "mon-cal.icc"; r.seen = "tv\tcal.icc"; r.seenAt = 1765000000123;
      st.records = { r, PinRecord{ "i2" } };
      const std::string text = SaveStore(st); PinStore back, q0;
      CHECK(LoadStore(text, back)); CHECK_EQ(SaveStore(back), text);
      CHECK(back.pairings.size() == 1 && back.pairings[0].aliases.size() == 2 && SameScreen(back.pairings[0].aliases[0], tv1) && back.pairings[0].aliases[1].name == "TV\tB%" && back.pairings[0].connection == st.pairings[0].connection && !LoadStore("C\tx\n", q0));
      CHECK(back.records.size() == 2 && back.records[0].list == r.list && back.records[0].written == r.written && back.records[0].lastWrittenAt == r.lastWrittenAt
            && back.records[0].changeBacks == 3 && back.records[0].prevDefault == r.prevDefault && back.records[0].seen == r.seen && back.records[0].seenAt == r.seenAt && !back.records[1].seenAt && back.records[1].list.empty() && !back.records[1].listPresent);
      CHECK(!LoadStore("R\tx\ty\t1\t0\t1\t1\tnot*b64\t\n", back) && back.records.empty() && back.pairings.empty());
      // the pick (only setter of confirmedAt): new screen -> new pairing; a second identity joins via sameAs; re-pick updates
      PinStore p; PickProfile(p, mon, "a.icc", 1); PickProfile(p, tv1, "b.icc", 2); PickProfile(p, other, "b.icc", 2, &tv1); PickProfile(p, tv2, "c.icc", 3);
      CHECK(p.pairings.size() == 2 && p.pairings[1].aliases.size() == 2 && p.pairings[1].profile == "c.icc" && p.pairings[1].confirmedAt == 3 && p.pairings[0].confirmedAt == 1);
      // "None" (or keep-mine with no Windows default) = not pinned: the pairing goes, the rule says no pick, the store round-trips;
      // the writer's results map to the page's note keys in one table
      PickProfile(p, mon, "", 4); PinStore q; CHECK(p.pairings.size() == 1 && DecidePin(PinMode::Everywhere, PinEvent::PlayerStart, p.pairings, profiles,
            live(mon, "")).why == std::string("no confirmed pick") && LoadStore(SaveStore(p), q) && SaveStore(q) == SaveStore(p));
      CHECK(!PinSaveNote(PinSave::Ok) && !PinSaveNote(PinSave::Unchanged) && PinSaveNote(PinSave::Busy) == std::string("busy")
            && PinSaveNote(PinSave::Reset) == std::string("reset") && PinSaveNote(PinSave::WriteFailed) == std::string("busy")); }

    // ---- events on a made-up PC (FakePc: screens, per-connection defaults, the saved store; every save goes through the text form)
    // steps: start / join / play = an event; hand=X the user switches screen 0 in Windows; pick=X (pick2=X) a new pick for screen 0 (1); mode=off|own;
    // plug = the second screen is connected; dieSave / dieSet / refuse / noSave = the next event: the player dies right after
    // the record is saved, right after Windows took the write, Windows refuses, the store cannot be saved.
    // expect: each screen's default at the end, writes to Windows, the status word for screen 0.
    const auto real = [](const char* port, const ScreenId& id) { display::DisplayFacts f; f.session = f.attachment = port; f.edid = id; f.edidValid = true; f.transport = display::Transport::Hdmi; return f; };
    const auto with = [](display::DisplayFacts f, void (*m)(display::DisplayFacts&)) { m(f); return f; };
    const auto clone = [](display::DisplayFacts& f) { f.mirrorGroup = "g"; };
    const auto a = real("p1", mon), b = real("p2", tv1);
    struct PcRow { const char* what; std::vector<display::DisplayFacts> live; std::vector<std::string> def; const char* steps; std::vector<std::string> end; int writes; PinWord word; };
    const PcRow pc[] = {
        { "wrong at start: set once; a second player finds it done", { a }, { "tv-cal.icc" }, "start start", { "mon-cal.icc" }, 1, PinWord::Pinned },
        { "already right: nothing written", { a }, { "mon-cal.icc" }, "start", { "mon-cal.icc" }, 0, PinWord::Pinned },
        { "both connected screens are right before the window moves", { a, b }, { "tv-cal.icc", "mon-cal.icc" }, "start", { "mon-cal.icc", "tv-cal.icc" }, 2, PinWord::Pinned },
        { "mid-play: never written", { a }, { "tv-cal.icc" }, "play", { "tv-cal.icc" }, 0, PinWord::OwnOnly },
        { "switched by hand after our write: kept", { a }, { "tv-cal.icc" }, "start hand=old-unpaired.icc play start start", { "old-unpaired.icc" }, 1, PinWord::Changed },
        { "switched by hand after it was found right: kept", { a }, { "mon-cal.icc" }, "start hand=tv-cal.icc start start", { "tv-cal.icc" }, 0, PinWord::Changed },
        { "a new pick ends the user's own switch", { a }, { "mon-cal.icc" }, "start hand=tv-cal.icc start pick=mon-cal.icc start", { "mon-cal.icc" }, 1, PinWord::Pinned },
        { "switched by hand between the pick and the first start: kept", { a }, { "tv-cal.icc" }, "pick=mon-cal.icc hand=old-unpaired.icc play start start", { "old-unpaired.icc" }, 0, PinWord::Changed },
        { "the same, with no default at the pick", { a }, { "" }, "pick=mon-cal.icc hand=tv-cal.icc start", { "tv-cal.icc" }, 0, PinWord::Changed },
        { "picked and left alone: set once", { a }, { "tv-cal.icc" }, "pick=mon-cal.icc start start", { "mon-cal.icc" }, 1, PinWord::Pinned },
        { "a screen plugged in while playing", { a, b }, { "mon-cal.icc", "mon-cal.icc" }, "unplug start plug join", { "mon-cal.icc", "tv-cal.icc" }, 1, PinWord::Pinned },
        { "the TV's other identity on a new connection", { real("p3", tv2) }, { "" }, "start", { "tv-cal.icc" }, 1, PinWord::Pinned },
        { "two identical screens: not told apart, not written", { b, real("p3", tv1) }, { "", "" }, "start", { "", "" }, 0, PinWord::OwnOnly },
        { "two identical screens, one pick each: both set", { b, real("p3", tv1) }, { "", "" }, "pick=tv-cal.icc pick2=tv-bright.icc start", { "tv-cal.icc", "tv-bright.icc" }, 2, PinWord::Pinned },
        { "only one of them picked: the other is left alone", { b, real("p3", tv1) }, { "", "" }, "pick2=tv-bright.icc start", { "", "tv-bright.icc" }, 1, PinWord::OwnOnly },
        { "one of them alone later keeps its own pick", { b, real("p3", tv1) }, { "", "" }, "pick=tv-bright.icc pick2=tv-cal.icc unplug start", { "tv-bright.icc", "" }, 1, PinWord::Pinned },
        { "virtual screen with a copied identity", { with(a, [](display::DisplayFacts& f) { f.transport = display::Transport::IndirectVirtual; }) }, { "tv-cal.icc" }, "start", { "tv-cal.icc" }, 0, PinWord::None },
        { "remote session", { with(a, [](display::DisplayFacts& f) { f.remoteSession = true; }) }, { "tv-cal.icc" }, "start", { "tv-cal.icc" }, 0, PinWord::None },
        { "cloned desktop", { with(a, clone), with(b, clone) }, { "tv-cal.icc", "" }, "start", { "tv-cal.icc", "" }, 0, PinWord::OwnOnly },
        { "no screens", {}, {}, "start", {}, 0, PinWord::None },
        { "player dies before the write: the next start does it", { a }, { "tv-cal.icc" }, "dieSave start start", { "mon-cal.icc" }, 1, PinWord::Pinned },
        { "player dies after the write: recognised, a later hand switch kept", { a }, { "tv-cal.icc" }, "dieSet start hand=tv-cal.icc start", { "tv-cal.icc" }, 1, PinWord::Changed },
        { "the record cannot be saved: not written", { a }, { "tv-cal.icc" }, "noSave", { "tv-cal.icc" }, 0, PinWord::OwnOnly },
        { "Windows refuses: own numbers, tried again at the next start", { a }, { "tv-cal.icc" }, "refuse start", { "mon-cal.icc" }, 1, PinWord::Pinned },
        { "PushMPC only", { a }, { "tv-cal.icc" }, "mode=own start", { "tv-cal.icc" }, 0, PinWord::OwnOnly },
        { "off: a player already open stops pinning", { a, b }, { "tv-cal.icc", "" }, "unplug start mode=off plug join", { "mon-cal.icc", "" }, 1, PinWord::None },
    };
    // a screen that may not be pinned: the page's key, and the pick stores nothing
    const auto f = [&](void (*m)(display::DisplayFacts&)) { return display::Resolve({ with(a, m) })[0]; };
    const std::pair<display::Display, const char*> blocked[] = {
        { f([](display::DisplayFacts& x) { x.transport = display::Transport::IndirectVirtual; }), "virtual" }, { f([](display::DisplayFacts& x) { x.remoteSession = true; }), "remote" },
        { f([](display::DisplayFacts& x) { x.edidValid = false; }), "unknown" }, { f(clone), "cloned" }, { display::Resolve({ b, b })[0], "unknown" } };
    for (const auto& x : blocked) { PinStore st; const char* why = display::Blocked(display::Feature::HdrPin, x.first); CHECK_EQ(std::string(why ? why : ""), std::string(x.second)); CHECK(!PickOnScreen(st, x.first, { true, true, "" }, "mon-cal.icc", 1) && st.pairings.empty() && st.records.empty()); }
    CHECK(!display::Blocked(display::Feature::HdrPin, display::Resolve({ a })[0]));
    {   // why a screen's peak does not count: the same keys; a mirrored screen's does, and one without a name of its own
        std::string s; for (const auto& x : blocked) { display::Display d = x.first; d.f.edidPeak = 1000; const char* w = display::Blocked(display::Feature::Peak, d); s += std::string(w ? w : "-") + " "; }
        display::Display mute = display::Resolve({ a })[0]; mute.f.edidPeak = mute.f.osPeak = 0; const char* w = display::Blocked(display::Feature::Peak, mute);
        CHECK_EQ(s + (w ? w : "-"), std::string("virtual remote - - - silent"));
    }
    for (const PcRow& r : pc) {
        struct Dies {};
        std::vector<display::DisplayFacts> now = r.live; std::vector<std::string> def = r.def;
        std::string disk = SaveStore({ pairs, {} }); PinMode mode = PinMode::Everywhere; PinWord word = PinWord::None;
        int writes = 0; int64_t t = 300; bool undoable = true; std::map<size_t, std::string> before;   // before our first write
        for (std::istringstream in(r.steps); !in.eof();) {
            std::string step; in >> step;
            const std::string arg = step.substr((std::min)(step.size(), step.find('=') + 1));
            ++t;
            if (step.rfind("hand=", 0) == 0) { def[0] = arg; continue; }
            if (step.rfind("pick", 0) == 0) { const size_t i = step[4] == '2'; PinStore st; LoadStore(disk, st); PickOnScreen(st, display::Resolve(now)[i], { true, true, def[i] }, arg, t); disk = SaveStore(st); continue; }
            if (step.rfind("mode=", 0) == 0) { mode = arg == "off" ? PinMode::Off : PinMode::OwnNumbers; continue; }
            if (step == "unplug") { now.resize(1); continue; }
            if (step == "plug") { now = r.live; continue; }
            PinOs os;
            os.profiles = [&] { return profiles; };
            os.now = [&](size_t i) { return PinOs::Now{ true, true, def[i] }; };
            os.snapshot = [&](size_t i, PinRecord& rec) { rec.listPresent = !def[i].empty(); rec.list.assign(def[i].begin(), def[i].end()); return true; };
            os.listed = [](const PinRecord& rec, const std::string& n) { return SameText(std::string(rec.list.begin(), rec.list.end()), n); };
            os.save = [&](const PinStore& st) { if (step == "noSave") return false; disk = SaveStore(st); if (step == "dieSave") throw Dies{}; return true; };
            os.makeDefault = [&](size_t i, const std::string& n) {
                before.emplace(i, def[i]);
                PinStore st; LoadStore(disk, st); bool rec = false;   // the way back is on disk before Windows is touched
                for (const auto& x : st.records) rec |= x.instance == now[i].attachment && x.snapshotTaken && x.prevDefault == before[i] && x.written == std::vector<std::string>{ n };
                undoable &= rec;
                if (step == "refuse") return false;
                def[i] = n; ++writes; if (step == "dieSet") throw Dies{}; return true; };
            os.clock = [&] { return t; };
            PinStore st; LoadStore(disk, st); bool changed = false;
            try {
                const auto d = PinOnEvent(mode, step == "join" ? PinEvent::ScreenAppears : step == "play" ? PinEvent::MidPlay : PinEvent::PlayerStart, display::Resolve(now), st, os, changed);
                word = d.empty() ? PinWord::None : WordOf(d[0]);
                if (changed && step != "noSave") disk = SaveStore(st);
            } catch (const Dies&) {}
        }
        std::string got; for (const auto& x : def) got += x + " ";
        const bool ok = def == r.end && writes == r.writes && word == r.word && undoable;
        logic_test::Report(lt_counts_, ok, r.what, __FILE__, __LINE__, ok ? "" : "got " + got + "writes " + std::to_string(writes) + " word " + std::to_string(int(word)) + (undoable ? "" : " NO RECORD BEFORE A WRITE"));
    }
}

#ifdef _WIN32
// Given back (UndoPin): a connected screen, by a stand-in for Windows' calls, and one that is not, by its list in a key of this run's own (never a real screen's): whatever the user did
// since stays, the connected one's default too; the other's names stay in their order, for it says nothing of the default. And an end at any write, then the next call
LOGIC_MODULE(hdr_pin_back)
{
    using Names = std::vector<std::string>;
    struct Row { const char* what; Names was, since; const char* def; Names written, end; const char* endDef; };   // was: at our first write (its last = the default then); since: the list now
    const Row rows[] = {
        { "nothing changed since: as it was", { "sdr.icc", "old.icc" }, { "sdr.icc", "old.icc", "ours.icc" }, "ours.icc", { "ours.icc" }, { "sdr.icc", "old.icc" }, "old.icc" },
        { "Windows spells our name in capitals", { "old.icc" }, { "old.icc", "OURS.ICC" }, "OURS.ICC", { "ours.icc" }, { "old.icc" }, "old.icc" },
        { "two picks: both go", { "old.icc" }, { "old.icc", "ours.icc", "ours2.icc" }, "ours2.icc", { "ours.icc", "ours2.icc" }, { "old.icc" }, "old.icc" },
        { "a profile the user added stays", { "old.icc" }, { "new.icc", "old.icc", "ours.icc" }, "ours.icc", { "ours.icc" }, { "new.icc", "old.icc" }, "old.icc" },
        { "added as the default, then ours again: the one from before", { "old.icc" }, { "old.icc", "new.icc", "ours.icc" }, "ours.icc", { "ours.icc" }, { "new.icc", "old.icc" }, "old.icc" },
        { "one the user chose since stays the default", { "old.icc" }, { "old.icc", "ours.icc", "new.icc" }, "new.icc", { "ours.icc" }, { "old.icc", "new.icc" }, "new.icc" },
        { "the default from before is out of the list: it is not put in again", { "old.icc" }, { "new.icc", "ours.icc" }, "ours.icc", { "ours.icc" }, { "new.icc" }, "new.icc" },
        { "there was none: none", {}, { "ours.icc" }, "ours.icc", { "ours.icc" }, {}, "" },
        { "there was none, the user added one", {}, { "new.icc", "ours.icc" }, "ours.icc", { "ours.icc" }, { "new.icc" }, "new.icc" },
        { "the user took ours out", { "old.icc" }, { "old.icc" }, "old.icc", { "ours.icc" }, { "old.icc" }, "old.icc" },
        { "the user took all out", { "old.icc" }, {}, "", { "ours.icc" }, {}, "" },
    };
    pm::test::OwnRoot own(L"pinback"); const std::wstring key = own.root + L"\\Display\\0001"; const wchar_t* const value = L"ICMProfileAC";
    const auto text = [](const Names& n, const std::string& d) { std::string t; for (const auto& x : n) t += x + " "; return t + "| " + d; };
    const auto bytes = [](const Names& n) { std::vector<uint8_t> b; for (const auto& x : n) { for (const char c : x) { b.push_back(uint8_t(c)); b.push_back(0); } b.push_back(0); b.push_back(0); } b.resize(b.size() + 4); return b; };   // as Windows may write it: with more behind the end than needed
    for (const Row& r : rows) for (int cut = 0; cut < 5; ++cut) for (const bool there : { true, false }) {   // cut: the end comes after that many writes (0 = never)
        PinRecord rec; rec.snapshotTaken = true; rec.listPresent = !r.was.empty(); rec.written = r.written; rec.lastWritten = r.written.back();
        if (rec.listPresent) { rec.list = bytes(r.was); rec.prevDefault = r.was.back(); }
        Names list = r.since; std::string def = r.def; const auto raw = bytes(r.since);
        CHECK(RegSetKeyValueW(HKEY_CURRENT_USER, key.c_str(), value, REG_MULTI_SZ, raw.data(), DWORD(raw.size())) == ERROR_SUCCESS);
        const auto out = [&](const std::string& n) { std::erase_if(list, [&](const std::string& x) { return display::SameText(x, n); }); };
        PinHands h = ListHands(key, rec);
        if (there) h = { [&](Names& l, std::string& d) { l = list; d = def; return true; },
                         [&](const std::string& n) { out(n); if (display::SameText(def, n)) def = list.empty() ? "" : list.back(); return true; },
                         [&](const std::string& n) { const Names had = list; out(n); if (had.size() == list.size()) return false; list.push_back(n); def = n; return true; } };
        struct Dies {}; int writes = 0; PinHands dying = h;
        if (there) dying.makeDefault = [&](const std::string& n) { const bool ok = h.makeDefault(n); if (++writes == cut) throw Dies{}; return ok; };
        dying.remove = [&](const std::string& n) { const bool ok = h.remove(n); if (++writes == cut) throw Dies{}; return ok; };
        bool ended = false; try { ended = UndoPin(rec, dying); } catch (const Dies&) {}
        const bool done = ended || UndoPin(rec, h);
        if (!there) h.read(list, def);
        Names left = r.since; std::erase_if(left, [&](const std::string& x) { return std::any_of(r.written.begin(), r.written.end(), [&](const std::string& w) { return display::SameText(x, w); }); });
        const std::string got = text(list, def), want = there ? text(r.end, r.endDef) : text(left, "");
        logic_test::Report(lt_counts_, done && got == want, r.what, __FILE__, __LINE__, std::string(there ? "connected" : "not connected") + ", cut after " + std::to_string(cut) + ": got " + got + (done ? "" : " NOT DONE"));
        if (there || list != r.was) continue;
        bool present = false; std::vector<uint8_t> now; const bool read = ReadIcmValue(key, present, now);   // the value's own bytes, or no value
        CHECK_MSG(read && present == rec.listPresent && (now == rec.list || (writes == 0 && now == raw)), "%s: %d bytes, there were %d", r.what, int(now.size()), int(rec.list.size()));
    }
    PinRecord none; const std::vector<uint8_t> raw = bytes({ "old.icc" }); RegSetKeyValueW(HKEY_CURRENT_USER, key.c_str(), value, REG_MULTI_SZ, raw.data(), DWORD(raw.size()));
    bool present = false; std::vector<uint8_t> now;
    CHECK_MSG(!UndoPin(none, ListHands(key, none)) && ReadIcmValue(key, present, now) && now == raw, "without a record nothing is touched");
}

// The player's one screen host (hdr_host.h): a stand-in screen that takes HDR10+ Gaming, a stored pick, a beat the test gives by hand
LOGIC_MODULE(hdr_host)
{
    const pm::test::OwnRoot own(L"screens");   // empty, and gone at the end: this module chooses what a player would follow
    CHECK(pm::test::OwnRoot::Holds(L"screens") && OwnSettings());
    if (!pm::test::OwnRoot::Holds(L"screens") || !OwnSettings()) return;
    RegSetKeyValueW(HKEY_CURRENT_USER, own.root.c_str(), L"VrrSwitch", REG_SZ, L"Experimental", sizeof(L"Experimental"));   // a copy of somebody's settings: refused
    CHECK(!OwnSettings() && !SeedPick(L"Off", {}, "x")); RegDeleteKeyValueW(HKEY_CURRENT_USER, own.root.c_str(), L"VrrSwitch");
    pm::Root() = pm::names::kRegRoot; const bool refused = !OwnSettings(); pm::Root() = own.root; CHECK(refused);   // the default root: asked alone, never written to
    ScreenId mon; mon.maker = "AAA"; mon.product = 7; mon.serial = 42;
    int watches = 0, writes = 0; std::string def = "old.icc"; std::vector<std::string> said;
    struct OneTv : IGamingBackend {   // the screen's driver
        OutputMode mode = OutputMode::Hdr10;
        bool Available() override { return true; }
        Status DisplayIdFor(const std::string&, uint32_t& id) override { id = 1; return Status::Ok; }
        Status GetCaps(uint32_t, GpuHdrCaps& c) override { c.known = c.hdr10plus = c.hdr10plusGaming = true; return Status::Ok; }
        Status GetOutputMode(uint32_t, OutputMode& m) override { m = mode; return Status::Ok; }
        Status SetOutputMode(uint32_t, OutputMode& m) override { std::swap(m, mode); return Status::Ok; }
        Status GetEdidHash(uint32_t, uint64_t& h) override { h = 5; return Status::Ok; }
    };
    const auto tv = std::make_shared<OneTv>(); int64_t ms = 100000; DisplayWatcher::Hear hear; ActiveDisplay screen;
    HostSource fake; fake.now = [&] { return ms; };
    fake.watch = [&](DisplayWatcher::Hear h) -> std::shared_ptr<void> {
        ++watches; hear = h;
        ActiveDisplay& a = screen; a.record.key = "k"; a.gdi = "g"; a.record.windowsHdr = a.record.edid.hdr10plus = true; a.record.edid.hash = 5;
        a.facts.transport = display::Transport::Hdmi; a.facts.desktop = { 0, 0, 100, 100 }; a.facts.attachment = "p1"; a.facts.session = a.record.key;
        h.screens(DisplayWatcher::Seen::Start, { a }); return std::make_shared<int>(0); };
    const auto gaming = [&] { return std::optional<TierHost::Os>(TierHost::Os{ tv, std::make_shared<MemoryCrashStore>(), 1, 1, [](uint32_t, uint64_t) { return false; }, [] { Policy p = GamingPolicy(); p.gamingGatesPassed = true; return p; } }); };
    const auto settle = [&] { for (int i = 0; i < 8; ++i) { ms += DisplayWatcher::kBeatMs; hear.tick(); } };
    fake.window = [](HWND (*)()) -> WindowRect { return [] { return std::optional<display::Rect>(display::Rect{ 10, 10, 50, 50 }); }; };
    fake.pin.screens = [&](const PinSource::Use& use) {
        display::DisplayFacts f; f.session = f.attachment = "p1"; f.edid = mon; f.edidValid = true; f.transport = display::Transport::Hdmi; f.hdrOn = true;
        PinOs os;
        os.profiles = [] { Profile p; p.name = "mon.icc"; p.lum.mhc2 = true; p.lum.peakNits = 900; return std::vector<Profile>{ p }; };
        os.now = [&](size_t) { return PinOs::Now{ true, true, def }; };
        os.snapshot = [](size_t, PinRecord& r) { r.listPresent = false; return true; };
        os.listed = [](const PinRecord&, const std::string&) { return false; };
        os.save = &WritePinStore;
        os.makeDefault = [&](size_t, const std::string& n) { ++writes; def = n; return true; };
        os.clock = [] { return int64_t(5); };
        use({ f }, os); };
    struct OneSync : vrr::ValueIo {   // the screen's variable refresh, 0 or 7
        std::wstring v = L"0"; int asked = 0;
        std::wstring Slot(const vrr::Program&) override { return L"p1"; }
        bool Read(const std::wstring& s, vrr::Value& now) override { ++asked; now = v; return s == L"p1"; }
        bool Write(const std::wstring&, const vrr::Value& to) override { v = *to; return true; }
        std::wstring On(const vrr::Value&) override { return L"7"; }
    } sync;
    RegTexts records(std::wstring(pm::Root()) + L"\\film"), holds(std::wstring(pm::Root()) + L"\\film\\players");
    vrr::FilmWriter free(VrrRow("amd"), sync, records, { holds, L"1-1", [](const std::wstring&) { return true; }, [](bool) { return std::make_shared<int>(0); }, [] { return true; } });
    fake.film = [&](std::function<vrr::SwitchMode()> mode) { return vrr::FilmSwitch::Os{ [&](const std::string&) { return &free; }, [](const std::wstring&) { return vrr::kVenAmd; }, std::move(mode) }; };
    const auto log = [&](const std::string& s) { said.push_back(s); };
    const auto open = [&](bool stays = false) { return ScreenHost::Open(log, stays, fake); };
    DropPick();
    { const auto film = std::exchange(fake.film, nullptr); CHECK(!open() && !watches); fake.film = film; }   // no pick, no HDR10+ Gaming and no film's switch in this run: nothing runs
    CHECK(SeedPick(L"Everywhere", mon, "mon.icc"));
    { const auto first = open(), second = open();
      CHECK_MSG(first && first == second && watches == 1, "the pin alone starts once, for every asker: %d starts", watches);
      CHECK_MSG(writes == 1 && def == "mon.icc" && said.size() == 1, "set in Windows %d times, %d lines", writes, int(said.size())); }
    DropPick(); def = "old.icc"; fake.tier = gaming;
    auto host = open();
    CHECK_MSG(host && watches == 2 && writes == 1, "HDR10+ Gaming alone: one watch (%d), the pin untouched", watches - 1);
    CHECK(SeedPick(L"Everywhere", mon, "mon.icc"));
    { const auto again = open(); settle();
      CHECK_MSG(again == host && watches == 2 && writes == 2, "a pick stored later joins the same watch: one watch for both (%d), set %d times", watches - 1, writes - 1); }
    const auto choose = [&](const wchar_t* key, const wchar_t* word) {   // the user, while a player runs
        RegSetKeyValueW(HKEY_CURRENT_USER, pm::Root().c_str(), key, REG_SZ, word, DWORD((wcslen(word) + 1) * sizeof(wchar_t))); Sleep(2100); settle(); };
    const auto off = [&] { return said.back().find(" off;") != std::string::npos; };
    const bool on = off(); choose(L"HdrPin", L"Off"); const bool gone = off(); choose(L"HdrPin", L"Everywhere");
    CHECK_MSG(!on && gone && !off(), "the pin switched off and on again while a player runs: it counts at once (%d %d %d)", int(on), int(gone), int(off()));
    DropPick();
    std::shared_ptr<Title> title; host->Playing(title, TitleTier::Hdr10Plus, nullptr); settle();
    CHECK_MSG(tv->mode == OutputMode::Hdr10PlusGaming && host->Why() == Reason::GamingEngaged, "a title the host was told of plays in Gaming");
    { const auto was = title; host->Playing(title, TitleTier::Hdr10Plus, nullptr); CHECK_MSG(title == was, "told the same again, as every frame does: the same title"); }
    { std::shared_ptr<Title> next; host->Playing(next, TitleTier::Sdr, nullptr); title.reset(); settle(); CHECK_MSG(tv->mode == OutputMode::Hdr10, "the newest title counts"); }
    host->Playing(title, TitleTier::Hdr10, nullptr); settle(); settle(); CHECK(tv->mode == OutputMode::Hdr10PlusGaming);
    choose(L"Hdr10PlusGaming", L"Off"); const bool left = tv->mode == OutputMode::Hdr10; choose(L"Hdr10PlusGaming", L"Auto"); settle();
    CHECK_MSG(left && tv->mode == OutputMode::Hdr10PlusGaming, "HDR10+ Gaming switched off and on again while a title plays: left at once (%d), back at once", int(left));
    CHECK(!host->Film().row); CHECK_MSG(sync.v == L"0" && !sync.asked, "variable refresh for the film's screen, not chosen: never asked (%d)", sync.asked);
    choose(L"VrrSwitch", L"Experimental"); const bool synced = sync.v == L"7" && holds.Keys().size() == 1; choose(L"VrrSwitch", L"Off"); const bool unchosen = sync.v == L"0" && !host->Film().row; choose(L"VrrSwitch", L"Experimental");
    CHECK_MSG(synced && unchosen && sync.v == L"7", "chosen, Off and chosen again while a title plays: it counts at once (%d %d)", int(synced), int(unchosen));
    CHECK(host->Film() == (vrr::FilmWord{ &VrrRow("amd") }));
    title.reset(); settle(); CHECK(!host->Film().row && sync.v == L"7" && host->FilmHeld()); settle(); settle(); settle();   // held for a film that may follow
    CHECK_MSG(sync.v == L"0" && records.Keys().empty() && holds.Keys().empty(), "the film ends: its screen is as it was");
    CHECK_MSG(tv->mode == OutputMode::Hdr10 && !host->Why(), "a title let go is given back while the host stays");
    {   // Windows starts to send that screen Dolby Vision, and stops again
        const auto now = [&](Sent sent) { auto s = screen; s.record.edid.dolbyVision = s.record.edid.dvLowLatency = true; s.record.sent = sent; hear.screens(DisplayWatcher::Seen::Changed, { s }); settle(); };
        host->Playing(title, TitleTier::DolbyVision, nullptr); settle(); settle();
        CHECK_MSG(tv->mode == OutputMode::Hdr10PlusGaming && host->Dolby() == DolbyOut::NotAsked, "a Dolby Vision title on a screen without Dolby Vision: as before");
        now(Sent::DolbyVision);
        CHECK_MSG(tv->mode == OutputMode::Hdr10 && host->Dolby() == DolbyOut::ByWindows, "sent as Dolby Vision: Gaming given back, and said");
        now(Sent::Hdr10);
        CHECK_MSG(host->Dolby() == DolbyOut::Hdr10Instead, "Windows went back to HDR10: said");
        hear.screens(DisplayWatcher::Seen::Changed, { screen }); title.reset(); settle(); CHECK(host->Dolby() == DolbyOut::NotAsked);
    }
    host->Playing(title, TitleTier::Hdr10, nullptr); settle(); settle(); CHECK(tv->mode == OutputMode::Hdr10PlusGaming && sync.v == L"7");
    {   // a player that builds everything anew for the next file: the host waits for it, and goes by itself where none comes
        title.reset(); std::thread gone([h = std::move(host)]() mutable { ScreenHost::LetGo(std::move(h)); }); Sleep(300);
        host = open(); gone.join(); CHECK_MSG(watches == 2 && sync.v == L"7", "the next file finds the same host, and its screen on (%d)", watches);
        host->Playing(title, TitleTier::Hdr10, nullptr); settle(); settle(); title.reset();
        std::atomic<bool> ended{ false }; std::thread last([&, h = std::move(host)]() mutable { ScreenHost::LetGo(std::move(h)); ended = true; }); Sleep(300);
        const bool waits = !ended && sync.v == L"7"; for (int i = 0; i < 40 && sync.v == L"7"; ++i) { ms += DisplayWatcher::kBeatMs; hear.tick(); }
        last.join(); CHECK_MSG(waits && sync.v == L"0" && tv->mode == OutputMode::Hdr10, "no file comes: given back, and the host goes");
        host = open(); host->Playing(title, TitleTier::Hdr10, nullptr); settle(); settle(); CHECK(tv->mode == OutputMode::Hdr10PlusGaming && sync.v == L"7");
    }
    host.reset();
    CHECK_MSG(tv->mode == OutputMode::Hdr10 && sync.v == L"0", "the last owner gone while it is on: given back at once");
    hear = {};
    { const auto kept = open(true); }
    CHECK_MSG(watches == 4 && open() && watches == 4, "one that stays outlives its owners: %d watches", watches);
    // the setting reaches the decision; the gate has no setting
    for (const auto& [word, on] : { std::pair{ L"", true }, std::pair{ L"Auto", true }, std::pair{ L"Off", false } }) {
        RegSetKeyValueW(HKEY_CURRENT_USER, pm::Root().c_str(), L"Hdr10PlusGaming", REG_SZ, word, DWORD((wcslen(word) + 1) * sizeof(wchar_t)));
        const Policy p = GamingPolicy();
        CHECK_MSG(p.gamingSetting == on && !p.gamingGatesPassed, "HDR10+ Gaming setting %ls: wanted %d, gate closed", word, int(p.gamingSetting));
    }
}
#endif

// Read-only: the stored luminance of every profile in a folder (default: the Windows colour folder), then per live
// screen its identity, clone flag, association scope, the stored peak of its current HDR default, the size of its raw
// HDR list (the restore record) and DXGI's peak from a new factory (no file names, no list content).
//   logic_test --tool hdr_profile_lum [folder]
LOGIC_TOOL(hdr_profile_lum)
{
#ifdef _WIN32
    const std::filesystem::path dir = argc >= 1 ? std::filesystem::path(argv[0]) : ColorDir();
    const auto profiles = ReadProfiles(dir);
    for (const auto& p : profiles) std::printf("%s: peak %.1f min %.4f lumi %.1f\n", p.name.c_str(), p.lum.peakNits, p.lum.minNits, p.lum.lumiNits);
    const auto live = ReadActiveDisplays();
    std::vector<pm::display::DisplayFacts> facts;
    for (const auto& a : live) facts.push_back(a.facts);
    const auto screens = pm::display::Resolve(facts);
    for (size_t i = 0; i < live.size(); ++i) {
        const ActiveDisplay& a = live[i];
        const LiveScreen s = ToLiveScreen(screens[i], WinPinOs(live).now(i), {});
        const auto& f = screens[i].f;
        std::printf("screen %zu: kind %d identity %d pin %s transport %d desktop %lld,%lld-%lld,%lld %.3f Hz hdr %d\n", i + 1, int(screens[i].kind), int(screens[i].id),
            pm::display::Eligible(pm::display::Feature::HdrPin, screens[i]) && !s.twin ? "yes" : "no", int(f.transport), (long long)f.desktop.left, (long long)f.desktop.top,
            (long long)f.desktop.right, (long long)f.desktop.bottom, f.refresh.den ? double(f.refresh.num) / f.refresh.den : 0.0, f.hdrOn);
        const auto& id = s.id;
        bool present = false; std::vector<uint8_t> list;
        const bool read = ReadIcmList(s.rec.instance, present, list);
        std::string def = "none";
        if (!s.osDefault.empty()) {
            const Profile* p = FindProfile(profiles, s.osDefault);
            char t[64]; std::snprintf(t, sizeof(t), p ? "MHC2 peak %.4f" : "set, no MHC2", p ? p->lum.peakNits : 0.0); def = t;
        }
        std::printf("screen %s / %s / serial %s (%u): edid %d clone %d api %d scope %s default %s list %s %zu bytes dxgi peak %.4f\n",
            id.maker.c_str(), id.name.c_str(), id.serialText.empty() ? "-" : "text", id.serial ? 1u : 0u, a.record.edidRead, s.clone, s.api,
            s.userScope ? "user" : "system/unknown", def.c_str(), !read ? "unread" : present ? "present" : "absent", list.size(), DxgiPeak(a));
    }
#endif
    return 0;
}

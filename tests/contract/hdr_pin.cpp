// logic_test module "hdr_pin": the HDR calibration profile pin rule (logic/hdr/profile_pin.h) as one table, plus the
// profile luminance parser on a profile built here. Neutral fixtures only (no real makers, names or file names).
#include "logic_test.h"
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>
#include "../../logic/hdr/profile_pin.h"
#include "../../platform/display/hdr_profile.h"

using namespace pm::hdr;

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
    { PinStore st; st.pairings = { { { tv1, ScreenId{ "BBB", "TV\tB%", "", 4242, 0x2223 } }, "tv cal.icc", 1765000000123 } };
      PinRecord r; r.instance = "DISPLAY\\X\\1"; r.lastWritten = "tv cal.icc"; r.written = { "tv cal.icc", "a%b.icc" }; r.lastWrittenAt = 1765000000456;
      r.changeBacks = 3; r.snapshotTaken = r.listPresent = true; for (int i = 0; i < 146; ++i) r.list.push_back(uint8_t(i * 7 + 1)); r.prevDefault = "mon-cal.icc";
      st.records = { r, PinRecord{ "i2" } };
      const std::string text = SaveStore(st); PinStore back;
      CHECK(LoadStore(text, back)); CHECK_EQ(SaveStore(back), text);
      CHECK(back.pairings.size() == 1 && back.pairings[0].aliases.size() == 2 && SameScreen(back.pairings[0].aliases[0], tv1) && back.pairings[0].aliases[1].name == "TV\tB%");
      CHECK(back.records.size() == 2 && back.records[0].list == r.list && back.records[0].written == r.written && back.records[0].lastWrittenAt == r.lastWrittenAt
            && back.records[0].changeBacks == 3 && back.records[0].prevDefault == r.prevDefault && back.records[1].list.empty() && !back.records[1].listPresent);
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
#ifdef _WIN32
    // inert without a pairing: the event entry on the live screens writes nothing and leaves the store empty
    { PinStore none; CHECK(!PinOnEvent(PinMode::Everywhere, PinEvent::PlayerStart, ReadActiveDisplays(), none) && none.records.empty()); }
#endif
}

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
    for (const auto& a : ReadActiveDisplays()) {
        const HdrDefault d = ReadHdrDefault(a);
        const LiveScreen s = ToLiveScreen(a, d, {});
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

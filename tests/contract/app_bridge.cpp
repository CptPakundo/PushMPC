// Module "app_bridge": the companion app's message bridge (app/host/bridge.h + the real request table, requests.h) over the
// real settings store on a scratch registry root. One table: the page's message -> the reply (a whole text, or a part that
// must be in it) and the one stored setting it may change; every other row must leave the store as it was. Then every
// word of every page row (a row off the page is neither read nor written) goes through the bridge and comes back from the store's own reader. The HDR calibration requests
// run the same way on a made-up PC: what the page sends -> parts of the new model, and how often the OS was asked or written.
#include "logic_test.h"
#include <thread>
#include "app/host/requests.h"

namespace {
using namespace pm;
std::string Ask(const std::string& m) { return app::Serve(app::kRequests, m); }
std::string Write(const std::string& key, const std::string& value) {
    return Ask(R"([{"v":1,"name":"settings.write","args":{"key":)" + app::Text(key) + ",\"value\":" + app::Text(value) + "}}]");
}
std::string Err(const char* e) { return std::string(R"({"v":1,"ok":false,"error":")") + e + "\"}"; }
struct FakePins {   // three screens (two of one model), two calibrations; the pin store as its text
    static inline std::vector<std::string> def; static inline std::string disk; static inline int asked, given; static inline bool busy, fails;
    hdr::PinOs os;
    FakePins() {
        os.profiles = [] { ++asked; return std::vector<hdr::Profile>{ { "a.icc", { true, 1000 }, 1 }, { "b.icc", { true, 1400 }, 1 } }; };
        os.now = [](size_t i) { ++asked; return hdr::PinOs::Now{ true, true, def[i] }; };
        os.clock = [] { static int64_t t = 100; return ++t; };   // no snapshot, save or makeDefault: a call from a request would throw (hostFailed)
    }
    std::vector<display::DisplayFacts> Screens() const {
        const auto one = [](const char* port, const char* name, int64_t left, bool clone = false) {
            display::DisplayFacts f; f.attachment = port; f.edid = { "AAA", name, "", 1, 1 }; f.edidValid = true; f.transport = display::Transport::Dp;
            f.desktop = { left, 0, left + 10, 10 }; f.edidPeak = 1015.3; if (clone) f.mirrorGroup = "g"; return f; };
        return { one("p1", "Twin", 10), one("p2", "Twin", 0), one("p3", "Shared", 20, true) };
    }
    static bool Load(hdr::PinStore& st) { return hdr::LoadStore(disk, st); }
    template <class F> static hdr::PinSave Update(F&& f) {
        hdr::PinStore st; if (busy) return hdr::PinSave::Busy;
        const bool damaged = !Load(st); if (!f(st) && !damaged) return hdr::PinSave::Unchanged;
        disk = hdr::SaveStore(st); return damaged ? hdr::PinSave::Reset : hdr::PinSave::Ok; }
    static hdr::PinSave GiveBack(bool& all) { ++given; all = !fails; return LoadSettings().hdrPin ? hdr::PinSave::WriteFailed : hdr::PinSave::Ok; }   // Off must come first
};
constexpr app::Request kPins[] = { { "hdrpin.read", app::HdrPinRead<app::Store, FakePins> }, { "hdrpin.change", app::HdrPinChange<app::Store, FakePins> } };
struct Scratch {   // a private root for this process: never the real settings
    std::wstring root = L"Software\\PushMPC-test-app-" + std::to_wstring(GetCurrentProcessId()), old = SetRoot(root);
    ~Scratch() { SetRoot(old); RegDeleteTreeW(HKEY_CURRENT_USER, root.c_str()); }
};
}  // namespace

LOGIC_MODULE(app_bridge) {
    Scratch scratch;
    CHECK(SettingsKey() == scratch.root);
    if (SettingsKey() != scratch.root) return;
    SetRoot(L"Software\\PushMPC-test-x"); CHECK(ScopedName(L"n") == L"n-303864c8"); SetRoot(scratch.root);   // the same name as Setup's Get-PmScopedName (scripts/pm_names.ps1) gives
    // the player's measured GPU: none = the adapter read's seed; saved = read back whole, shown by settings.read, kept by a settings save
    const auto gpuOf = [] { const std::string r = Ask(R"([{"v":1,"name":"settings.read"}])"); return r.substr(r.find(R"("gpu":)")); };
    CHECK(!LoadMeasuredGpu() && gpuOf().ends_with(R"(,"measured":false}}})"));
    const MeasuredGpu mg{ 3, 0x5u, 0xFFFFFFFFu, 0x123456789ull, L"GPU \"x\" 1 2 ;\tend " };
    CHECK(SaveMeasuredGpu(mg) && UpdateSettings([](Settings& s) { s.osd = OsdMode::Off; }) == StoreSave::Ok);
    const std::optional<MeasuredGpu> back = LoadMeasuredGpu();
    CHECK(back && back->family == mg.family && back->available == mg.available && back->hardware == mg.hardware && back->luid == mg.luid && back->name == mg.name);
    CHECK(gpuOf().ends_with(R"(,"family":3,"measured":true}}})"));
    Settings want;
    want.osd = OsdMode::Always;
    CHECK(UpdateSettings([&](Settings& s) { s = want; }) == StoreSave::Ok);   // the seeded value
    int kept = 1;   // a store that does not keep the value as given: refused, and put back
    CHECK(UpdateStored(L"pm-test-kept", [&] { return kept; }, [&](int v) { kept = v > 5 ? 5 : v; return true; }, [](int& v) { v = 9; }) == StoreSave::Failed && kept == 1);
    struct Row { std::string message, reply; void (*change)(Settings&); };
    const Row rows[] = {
        { R"([{"v":1,"name":"settings.read"}])", R"("key":"Osd","label":)", nullptr },
        { R"([{"v":1,"name":"settings.read","args":{}}])", R"("value":"Always","default":"Brief","words":["Off","Brief","Always"]})", nullptr },
        { R"([{"v":1,"name":"settings.read"}])", R"("value":"Off","default":"Off","words":["Off","On"]})", nullptr },   // a yes / no row (the frame log) in words
        { R"([{"v":1,"name":"settings.write","args":{"key":"Deband","value":"Off"}}])", R"({"v":1,"ok":true,"data":{"key":"Deband","value":"Off","changed":true}})", [](Settings& s) { s.deband = kOff; } },
        { R"([{"v":1,"name":"settings.write","args":{"key":"Deband","value":"Off"}}])", R"({"v":1,"ok":true,"data":{"key":"Deband","value":"Off","changed":false}})", nullptr },
        { R"([{"v":1,"name":"settings.write","args":{"key":"GrainStrength","value":"0.75"}}])", R"("value":"0.75","changed":true)", [](Settings& s) { s.grainStrength = 0.75; } },
        // a message that is not one whole request
        { "", Err(app::kBadMessage), nullptr }, { "[", Err(app::kBadMessage), nullptr }, { "[]", Err(app::kBadMessage), nullptr }, { R"(["settings.read"])", Err(app::kBadMessage), nullptr },
        { R"([{"v":1,"name":"settings.read"},{}])", Err(app::kBadMessage), nullptr }, { R"([{"v":1}])", Err(app::kBadMessage), nullptr }, { R"([{"v":1,"name":7}])", Err(app::kBadMessage), nullptr },
        { R"([{"name":"settings.read"}])", Err(app::kBadVersion), nullptr }, { R"([{"v":2,"name":"settings.read"}])", Err(app::kBadVersion), nullptr },
        { R"([{"v":1,"name":"settings.erase"}])", Err(app::kUnknownRequest), nullptr }, { R"([{"v":1,"name":"Settings.Read"}])", Err(app::kUnknownRequest), nullptr },
        // a known request with wrong content
        { R"([{"v":1,"name":"settings.write"}])", Err(app::kBadArgs), nullptr }, { R"([{"v":1,"name":"settings.write","args":{"key":"Deband","value":1}}])", Err(app::kBadArgs), nullptr },
        { R"([{"v":1,"name":"settings.write","args":{"key":"Nope","value":"Off"}}])", Err(app::kUnknownSetting), nullptr }, { R"([{"v":1,"name":"settings.write","args":{"key":"","value":"0"}}])", Err(app::kUnknownSetting), nullptr },
        { R"([{"v":1,"name":"settings.write","args":{"key":"Deband","value":"Maybe"}}])", Err(app::kBadValue), nullptr }, { R"([{"v":1,"name":"settings.write","args":{"key":"Deband","value":""}}])", Err(app::kBadValue), nullptr },
        { R"([{"v":1,"name":"settings.write","args":{"key":"Smoother","value":"17"}}])", Err(app::kBadValue), nullptr }, { R"([{"v":1,"name":"settings.write","args":{"key":"Smoother","value":"2.5"}}])", Err(app::kBadValue), nullptr },
        { R"([{"v":1,"name":"settings.write","args":{"key":"AnimeModel","value":"some text"}}])", Err(app::kBadValue), nullptr },
        // a text row with a list: the ids are its words, each with its name; a listed id is stored, the table's word takes it back
        { R"([{"v":1,"name":"settings.read"}])", R"("cunny-8x32":"CuNNy 8x32")", nullptr },
        { R"([{"v":1,"name":"settings.write","args":{"key":"AnimeModel","value":"cunny-8x32"}}])", R"("value":"cunny-8x32","changed":true)", [](Settings& s) { s.animeModel = L"cunny-8x32"; } },
        { R"([{"v":1,"name":"settings.write","args":{"key":"AnimeModel","value":"Auto"}}])", R"("value":"Auto","changed":true)", [](Settings& s) { s.animeModel.clear(); } },
    };
    for (const Row& r : rows) {
        const std::string got = Ask(r.message);
        if (r.change) r.change(want);
        const bool whole = r.reply.starts_with("{\"v\"");
        logic_test::Report(lt_counts_, whole ? got == r.reply : got.find(r.reply) != std::string::npos, r.message.c_str(), __FILE__, __LINE__, "(reply " + got.substr(0, 200) + ")");
        logic_test::Report(lt_counts_, LoadSettings() == want, r.message.c_str(), __FILE__, __LINE__, "(the store changed, or did not)");
    }
    // the calibration page, one session: each row starts from where the last one ended
    struct PinRow { const char* args; std::vector<std::string> parts; int given; bool colour; void (*before)(); };
    using F = FakePins;
    F::def = { "a.icc", "", "" };
    const std::string all = "a.icc\",\"peakNits\":1000},{\"name\":\"b.icc\",\"peakNits\":1400}]";
    const PinRow pins[] = {
        { nullptr, { R"("mode":"everywhere")", R"("id":"p1","name":"Twin 2","edidMaxNits":1015)", all, R"("id":"p2","name":"Twin 1")", R"("profiles":[],"chosen":"","decision":"none","windowsProfile":"","blocked":"cloned")" }, 0, true, nullptr },
        { R"({"screen":"p1","profile":"a.icc"})", { R"("chosen":"a.icc","decision":"pinned","windowsProfile":"a.icc")", R"("chosen":"","decision":"none")" }, 0, true, nullptr },
        { R"({"screen":"p2","profile":"b.icc"})", { R"("chosen":"a.icc","decision":"pinned")", R"("chosen":"b.icc","decision":"none")" }, 0, true, nullptr },
        { nullptr, { R"("chosen":"a.icc","decision":"askKeepMine","windowsProfile":"b.icc")" }, 0, true, [] { F::def[0] = "b.icc"; } },   // switched by hand after the pick
        { R"({"screen":"p1","switchBack":true})", { R"("chosen":"a.icc","decision":"none","windowsProfile":"b.icc")" }, 0, true, nullptr },
        { R"({"screen":"p1","keep":true})", { R"("chosen":"b.icc","decision":"pinned")" }, 0, true, nullptr },
        { R"({"screen":"p2","profile":""})", { R"("chosen":"b.icc","decision":"pinned")", R"("chosen":"","decision":"none")" }, 0, true, nullptr },
        { R"({"screen":"p3","profile":"a.icc"})", { "badValue" }, 0, true, nullptr }, { R"({"screen":"gone","profile":"a.icc"})", { "badValue" }, 0, true, nullptr },
        { R"({"screen":"p1","profile":"none.icc"})", { "badValue" }, 0, true, nullptr }, { R"({"screen":"p1"})", { "badArgs" }, 0, false, nullptr },
        { R"({"screen":"p1","profile":"a.icc","keep":true})", { "badArgs" }, 0, false, nullptr }, { R"({"mode":"on"})", { "badValue" }, 0, false, nullptr },
        { R"({"screen":"p1","profile":"a.icc"})", { R"("chosen":"b.icc")", R"("error":"busy")" }, 0, true, [] { F::busy = true; } },
        { R"({"mode":"player"})", { R"("mode":"player")", R"("error":null)" }, 0, true, [] { F::busy = false; } },
        { R"({"giveBack":true})", { R"("mode":"off")", R"("state":"done","failedScreens":[])" }, 1, false, nullptr },
        { nullptr, { R"("mode":"off")", R"("profiles":[],"chosen":"b.icc","decision":"none","windowsProfile":"","blocked":null)", R"("saved":false,"state":"idle")" }, 0, false, nullptr },   // Off asks nothing about colour
        { R"({"screen":"p1","profile":"a.icc"})", { "badValue" }, 0, false, nullptr },
        { R"({"giveBack":true})", { R"("saved":true,"state":"partial","failedScreens":["p9"])" }, 1, false, [] { hdr::PinStore st; hdr::PinRecord r{ "p9" }; r.snapshotTaken = true; st.records = { r }; F::disk = hdr::SaveStore(st); F::fails = true; } },
        { R"({"mode":"everywhere"})", { R"("mode":"everywhere")", R"("error":"reset")" }, 0, true, [] { F::disk = "junk"; } },
        { R"({"screen":"p1","profile":"a.icc"})", { R"("chosen":"a.icc")", R"("error":"reset")" }, 0, true, nullptr },
        { nullptr, { R"("chosen":"a.icc")", R"("error":null)" }, 0, true, nullptr },
    };
    for (const PinRow& r : pins) {
        if (r.before) r.before();
        F::asked = F::given = 0;
        const std::string got = app::Serve(kPins, r.args ? std::string(R"([{"v":1,"name":"hdrpin.change","args":)") + r.args + "}]" : R"([{"v":1,"name":"hdrpin.read"}])");
        bool ok = F::given == r.given && (F::asked != 0) == r.colour;
        for (const auto& p : r.parts) ok &= got.find(p) != std::string::npos;
        logic_test::Report(lt_counts_, ok, r.args ? r.args : "read", __FILE__, __LINE__, "(reply " + got + ", asked " + std::to_string(F::asked) + ")");
    }
    {   // S20 (F-b, user card 12-14): a rejected user policy file is listed as "<name> (not loaded)"; the row's tooltip says why and which
        // preset Auto runs; S21 (card 12-14 01:2x): why in plain words, the exact sentence both hosts tip (MenuTip = the page's text).
        // S28: policy.read answers the same set: the menus' order, a user preset with its policy, the rejected one with its reason, the
        // unlisted built-in after (the user preset = visuals' parsed policy under its own id, written by the one formatter)
        const policy::Set b = policy::Build({}); policy::Policy mine = policy::Find(b, "visuals")->order.policy;
        mine.id = "s28-mine"; mine.name = "S28 mine"; mine.readOnly = false; mine.menuOrder.reset();
        policy::Install(policy::Build({ { "bad", "{}" }, { "s28-mine", policy::format(mine) } }));
        const std::string list = Ask(R"([{"v":1,"name":"settings.read"}])"), tip = policy::MenuTip(policy::Menu()), pol = Ask(R"([{"v":1,"name":"policy.read"}])");
        policy::Install(policy::Build({}));
        std::string why; size_t at = 0;
        for (const auto& [what, part] : { std::pair<const char*, const char*>{ "default", R"("default":"visuals","presets":[{"id":"visuals","name":"Prefer visuals","user":false,"listed":true,"policy":{)" },
                 { "smoothness", R"({"id":"smoothness","name":"Prefer smoothness","user":false,"listed":true,"policy":{)" },
                 { "s28-mine", R"({"id":"s28-mine","name":"S28 mine","user":true,"listed":true,"policy":{)" },
                 { "bad", R"x({"id":"bad","name":"bad","user":true,"listed":true,"err":"The value 'format' must be a whole number (0 or more)","label":"bad (not loaded)","tip":"bad: this preset)x" },
                 { "auto-all", R"({"id":"auto-all","name":"Let Auto decide everything","user":false,"listed":false,"policy":{)" } }) {
            const size_t f = pol.find(part, at); if (f == std::string::npos) why += std::string(" ") + what + " missing"; else at = f;
        }
        std::printf("  app_bridge: S28 policy.read:%s\n", why.empty() ? " ok" : (" BAD" + why).c_str());
        CHECK(why.empty() && pol.starts_with(R"({"v":1,"ok":true,"data":{"types":{)"));
        const std::string want = "bad: this preset could not be loaded, so Auto uses Prefer visuals until it is fixed. What failed: The value 'format' must be a whole number (0 or more).";
        const bool S21_tip = list.find("\"bad\":\"bad (not loaded)\"") != std::string::npos && tip == want && list.find(want) != std::string::npos;
        std::printf("  app_bridge: S21 tip: %s\n", tip.c_str());
        CHECK(S21_tip);
    }
    {   // S32: the one writer (policy_files.h Save / Remove) through its two requests, on a data root of its own; each row starts from its
        // own folder. A refusal carries the loader's sentence and leaves the folder as it was; no row installs a set (the loader judges)
        namespace fs = std::filesystem;
        const std::wstring dataWas = EnvW(L"PUSHMPC_DATA_DIR");
        const fs::path root = fs::temp_directory_path() / ("pm-s32-" + std::to_string(GetCurrentProcessId())), user = root / "policy" / "user";
        _wputenv_s(L"PUSHMPC_DATA_DIR", root.wstring().c_str());
        const policy::Set b = policy::Build({});
        const auto copy = [&](const std::string& id, bool readOnly = false, const char* name = nullptr) {   // visuals' policy under its own id, unlisted (S28-1 lists it)
            policy::Policy p = policy::Find(b, "visuals")->order.policy; p.id = p.name = id; if (name) p.name = name; p.readOnly = readOnly; p.menuOrder.reset(); p.listed = false;
            return policy::format(p); };
        const auto save = [](const std::string& bytes, const char* was = nullptr) {
            return R"([{"v":1,"name":"policy.save","args":{"policy":)" + app::Text(bytes) + (was ? std::string(",\"was\":") + app::Text(was) : "") + "}}]"; };
        const auto done = [](const char* id, const char* err) { return std::string(R"({"v":1,"ok":true,"data":{"id":")") + id + "\",\"error\":" + (err ? app::Text(err) : "null") + "}}"; };
        const std::string idRule = "The value 'id' must be at most 64 letters, digits or '-'", devRule = "The value 'id' must not be a name Windows keeps for a device (con, prn, aux, nul, com1-9, lpt1-9)";
        struct Row { const char* name; const char* seed; std::string message, reply; const char* after; const char* loads; };
        const Row rows[] = {
            { "save: new", nullptr, save(copy("s32-a")), done("s32-a", nullptr), "s32-a.json", "s32-a" },
            { "save: parser", "s32-a", save("{}"), done("", "The value 'format' must be a whole number (0 or more)"), "s32-a.json", nullptr },
            { "save: bad id", "s32-a", save(copy("a_b")), done("a_b", idRule.c_str()), "s32-a.json", nullptr },
            { "save: read-only", nullptr, save(copy("s32-r", true)), done("s32-r", "a user policy is not read-only"), "", nullptr },
            { "save: built-in id", nullptr, save(copy("visuals")), done("visuals", "the id of a policy already loaded"), "", nullptr },
            { "save: rename", "s32-a", save(copy("s32-b"), "s32-a"), done("s32-b", nullptr), "s32-b.json", "s32-b" },
            { "save: replace", "s32-a", save(copy("s32-a")), done("s32-a", nullptr), "s32-a.json", "s32-a" },   // S33: the seed's other name is replaced
            { "save: device name", "s32-a", save(copy("Nul")), done("Nul", devRule.c_str()), "s32-a.json", nullptr },
            { "save: write fails", "s32-w.json/x", save(copy("s32-w")), done("s32-w", "the preset could not be written"), "s32-w.json", nullptr },   // its file name is a folder
            { "save: no policy", "s32-a", R"([{"v":1,"name":"policy.save","args":{"was":"s32-a"}}])", Err(app::kBadArgs), "s32-a.json", nullptr },
            { "remove", "s32-a", R"([{"v":1,"name":"policy.remove","args":{"id":"S32-A"}}])", done("S32-A", nullptr), "", nullptr },
            { "remove: unknown", "s32-a", R"([{"v":1,"name":"policy.remove","args":{"id":"visuals"}}])", done("visuals", "there is no user preset \"visuals\""), "s32-a.json", nullptr },
        };
        const uint32_t sets = policy::Reg().n;
        for (const Row& r : rows) {
            std::error_code ec; fs::remove_all(root, ec); fs::create_directories(user, ec);
            if (r.seed) { const fs::path s = user / (std::string(r.seed) + ".json"); fs::create_directories(s.parent_path(), ec); std::ofstream(s, std::ios::binary) << copy(r.seed, false, "seed"); }
            const std::string got = Ask(r.message);
            std::string after; for (const auto& f : fs::directory_iterator(user, ec)) after += (after.empty() ? "" : " ") + f.path().filename().string();
            std::string kept; if (r.loads) { std::ifstream in(user / (std::string(r.loads) + ".json"), std::ios::binary); std::stringstream t; t << in.rdbuf(); kept = t.str(); }
            const policy::Set now = policy::Build(policy_files::Scan((root / "policy").wstring()));
            const policy::Entry* e = r.loads ? policy::Find(now, r.loads) : nullptr;
            const bool ok = got == r.reply && after == r.after && policy::Reg().n == sets && (!r.loads || (kept == copy(r.loads) && e && e->user && e->err.empty() && e->listed));
            logic_test::Report(lt_counts_, ok, r.name, __FILE__, __LINE__, "(reply " + got.substr(0, 160) + ", folder [" + after + "])");
        }
        {   // S33: no data root (DataPath empty): both refuse, nothing lands under the working folder
            std::error_code ec; const fs::path stray = fs::path("user") / "s32-e.json";
            const std::string s = policy_files::Save(L"", copy("s32-e")).err, rm = policy_files::Remove(L"", "s32-e");
            const bool landed = fs::exists(stray, ec); if (landed) fs::remove(stray, ec);
            logic_test::Report(lt_counts_, s == policy_files::kNoRoot && rm == policy_files::kNoRoot && !landed, "save: no data folder", __FILE__, __LINE__, "(reply " + s + " | " + rm + ", landed " + std::to_string(landed) + ")");
        }
        {   // S33: a reader that already bound the folder sees a saved preset at its next load (Bind's signature moved), no restart
            std::error_code ec; fs::remove_all(root, ec); fs::create_directories(user, ec);
            const auto has = [&] { return Ask(R"([{"v":1,"name":"policy.read"}])").find("{\"id\":\"s33-live\"") != std::string::npos; };
            const bool before = has(); const std::string got = Ask(save(copy("s33-live"))); const bool after = has();
            logic_test::Report(lt_counts_, !before && got == done("s33-live", nullptr) && after, "save: live pick-up", __FILE__, __LINE__, "(reply " + got.substr(0, 160) + ", before " + std::to_string(before) + " after " + std::to_string(after) + ")");
        }
        _wputenv_s(L"PUSHMPC_DATA_DIR", dataWas.c_str());
        std::error_code ec; fs::remove_all(root, ec);
    }
    int bad = 0, n = 0;
    const std::string read = Ask(R"([{"v":1,"name":"settings.read"}])");
    for (int i = 0; i < settings::kCount; ++i) {   // a stored row: on the page = read and written; else neither (the store stays)
        const settings::Desc& d = settings::kTable[i];
        if (!stored::Stored(d)) continue;
        const bool listed = read.find("{\"key\":" + app::Text(d.key) + ",") != std::string::npos;
        const Settings was = LoadSettings();
        if (!d.page) { const bool ok = !listed && Write(d.key, d.def) == Err(app::kUnknownSetting) && LoadSettings() == was; if (!ok) std::printf("  %s: off the page, read or written\n", d.key); bad += !ok; continue; }
        if (!listed) { std::printf("  %s: on the page, not read\n", d.key); ++bad; }
        std::vector<std::pair<std::string, std::string>> vals;   // asked, then read back
        for (int w = 0; w < d.nWords; ++w) vals.push_back({ d.words[w].word, d.words[w].means ? d.words[w].means : d.words[w].word });
        if (d.ranged) for (double v : { d.lo, d.hi }) vals.push_back({ std::format("{}", v), std::format("{}", v) });
        for (auto& [ask, back] : vals) {
            const std::string r = Write(d.key, ask);
            Settings s = LoadSettings(); std::string stored;
            settings::Visit(s, i, [&](auto& m) { stored = app::WordOf(d, m); });
            const bool ok = r.find("\"ok\":true") != std::string::npos && (stored == back || (back.empty() && stored == d.def));
            if (!ok) std::printf("  %s=%s: stored %s, reply %s\n", d.key, ask.c_str(), stored.c_str(), r.c_str());
            bad += !ok; ++n;
        }
    }
    CHECK_EQ(bad, 0);
    CHECK(n > settings::kCount);
    {   // the page applies one row while the app writes another: A = the page, stopped inside its change; B = the app
        HANDLE in = CreateEventW(nullptr, FALSE, FALSE, nullptr), out = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        Settings both = LoadSettings();
        const auto hold = [&](int deband) { return std::thread([=] { UpdateSettings([=](Settings& s) { s.deband = deband; SetEvent(in); WaitForSingleObject(out, INFINITE); }); }); };
        for (const bool late : { false, true }) {   // late = A finishes while B waits: both rows stay; else B gives up: busy, its row stays as it was
            both.deband = late ? kOff : 1;
            std::thread a = hold(both.deband);
            WaitForSingleObject(in, INFINITE);
            std::string reply;
            std::thread b([&] { reply = Write("Osd", late ? "Brief" : "Off"); });
            if (late) { both.osd = OsdMode::Brief; WaitForSingleObject(b.native_handle(), 200); } else b.join();   // 200 ms: time for a B that does not wait to be done first
            SetEvent(out); a.join(); if (late) b.join();
            CHECK(late ? reply.find("\"changed\":true") != std::string::npos : reply == Err(app::kBusy));
            CHECK_EQ(settings::Diffs(LoadSettings(), both), 0);
        }
        CloseHandle(in); CloseHandle(out);
    }
}

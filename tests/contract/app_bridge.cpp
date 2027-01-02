// Module "app_bridge": the companion app's message bridge (app/host/bridge.h + the real request table, requests.h) over the
// real settings store on a scratch registry root. One table: the page's message -> the reply (a whole text, or a part that
// must be in it) and the one stored setting it may change; every other row must leave the store as it was. Then every
// word of every page row (a row off the page is neither read nor written) goes through the bridge and comes back from the store's own reader. The HDR calibration requests
// run the same way on a made-up PC: what the page sends -> parts of the new model, and how often the OS was asked or written.
#include "logic_test.h"
#include "../row_table.h"
#include <thread>
#include "app/host/requests.h"
#include "platform/store/own_root.h"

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
struct FakeComponents {   // an Intel Arc PC, its records in the module's own folder; a start is only noted
    static inline std::filesystem::path root; static inline std::string started; static inline bool there = true;
    static std::filesystem::path Root() { return root; }
    static std::filesystem::path Pins() { return root / components::kPinsFolder / components::kPinsFile; }
    static std::filesystem::path Program() { return root / "engine"; }
    static components::Facts Facts() { components::Facts f; components::AdapterFacts(L"8086:56A0:Intel(R) \"Arc(TM) A770 Graphics\\", f); f.unlocksOff = { "HelixFg", "x --save" }; return f; }
    static inline std::vector<app::RunText> runs;
    static std::vector<app::RunText> Runs() { return runs; }
    static bool Start(const std::vector<std::string>& words, const std::string& op, const std::string& id) { started = CommandLine(words); if (there) runs = { { op, id, true, "" } }; return there; }
    static inline int stops = 0;
    static bool Stop(const std::string& id) { ++stops; return !runs.empty() && runs[0].id == id; }
};
constexpr app::Request kComponents[] = { { "components.list", app::ComponentsList<FakeComponents> }, { "components.plan", app::ComponentsPlan<FakeComponents> },
    { "components.run", app::ComponentsRun<FakeComponents> }, { "components.provision", app::ComponentsProvision<FakeComponents> }, { "components.work", app::ComponentsWork<FakeComponents> },
    { "components.newest", app::ComponentsNewest<FakeComponents> }, { "components.stop", app::ComponentsStop<FakeComponents> } };
struct FakePlayers : FakeComponents {   // a PC with one player, its browser only noted
    struct One : players::Pc {
        std::vector<std::filesystem::path> Files(const players::Row& r) const override { return !strcmp(r.player, "vlc") ? std::vector<std::filesystem::path>{ "x/vlc.exe" } : std::vector<std::filesystem::path>{}; }
        std::string Version(const std::filesystem::path&) const override { return "3.0"; }
        std::vector<std::string> Running() const override { return { "vlc" }; }
        bool Entry(const std::string&, const std::string&, int) const override { return false; } };
    static inline std::string opened;
    static const players::Pc& Pc() { static const One one; return one; }
    static bool Open(const char* address) { opened = address; return there; }
};
constexpr app::Request kPlayers[] = { { "players.list", app::PlayersList<FakePlayers> }, { "players.connect", app::PlayersRun<FakePlayers, players::Act::Connect> }, { "players.repair", app::PlayersRun<FakePlayers, players::Act::Repair> },
    { "players.disconnect", app::PlayersRun<FakePlayers, players::Act::Disconnect> }, { "players.install", app::PlayersInstall<FakePlayers> }, { "players.homepage", app::PlayersHomepage<FakePlayers> } };
// an AMD PC with one player; the engine's own store, the row's action on this PC
struct FakeVrr {
    struct One : vrr::Writer {
        bool on = false, gated = false; int seen = 0;
        int State(const vrr::Programs&) override { return on; }
        vrr::Did On(const vrr::Programs&, bool) override { ++seen; if (gated) return { true, L"left \"alone\"", L"", { L"vlc.exe" } }; on = true; return { true, L"is on" }; }
        vrr::Did Allow(const vrr::Programs&) override { gated = false; return On({}, true); }
        vrr::Did Off() override { on = false; return { false, L"not back" }; }
        bool Holds() override { return on; }
    };
    static inline One one;
    vrr::SwitchPc pc = { [] { return vrr::kVenAmd; }, [](const std::string& id) -> vrr::Writer* { return id == "windows" ? &one : nullptr; }, [] { return vrr::Programs{ { L"vlc.exe", L"C:\\v\\vlc.exe" } }; } };
};
constexpr app::Request kVrr[] = { { "vrr.read", app::VrrRead<FakeVrr> }, { "vrr.allow", app::VrrAllow<FakeVrr> }, { "settings.write", app::SettingsWrite<app::Store, app::VrrActs<FakeVrr>> }, { "help.defaults", app::HelpDefaults<app::Store, app::VrrActs<FakeVrr>> } };
constexpr app::Request kUpdates[] = { { "updates.read", app::UpdatesRead<FakeComponents> } };
// Linux and macOS: the same tab over the engine's own program
constexpr app::Request kOwnUpdates[] = { { "updates.read", app::OwnUpdatesRead<FakeComponents> }, { "updates.check", app::OwnUpdatesRun<FakeComponents, true> }, { "updates.install", app::OwnUpdatesRun<FakeComponents, false> } };
constexpr app::Request kPins[] = { { "hdrpin.read", app::HdrPinRead<app::Store, FakePins> }, { "hdrpin.change", app::HdrPinChange<app::Store, FakePins> } };
}  // namespace

LOGIC_MODULE(app_bridge) {
    test::OwnRoot scratch(L"app");   // never the real settings
    CHECK(test::OwnRoot::Holds(L"app") && SettingsKey() == scratch.root);
    if (SettingsKey() != scratch.root) return;
    SetRoot(L"Software\\a-root-of-tests"); CHECK(ScopedName(L"n") == L"n-f7114c20"); SetRoot(scratch.root);   // the same name as Setup's Get-PmScopedName (scripts/pm_names.ps1) gives
    // the player's measured GPU: none = the adapter read's seed; saved = read back whole, shown by settings.read, kept by a settings save
    const auto gpuOf = [] { const std::string r = Ask(R"([{"v":1,"name":"settings.read"}])"); return r.substr(r.find(R"("gpu":)")); };
    CHECK(!LoadMeasuredGpu() && gpuOf().ends_with(R"(,"measured":false}}})"));
    const std::string unmeasured = Ask(R"([{"v":1,"name":"policy.read"}])");
    const MeasuredGpu mg{ 3, 0x5u, 0xFFFFFFFFu, 0x123456789ull, L"GPU \"x\" 1 2 ;\tend " };
    CHECK(SaveMeasuredGpu(mg) && UpdateSettings([](Settings& s) { s.osd = OsdMode::Off; }) == StoreSave::Ok);
    const std::optional<MeasuredGpu> back = LoadMeasuredGpu();
    CHECK(back && back->family == mg.family && back->available == mg.available && back->hardware == mg.hardware && back->luid == mg.luid && back->name == mg.name);
    CHECK(gpuOf().ends_with(R"(,"family":3,"measured":true}}})"));
    {   // F56: policy.read sends what this PC runs once a player measured the GPU (0x5: VFG and PushFlow, no DLSS-G): per choice type the
        // providers whose capability bit is on (logic/auto/provider_caps.h); unmeasured: every type with its full list, exactly the dev
        // fixture app/ui/dev/host-state.json (the gallery's and the page boot's host state; B07-6, B07-10); a difference prints the host's
        const std::string pol = Ask(R"([{"v":1,"name":"policy.read"}])");
        std::string why, fix;
        for (const char* part : { R"("fg.method":["nvidia.vfg","push.flow","veyra.rife","push.portable"],)", R"("motion.source":["push.motion-same","push.motion-fastest","amd.fidelityfx"])",
                                  R"("hud.lock":["pushfps.hudlock","veyra.hudlock","veyra.hudlock-dynamic"])", R"("facts":{"family":"kRtx30"}})" })
            if (pol.find(part) == std::string::npos) why += std::string(" missing ") + part;
        std::getline(std::ifstream(rows::Table("host-state.json")), fix);
        if (fix.empty() || unmeasured.find(R"("state":)" + fix + "}") == std::string::npos)
            why += " unmeasured is not host-state.json; the host sends " + unmeasured.substr(unmeasured.find(R"("state":)") + 8);
        std::printf("  app_bridge: F56 levels:%s\n", why.empty() ? " ok" : (" BAD" + why).c_str());
        CHECK(why.empty());
    }
    Settings want;
    want.osd = OsdMode::Always;
    CHECK(UpdateSettings([&](Settings& s) { s = want; }) == StoreSave::Ok);   // the seeded value
    int kept = 1;   // a store that does not keep the value as given: refused, and put back
    CHECK(UpdateStored(L"pm-test-kept", [&] { return kept; }, [&](int v) { kept = v > 5 ? 5 : v; return true; }, [](int& v) { v = 9; }) == StoreSave::Failed && kept == 1);
    struct Row { std::string message, reply; void (*change)(Settings&); };
    const Row rows[] = {
        { R"([{"v":1,"name":"requests.list"}])", R"("data":["settings.read","settings.write",)", nullptr },
        { R"([{"v":1,"name":"settings.read"}])", R"("key":"Osd","label":)", nullptr },
        { R"([{"v":1,"name":"settings.read","args":{}}])", R"("value":"Always","default":"Brief","words":["Off","Brief","Always"]})", nullptr },
        { R"([{"v":1,"name":"settings.read"}])", R"("value":"Off","default":"Off","words":["Off","On"]})", nullptr },   // a yes / no row (the frame log) in words
        { R"([{"v":1,"name":"settings.read"}])", R"("shut":"Not released yet: it stays off until it has been tried on a TV."})", nullptr },   // a row that does nothing yet says so (HDR10+ Gaming)
        { R"([{"v":1,"name":"settings.read"}])", R"("words":["Auto","Low","Medium","High"])", nullptr },   // B07-4: the page's item order (FgQuality's pageItems)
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
        // a number in range, but not written plainly
        { R"([{"v":1,"name":"settings.write","args":{"key":"GrainStrength","value":" 1"}}])", Err(app::kBadValue), nullptr }, { R"([{"v":1,"name":"settings.write","args":{"key":"GrainStrength","value":"+1"}}])", Err(app::kBadValue), nullptr },
        { R"([{"v":1,"name":"settings.write","args":{"key":"GrainStrength","value":"0x1"}}])", Err(app::kBadValue), nullptr }, { R"([{"v":1,"name":"settings.write","args":{"key":"GrainStrength","value":"1 "}}])", Err(app::kBadValue), nullptr },
        // a text row with a list: the ids are its words, each with its name; a listed id is stored, the table's word takes it back
        { R"([{"v":1,"name":"settings.read"}])", R"("cunny-8x32":"CuNNy 8x32")", nullptr },
        { R"([{"v":1,"name":"settings.write","args":{"key":"AnimeModel","value":"cunny-8x32"}}])", R"("value":"cunny-8x32","changed":true)", [](Settings& s) { s.animeModel = L"cunny-8x32"; } },
        { R"([{"v":1,"name":"settings.write","args":{"key":"AreaList","value":"10,20.5,30,40;TopRight"}}])", R"("value":"10,20.5,30,40;TopRight","changed":true)", [](Settings& s) { s.areaList = "10,20.5,30,40;TopRight"; } },
        { R"([{"v":1,"name":"settings.write","args":{"key":"AreaList","value":"90,0,20,15"}}])", Err(app::kBadValue), nullptr },   // what no engine reads is not stored
        { R"([{"v":1,"name":"settings.write","args":{"key":"AreaList","value":"TopLeft;TopLeft;TopLeft;TopLeft;TopLeft"}}])", Err(app::kBadValue), nullptr },
        { R"([{"v":1,"name":"settings.write","args":{"key":"AreaList","value":""}}])", R"("value":"","changed":true)", [](Settings& s) { s.areaList.clear(); } },
        { R"([{"v":1,"name":"settings.write","args":{"key":"AnimeModel","value":"Auto"}}])", R"("value":"Auto","changed":true)", [](Settings& s) { s.animeModel.clear(); } },
    };
    for (const Row& r : rows) {
        const std::string got = Ask(r.message);
        if (r.change) r.change(want);
        const bool whole = r.reply.starts_with("{\"v\"");
        logic_test::Report(lt_counts_, whole ? got == r.reply : got.find(r.reply) != std::string::npos, r.message.c_str(), __FILE__, __LINE__, "(reply " + got.substr(0, 200) + ")");
        logic_test::Report(lt_counts_, LoadSettings() == want, r.message.c_str(), __FILE__, __LINE__, "(the store changed, or did not)");
    }
    {   // a system whose engines do not take a row leaves it out, but for one that says why it is not there: Neural Rendering off Windows, greyed. On Windows nothing is added
        const auto more = [](unsigned here) { std::string t; for (const settings::Desc& d : settings::kTable) if (app::Drawn(d, here) && !app::OnPage(d, here)) t += std::string(d.key) + (*app::Still(d, here) ? " " : " without a word "); return t; };
        const std::string apple = more(settings::kEngine_portable), posix = more(settings::kEngine_portable | settings::kEngine_nvidia_vfx), windows = more(~0u);
        std::printf("  app_bridge: greyed off Windows: %s\n", posix.c_str());
        CHECK(posix == "NeuralRendering " && apple == posix && windows.empty());
        CHECK(std::all_of(std::begin(settings::kTable), std::end(settings::kTable), [](const settings::Desc& d) { return !app::OnPage(d, ~0u) || app::Still(d, ~0u) == d.shut; }));
    }
    {   // CM6: the component requests over the engine's own store: the list holds every row of this system, a removed one too; a plan with choices is the
        // engine's and writes nothing; a start hands the engine's own words to the updater, anything else is refused before it
        FakeComponents::root = std::filesystem::path(scratch.data) / "components-fixture";
        components::State st; CHECK(components::UserChoices("xess=removed", st) && components::Save(FakeComponents::root, st));
        const auto file = [&] { bool there = false; return components::ReadText(FakeComponents::root / components::kStateFile, there); };
        const auto ask = [](const char* name, const char* args) { return app::Serve(kComponents, std::string(R"([{"v":1,"name":"components.)") + name + R"(","args":)" + args + "}]"); };
        std::filesystem::create_directories(FakeComponents::root / "runtime");
        const auto vendor = [](const char* v) { std::ofstream(FakeComponents::root / "runtime" / "manifest.txt", std::ios::binary) << "component=runtime\r\nvendor=" << v << "\r\n"; };
        vendor("AMD");
        const std::string before = file(), list = ask("list", "{}");
        JValue v; std::string err, bad;
        const JValue* rows = JsonParse(list, v, err) && v.get("data") ? v.get("data")->get("rows") : nullptr;
        std::string removed; if (rows) for (const JValue& r : rows->a) if (r.str("status") == "removed") removed += r.str("id") + "/" + r.str("by") + "/" + r.str("wanted") + "/" + r.str("why");
        if (!rows || rows->a.size() != size_t(std::count_if(std::begin(components::kCatalogue), std::end(components::kCatalogue), [](const components::Item& i) { return components::CatalogueIndex(i.id) == &i - components::kCatalogue; }))) bad += " list: not every row of this system";
        if (removed != "xess/user/false/removed by the user") bad += " list skips removed rows: got '" + removed + "'";
        if (!v.get("data") || !v.get("data")->get("newest")) bad += " list: newest is missing";
        components::State with; components::UserChoices("xess=removed,artcnn=removed", with);
        const components::Facts f = FakeComponents::Facts();
        if (ask("plan", R"({"choices":{"artcnn":"removed"}})") != R"({"v":1,"ok":true,"data":)" + components::PlanJson(f, components::PlanProvision(f, with)) + "}") bad += " plan is not the engine's";
        if (file() != before) bad += " a plan wrote the records";
        struct Start { const char *name, *args, *reply, *verb; };
        for (const Start& s : { Start{ "run", R"({"op":"repair","id":"artcnn"})", "started", "run --op repair --id artcnn" }, Start{ "run", R"({"op":"uninstall","id":"helixsr-common","withDependants":true})", "started", "run --op uninstall --id helixsr-common --with-dependants" },
                 Start{ "provision", R"({"choices":{"cunny":"auto"}})", "started", "provision --gpu \"8086:56A0:Intel(R) Arc(TM) A770 Graphics\" --unlocks-off HelixFg --user cunny=auto" }, Start{ "provision", "{}", "started", "provision --gpu \"8086:56A0:Intel(R) Arc(TM) A770 Graphics\" --unlocks-off HelixFg" }, Start{ "run", R"({"op":"format","id":"artcnn"})", app::kBadArgs, "" },
                 Start{ "run", R"({"op":"repair","id":"artcnn --install-dir x"})", app::kBadArgs, "" }, Start{ "plan", R"({"choices":{"nope":"removed"}})", app::kBadArgs, "" }, Start{ "provision", R"({"choices":{"cunny":"auto --save"}})", app::kBadArgs, "" },
                 Start{ "newest", R"({"do":"look"})", "started", "newest --look" }, Start{ "newest", R"({"do":"takeAll"})", "started", "newest" }, Start{ "newest", R"({"do":"take","id":"artcnn"})", "started", "newest --ids artcnn" }, Start{ "newest", R"({"do":"put","id":"artcnn"})", "started", "newest --put --ids artcnn" },
                 Start{ "newest", R"({"do":"keep","id":"artcnn"})", "started", "keep --id artcnn" }, Start{ "newest", R"({"do":"follow","id":"artcnn"})", "started", "keep --off --id artcnn" }, Start{ "newest", R"({"do":"tested"})", "started", "tested" }, Start{ "newest", R"({"do":"newer"})", "started", "tested --off" },
                 Start{ "newest", R"({"do":"take"})", app::kBadArgs, "" }, Start{ "newest", R"({"do":"look","id":"artcnn"})", app::kBadArgs, "" }, Start{ "newest", R"({"do":"keep","id":"artcnn --off"})", app::kBadArgs, "" }, Start{ "newest", R"({"do":"run"})", app::kBadArgs, "" } }) {
            FakeComponents::started.clear(); const std::string got = ask(s.name, s.args);
            if (got.find(std::string("\"") + s.reply + "\"") == std::string::npos || FakeComponents::started != s.verb) bad += std::string(" ") + s.name + s.args + ": " + got + " started '" + FakeComponents::started + "'";
        }
        vendor("NVIDIA --install-dir C:\\x"); FakeComponents::started.clear(); ask("provision", "{}");   // a manifest line that carries a second option
        if (FakeComponents::started != "provision --gpu \"8086:56A0:Intel(R) Arc(TM) A770 Graphics\" --unlocks-off HelixFg") bad += " a word from a file is no option: started '" + FakeComponents::started + "'";
        // a run as the page sees it: nothing said yet, files coming (a half-written line waits), a refusal that leaves no record, a text that is no answer
        ask("run", R"({"op":"install","id":"artcnn"})");
        struct Work { const char* text; bool running; const char* want; const char *op = "install", *id = "artcnn"; };
        for (const Work& w : { Work{ "", true, R"("running":true,"done":0,"last":null,"code":-1,"stop":false,"at":"","loaded":0,"total":0)" },
                 Work{ "{\"step\": \"keep\", \"id\": \"artcnn\"}\r\n{\"step\": \"got\", \"id\": \"artcnn\"}\r\n{\"step\": \"got\", \"id\": \"onnxruntime\"}\r\n{\"st", true, R"("running":true,"done":2,"last":{"step": "got", "id": "onnxruntime"},"code":-1,"stop":false,"at":"onnxruntime","loaded":0,"total":0)" },
                 Work{ "{\"step\": \"load\", \"id\": \"artcnn\", \"done\": 5, \"total\": 5000000000}\r\n", true, R"("running":true,"done":0,"last":{"step": "load", "id": "artcnn", "done": 5, "total": 5000000000},"code":-1,"stop":true,"at":"artcnn","loaded":5,"total":5000000000)" },
                 Work{ "", true, R"("running":true,"done":0,"last":null,"code":-1,"stop":true,"at":"","loaded":0,"total":0)", "look", app::kAllParts }, Work{ "", true, R"("running":true,"done":0,"last":null,"code":-1,"stop":false,"at":"","loaded":0,"total":0)", "tested", app::kAllParts },
                 Work{ "{\"step\": \"load\", \"id\": \"plexnative\", \"done\": 1, \"total\": 2}\r\n", true, R"("running":true,"done":0,"last":{"step": "load", "id": "plexnative", "done": 1, "total": 2},"code":-1,"stop":false,"at":"plexnative","loaded":1,"total":2)", "install", "plexnative" },
                 Work{ "{\"op\": \"install\", \"ok\": false, \"inUse\": true, \"why\": \"in use by mpv.exe\"}\r\n", false, R"("running":false,"done":0,"last":{"op": "install", "ok": false, "inUse": true, "why": "in use by mpv.exe"},"code":2,"stop":false,"at":"","loaded":0,"total":0)" },
                 Work{ "{\"step\": \"got\", \"id\": \"artcnn\"}\r\n{\"step\": \"look\"}\r\n", true, R"("running":true,"done":1,"last":{"step": "look"},"code":-1,"stop":false,"at":"artcnn","loaded":0,"total":0,"looks":true)" },
                 Work{ "no pin data: C:\\x\r\n", false, R"("running":false,"done":0,"last":{"ok":false,"why":"no pin data: C:\\x"},"code":2,"stop":false,"at":"","loaded":0,"total":0)" } }) {
            FakeComponents::runs = { { w.op, w.id, w.running, w.text, w.running ? -1 : 2, true } };
            if (const std::string got = ask("work", "{}"); got != std::string(R"({"v":1,"ok":true,"data":{"runs":[{"op":")") + w.op + R"(","id":")" + w.id + "\"," + w.want + "}]}}") bad += " work: got " + got;
        }
        // stop is asked of the run as it is now: one that loads ends; a part one of Setup's steps sets up never, alone or within a run about every part; nor one that moves files, or is not there
        struct Halt { const char *op, *id, *text, *ask; bool may; };
        for (const Halt& k : { Halt{ "install", "artcnn", R"({"step": "load", "id": "artcnn", "done": 1, "total": 2})", "artcnn", true }, Halt{ "install", "artcnn", R"({"step": "load", "id": "artcnn", "done": 1, "total": 2})", "cunny", false },
                 Halt{ "install", "artcnn", R"({"step": "got", "id": "artcnn"})", "artcnn", false }, Halt{ "install", "plexnative", R"({"step": "load", "id": "plexnative", "done": 1, "total": 2})", "plexnative", false },
                 Halt{ "provision", app::kAllParts, R"({"step": "load", "id": "xess", "done": 1, "total": 2})", app::kAllParts, true }, Halt{ "provision", app::kAllParts, R"({"step": "load", "id": "plexnative", "done": 1, "total": 2})", app::kAllParts, false } }) {
            FakeComponents::runs = { { k.op, k.id, true, std::string(k.text) + "\n", -1, true } }; FakeComponents::stops = 0;
            const std::string got = ask("stop", (std::string(R"({"id":")") + k.ask + "\"}").c_str());
            if (got != std::string(R"({"v":1,"ok":true,"data":{"stopping":)") + (k.may ? "true}}" : "false}}") || FakeComponents::stops != int(k.may)) bad += std::string(" stop ") + k.op + " " + k.text + ": got " + got + ", the host was asked " + std::to_string(FakeComponents::stops);
        }
        // a whole set-up has no part's name: the parts finished so far are counted, its own last line is its result
        FakeComponents::runs.clear(); ask("provision", "{}"); FakeComponents::runs[0].running = false;
        FakeComponents::runs[0].text = "{\"step\": \"got\", \"id\": \"artcnn\"}\n{\"op\": \"repair\", \"id\": \"artcnn\", \"ok\": true}\n{\"op\": \"repair\", \"id\": \"xess\", \"ok\": false}\n" + components::RunJson("provision", { "artcnn" }, { "xess" }, {}) + "\n";
        if (const std::string got = ask("work", "{}"); got.find(R"({"op":"provision","id":"*","running":false,"done":2,"last":{"op": "provision", "ok": false, "done": ["artcnn"], "failed": ["xess"], "inUse": []},)") == std::string::npos) bad += " a whole run: got " + got;
        FakeComponents::there = false; if (ask("run", R"({"op":"repair","id":"artcnn"})") != Err(app::kNotStarted)) bad += " no updater: not refused";
        logic_test::Report(lt_counts_, bad.empty(), "component requests", __FILE__, __LINE__, bad);
        std::error_code ec; std::filesystem::remove_all(FakeComponents::root, ec);
    }
    {   // the player requests: a word of the table alone reaches the command line or the browser; anything else is refused before it
        struct Row { const char *name, *args, *reply, *started, *opened; bool there = true; };
        std::string bad;
        for (const Row& r : { Row{ "list", "{}", R"("id":"vlc","name":"VLC","state":"found","inUse":true,"level":"full","version":"3.0","install":false,"homepage":true)", "", "" },
                 Row{ "connect", R"({"id":"mpc-hc"})", "\"started\":true", "player --op connect --id mpc-hc", "" }, Row{ "repair", R"({"id":"vlc"})", "\"started\":true", "player --op repair --id vlc", "" },
                 Row{ "disconnect", R"({"id":"vlc"})", "\"started\":true", "player --op disconnect --id vlc", "" }, Row{ "connect", R"({"id":"vlc --install-dir x"})", app::kBadArgs, "", "" }, Row{ "connect", "{}", app::kBadArgs, "", "" },
                 Row{ "connect", R"({"id":"iina"})", app::kBadArgs, "", "" }, Row{ "homepage", R"({"id":"vlc"})", "\"opened\":true", "", "https://www.videolan.org/vlc/" }, Row{ "homepage", R"({"id":"https://example.org"})", app::kBadArgs, "", "" },
                 Row{ "homepage", R"({"id":"kmplayer"})", app::kBadArgs, "", "" },
                 Row{ "install", R"({"id":"kodi"})", "\"started\":true", "player --op install --id kodi", "" }, Row{ "install", R"({"id":"jellyfin-desktop"})", app::kBadArgs, "", "" }, Row{ "install", R"({"id":"mpv"})", app::kBadArgs, "", "" }, Row{ "connect", R"({"id":"vlc"})", app::kNotStarted, "player --op connect --id vlc", "", false },
                 Row{ "homepage", R"({"id":"vlc"})", app::kNotOpened, "", "https://www.videolan.org/vlc/", false } }) {
            FakeComponents::started.clear(); FakePlayers::opened.clear(); FakeComponents::there = r.there;
            const std::string got = app::Serve(kPlayers, std::string(R"([{"v":1,"name":"players.)") + r.name + R"(","args":)" + r.args + "}]");
            if (got.find(r.reply) == got.npos || FakeComponents::started != r.started || FakePlayers::opened != r.opened) bad += std::string(" ") + r.name + r.args + ": " + got.substr(0, 200) + " started '" + FakeComponents::started + "' opened '" + FakePlayers::opened + "'";
        }
        FakeComponents::there = true; app::Serve(kPlayers, R"([{"v":1,"name":"players.connect","args":{"id":"vlc"}}])");
        if (const std::string got = app::Serve(kComponents, R"([{"v":1,"name":"components.work","args":{}}])"); got.find(R"("id":"player/vlc")") == got.npos) bad += " its run is not in the list of runs: " + got;
        logic_test::Report(lt_counts_, bad.empty(), "player requests", __FILE__, __LINE__, bad);
    }
    {   // the installed version is the kept release list's, whether or not anything looked for a newer one
        const auto read = [] { return app::Serve(kUpdates, R"([{"v":1,"name":"updates.read","args":{}}])"); }; std::filesystem::create_directories(FakeComponents::root);
        const std::string none = read();
        std::ofstream(FakeComponents::root / install_root::kReleaseJsonA, std::ios::binary) << R"({"schema": 3, "release": "1.0.0", "tag": "v1.0.0", "repository": "https://h/r/", "components": [{"name":"filter","version":"1.0.0","url":"a.tar.gz","sha256":")" << std::string(64, 'a') << "\"}]}";
        const std::string now = read(); std::error_code ec; FakeComponents::runs.clear(); std::string bad;
        const auto own = [](const char* name) { return app::Serve(kOwnUpdates, std::string(R"([{"v":1,"name":"updates.)") + name + R"(","args":{}}])"); };
        const auto is = [&](const char* what, const std::string& got, const char* part) { if (got.find(part) == got.npos) bad += std::string(" ") + what + ": " + got; };
        const auto ends = [&](const char* line, const char* part) { FakeComponents::runs[0].running = false; FakeComponents::runs[0].text = line; is(line, own("read"), part); };
        is("no program", own("read"), R"("here":false,"running":false,"installing":false,"install":false,"installed":"1.0.0","available":"","says":"")"); std::ofstream(FakeComponents::Program()) << "x"; is("the program", own("read"), R"("here":true)");
        is("a look", own("check"), "started"); is("its words", FakeComponents::started, "update --look"); is("it runs", own("read"), R"("running":true,"installing":false)");
        FakeComponents::started.clear(); own("install"); if (!FakeComponents::started.empty()) bad += " two at once";
        ends("{\"update\": \"uptodate\", \"release\": \"1.0.0\", \"parts\": [], \"why\": \"\"}\n", R"("install":false,"installed":"1.0.0","available":"","says":"PushMPC 1.0.0 is up to date.")");
        ends("{\"update\": \"none\", \"release\": \"\", \"parts\": [], \"why\": \"\"}\n", R"("install":false,"installed":"1.0.0","available":"","says":"There is no release of PushMPC yet.")");
        ends("{\"update\": \"error\", \"release\": \"\", \"parts\": [], \"why\": \"the list could not be fetched\"}\n", R"("says":"The list could not be fetched.")"); ends("", R"("says":"That did not finish; try again.")");
        ends("{\"update\": \"available\", \"release\": \"1.1.0\", \"parts\": [\"filter\"], \"why\": \"\"}\n", R"("install":true,"installed":"1.0.0","available":"1.1.0","says":"PushMPC 1.1.0 is out.")");
        own("install"); is("an install", own("read") + FakeComponents::started, R"("running":true,"installing":true,"install":false)"); if (FakeComponents::started != "update") bad += " install words " + FakeComponents::started;
        ends("{\"update\": \"done\", \"release\": \"1.1.0\", \"parts\": [\"filter\"], \"why\": \"\"}\n", "1.1.0 is installed. Open your players again");
        ends("{\"update\": \"done\", \"release\": \"1.1.0\", \"parts\": [\"filter\"], \"why\": \"newer files of some parts wait\"}\n", "Open your players again to use it. Newer files of some parts wait.\"");
        logic_test::Report(lt_counts_, bad.empty(), "updates: Linux and macOS over the engine's program", __FILE__, __LINE__, bad); FakeComponents::runs.clear();
        const auto key = UpdateKey(); const std::wstring waits = L"{\"what\": \"update\", \"since\": 1800000000, \"last\": 1800000000}", begun = L"{\"what\": \"parts\", \"since\": 1700000000}";   // what waits for a free graphics card: nothing, just begun (a day still to come), for long
        for (const auto& [value, want] : { std::pair<std::wstring, const char*>{ L"", "\"card\":null" }, { begun, R"("card":{"what":"parts","since":1700000000000,"long":true})" }, { waits, R"("card":{"what":"update","since":1800000000000,"long":false})" } }) {
            RegSetKeyValueW(HKEY_CURRENT_USER, key.c_str(), L"CardWaits", REG_SZ, value.c_str(), DWORD((value.size() + 1) * sizeof(wchar_t))); const std::string got = read(); logic_test::Report(lt_counts_, got.find(want) != got.npos, "updates: what waits for the card", __FILE__, __LINE__, got); }
        ec.clear(); std::filesystem::remove_all(FakeComponents::root, ec);
        logic_test::Report(lt_counts_, none.find(R"("installed":"")") != none.npos && now.find(R"("installed":"1.0.0")") != now.npos && now.find(R"("checked":"")") != now.npos, "updates: the installed version without a check", __FILE__, __LINE__, none + now);
    }
    {   // S11: the row's write reaches the owner of the switch, the requests ask it; a settings root of its own has no back end
        const auto ask = [](const char* name, const std::string& args) { return app::Serve(kVrr, std::string(R"([{"v":1,"name":")") + name + R"(","args":)" + args + "}]"); };
        const auto set = [&](const char* v) { return ask("settings.write", std::string(R"({"key":"VrrSwitch","value":")") + v + "\"}"); };
        struct V { std::string got; const char* part; };
        const auto rows2 = [&](std::initializer_list<V> vs) { for (const V& x : vs) logic_test::Report(lt_counts_, x.got.find(x.part) != std::string::npos, "S11 variable refresh", __FILE__, __LINE__, "(want " + std::string(x.part) + ", reply " + x.got + ")"); };
        rows2({ { ask("vrr.read", "{}"), R"({"can":"Optimizations for windowed games","experimental":true,"state":"off","saved":false})" }, { set("On"), R"("value":"On","changed":true,"done":true,"note":"On this card)" } });
        CHECK(FakeVrr::one.seen == 0);
        rows2({ { set("Experimental"), R"("done":true,"note":"is on","ask":[]})" }, { ask("vrr.read", "{}"), R"("state":"on","saved":true)" }, { set("Off"), R"("done":false,"note":"not back","ask":[]})" } });
        FakeVrr::one.gated = true;
        rows2({ { set("Experimental"), R"("note":"left \"alone\"","ask":["vlc.exe"]})" }, { ask("vrr.allow", "{}"), R"({"done":true,"note":"is on","ask":[]})" }, { ask("settings.write", R"({"key":"Osd","value":"Off"})"), R"("changed":)" } });
        WinVrrWriters real; bool any = false; for (const auto& r : vrr::kSwitchRows) any |= real(r.id) != nullptr;
        CHECK(!any && LoadSettings().vrrSwitch == 2);
        // "Restore defaults" takes the switch's own way back, as a pick of Off does
        FakeVrr::one = {}; set("Experimental"); const bool on = FakeVrr::one.on; ask("help.defaults", "{}"); logic_test::Report(lt_counts_, on && !FakeVrr::one.on && LoadSettings().vrrSwitch == 0, "restore defaults switches variable refresh back", __FILE__, __LINE__, std::to_string(on) + std::to_string(FakeVrr::one.on));
        UpdateSettings([&](Settings& s) { s = want; });
        // a key's text values: a name that is a path, an absent one, one removed
        RegTexts t(std::wstring(scratch.root) + L"\\entries"); vrr::Value v; const std::wstring at = L"C:\\a b\\x.exe";
        CHECK(t.Read(at, v) && !v && t.Save(at, L"A=1; ") && t.Read(at, v) && v == vrr::Value(L"A=1; ") && t.Keys() == std::vector<std::wstring>{ at } && t.Remove(at) && t.Remove(at) && t.Keys().empty());
    }
    // the calibration page, one session: each row starts from where the last one ended
    struct PinRow { const char* args; std::vector<std::string> parts; int given; bool colour; void (*before)(); };
    using F = FakePins;
    F::def = { "a.icc", "", "" };
    const std::string all = "a.icc\",\"peakNits\":1000},{\"name\":\"b.icc\",\"peakNits\":1400}]";
    const PinRow pins[] = {
        { nullptr, { R"("mode":"everywhere")", R"("id":"p1","name":"Twin 2","edidMaxNits":1015)", all, R"("id":"p2","name":"Twin 1")", R"("profiles":[],"chosen":"","decision":"none","windowsProfile":"","blocked":"cloned","noPeak":null)" }, 0, true, nullptr },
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
        policy::Policy two = mine; two.id = "s28-two"; two.name = "S28 two"; two.basedOn = "s28-mine";   // F30-1: "base" = the built-in at the end of its chain
        policy::Install(policy::Build({ { "bad", "{}" }, { "s28-mine", policy::format(mine) }, { "s28-two", policy::format(two) } }));
        const std::string list = Ask(R"([{"v":1,"name":"settings.read"}])"), tip = policy::MenuTip(policy::Menu()), pol = Ask(R"([{"v":1,"name":"policy.read"}])");
        policy::Install(policy::Build({}));
        std::string why; size_t at = 0;
        for (const auto& [what, part] : { std::pair<const char*, const char*>{ "default", R"("runs":"visuals","default":"visuals","presets":[{"id":"visuals","name":"Prefer visuals","user":false,"listed":true,"policy":{)" },
                 { "smoothness", R"({"id":"smoothness","name":"Prefer smoothness","user":false,"listed":true,"policy":{)" },
                 { "s28-mine", R"({"id":"s28-mine","name":"S28 mine","user":true,"listed":true,"policy":{)" },
                 { "s28-two", R"({"id":"s28-two","name":"S28 two","user":true,"listed":true,"policy":{)" }, { "s28-two's base", R"(,"on":"s28-mine","base":"visuals"})" },
                 { "bad", R"x({"id":"bad","name":"bad","user":true,"listed":true,"err":"The value 'format' must be a whole number (0 or more)","label":"bad (not loaded)","tip":"bad: this preset)x" } }) {
            const size_t f = pol.find(part, at); if (f == std::string::npos) why += std::string(" ") + what + " missing"; else at = f;
        }
        if (pol.find(R"x("pick":"","noPick":"Auto (Prefer visuals)","runs":)x") == pol.npos) why += " no pick missing";
        std::printf("  app_bridge: S28 policy.read:%s\n", why.empty() ? " ok" : (" BAD" + why).c_str());
        CHECK(why.empty() && pol.starts_with(R"({"v":1,"ok":true,"data":{"types":{)"));
        policy::Install(policy::Build({}, { { "types", "{}" } })); const std::string half = Ask(R"([{"v":1,"name":"policy.read"}])"); policy::Install(policy::Build({}));
        CHECK(pol.find(R"(],"note":"","state":)") != std::string::npos && half.find(R"(],"note":"Auto uses the presets this program came with, because)") != std::string::npos);   // Auto's data part is not used: why
        const std::string want = "bad: this preset could not be loaded, so Auto uses Prefer visuals until it is fixed. What failed: The value 'format' must be a whole number (0 or more).";
        const bool S21_tip = list.find("\"bad\":\"bad (not loaded)\"") != std::string::npos && tip == want && list.find(want) != std::string::npos;
        std::printf("  app_bridge: S21 tip: %s\n", tip.c_str());
        CHECK(S21_tip);
    }
    {   // S32: the one writer (policy_files.h Save / Remove) through its two requests, on a data root of its own; each row starts from its
        // own folder. A refusal carries the loader's sentence and leaves the folder as it was; no row installs a set (the loader judges)
        namespace fs = std::filesystem;
        const fs::path root = scratch.data, user = root / "policy" / "user";   // the module's own data folder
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
            { "save: built-in id", nullptr, save(copy("visuals")), done("visuals", nullptr), "visuals.json", "visuals" },   // the built-in one stays beside it (auto_data.cpp)
            { "save: rename", "s32-a", save(copy("s32-b"), "s32-a"), done("s32-b", nullptr), "s32-b.json", "s32-b" },
            { "save: replace", "s32-a", save(copy("s32-a")), done("s32-a", nullptr), "s32-a.json", "s32-a" },   // S33: the seed's other name is replaced
            { "save: device name", "s32-a", save(copy("Nul")), done("Nul", devRule.c_str()), "s32-a.json", nullptr },
            { "save: device name lpt", "s32-a", save(copy("Lpt9")), done("Lpt9", devRule.c_str()), "s32-a.json", nullptr },   // the com/lpt branch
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
            const std::string s = policy_files::Save(L"", copy("s32-e")).err, rm = policy_files::Remove(L"", "s32-e").err;
            const bool landed = fs::exists(stray, ec); if (landed) fs::remove(stray, ec);
            logic_test::Report(lt_counts_, s == policy_files::kNoRoot && rm == policy_files::kNoRoot && !landed, "save: no data folder", __FILE__, __LINE__, "(reply " + s + " | " + rm + ", landed " + std::to_string(landed) + ")");
        }
        {   // S33: a reader that already bound the folder sees a saved preset at its next load (Bind's signature moved), no restart
            std::error_code ec; fs::remove_all(root, ec); fs::create_directories(user, ec);
            const auto has = [&] { return Ask(R"([{"v":1,"name":"policy.read"}])").find("{\"id\":\"s33-live\"") != std::string::npos; };
            const bool before = has(); const std::string got = Ask(save(copy("s33-live"))); const bool after = has();
            logic_test::Report(lt_counts_, !before && got == done("s33-live", nullptr) && after, "save: live pick-up", __FILE__, __LINE__, "(reply " + got.substr(0, 160) + ", before " + std::to_string(before) + " after " + std::to_string(after) + ")");
            fs::remove_all(root / "policy", ec);   // the rows below see an empty data folder again
        }
        {   // N8: one writer at a time. A stand-in writer (its own thread: a Windows mutex is its thread's own) holds the store's lock; early:
            // a save and a remove give up (busy, the seed as it was); late: the holder lets go while the save waits, so the file is the
            // seed while the lock is held and the saved preset, whole, after it
            std::error_code ec; fs::remove_all(root, ec); fs::create_directories(user, ec);
            const std::string seed = copy("s32-a", false, "seed");
            const auto text = [&] { std::ifstream f(user / "s32-a.json", std::ios::binary); std::stringstream t; t << f.rdbuf(); return t.str(); };
            HANDLE inLock = CreateEventW(nullptr, FALSE, FALSE, nullptr), letGo = CreateEventW(nullptr, FALSE, FALSE, nullptr);
            for (const bool late : { false, true }) {
                std::ofstream(user / "s32-a.json", std::ios::binary) << seed;   // each arm from its own seed
                std::thread a([&] { const WriterLock l = policy_files::StoreLock((root / "policy").wstring()); SetEvent(inLock); WaitForSingleObject(letGo, INFINITE); });
                WaitForSingleObject(inLock, INFINITE);
                std::string got, rm;
                std::thread b([&] { got = Ask(save(copy("s32-a"))); if (!late) rm = Ask(R"([{"v":1,"name":"policy.remove","args":{"id":"s32-a"}}])"); });
                if (late) WaitForSingleObject(b.native_handle(), 200); else b.join();   // 200 ms: time for a save that does not wait to be done first
                const std::string during = text();
                SetEvent(letGo); a.join(); if (late) b.join();
                const bool ok = during == seed && (late ? got == done("s32-a", nullptr) && text() == copy("s32-a")
                                                        : got == Err(app::kBusy) && rm == Err(app::kBusy) && text() == seed);
                logic_test::Report(lt_counts_, ok, late ? "save: one writer, late" : "save: one writer, early", __FILE__, __LINE__, "(reply " + got.substr(0, 120) + " | " + rm.substr(0, 100) + ", seed while held " + std::to_string(during == seed) + ")");
            }
            CloseHandle(inLock); CloseHandle(letGo);
            fs::remove_all(root / "policy", ec);   // the rows below see an empty data folder again
        }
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

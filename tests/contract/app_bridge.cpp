// Module "app_bridge": the companion app's message bridge (app/host/bridge.h + the real request table, requests.h) over the
// real settings store on a scratch registry root. One table: the page's message -> the reply (a whole text, or a part that
// must be in it) and the one stored setting it may change; every other row must leave the store as it was. Then every
// word of every writable row goes through the bridge and comes back from the store's own reader.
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
struct Scratch {   // a private root for this process: never the real settings
    std::wstring root = L"Software\\PushMPC-test-app-" + std::to_wstring(GetCurrentProcessId()), old = SetRoot(root);
    ~Scratch() { SetRoot(old); RegDeleteTreeW(HKEY_CURRENT_USER, root.c_str()); }
};
}  // namespace

LOGIC_MODULE(app_bridge) {
    Scratch scratch;
    CHECK(SettingsKey() == scratch.root);
    if (SettingsKey() != scratch.root) return;
    Settings want;
    want.osd = OsdMode::Always;
    CHECK(SaveSettings(want));   // the seeded value
    struct Row { std::string message, reply; void (*change)(Settings&); };
    const Row rows[] = {
        { R"([{"v":1,"name":"settings.read"}])", R"("key":"Osd","label":)", nullptr },
        { R"([{"v":1,"name":"settings.read","args":{}}])", R"("value":"Always","default":"Brief","words":["Off","Brief","Always"],"writable":true})", nullptr },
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
        { R"([{"v":1,"name":"settings.write","args":{"key":"HdrToSdr","value":"Player"}}])", Err(app::kReadOnly), nullptr },
        { R"([{"v":1,"name":"settings.write","args":{"key":"Deband","value":"Maybe"}}])", Err(app::kBadValue), nullptr }, { R"([{"v":1,"name":"settings.write","args":{"key":"Deband","value":""}}])", Err(app::kBadValue), nullptr },
        { R"([{"v":1,"name":"settings.write","args":{"key":"Smoother","value":"17"}}])", Err(app::kBadValue), nullptr }, { R"([{"v":1,"name":"settings.write","args":{"key":"Smoother","value":"2.5"}}])", Err(app::kBadValue), nullptr },
        { R"([{"v":1,"name":"settings.write","args":{"key":"AnimeModel","value":"some text"}}])", Err(app::kBadValue), nullptr },
    };
    for (const Row& r : rows) {
        const std::string got = Ask(r.message);
        if (r.change) r.change(want);
        const bool whole = r.reply.starts_with("{\"v\"");
        logic_test::Report(lt_counts_, whole ? got == r.reply : got.find(r.reply) != std::string::npos, r.message.c_str(), __FILE__, __LINE__, "(reply " + got.substr(0, 200) + ")");
        logic_test::Report(lt_counts_, LoadSettings() == want, r.message.c_str(), __FILE__, __LINE__, "(the store changed, or did not)");
    }
    int bad = 0, n = 0;
    for (int i = 0; i < settings::kCount; ++i) {
        const settings::Desc& d = settings::kTable[i];
        if (!app::Writable(d)) continue;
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
    {   // another writer holds the store: refused, nothing changed
        const Settings was = LoadSettings();
        HANDLE in = CreateEventW(nullptr, TRUE, FALSE, nullptr), out = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        std::thread t([&] { app::WinStore::Lock l; SetEvent(in); WaitForSingleObject(out, INFINITE); });
        WaitForSingleObject(in, INFINITE);
        CHECK_EQ(Write("Osd", "Off"), Err(app::kBusy));
        SetEvent(out); t.join(); CloseHandle(in); CloseHandle(out);
        CHECK(LoadSettings() == was);
    }
}

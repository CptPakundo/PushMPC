// Module "settings": the settings round-trip corpus. Every stored value the parsers of routes/dshow/src/PushMpcSettings.h accept
// (aliases, case, numeric edges), plus wrong types, junk and missing values, under each stored SettingsVersion, goes through
// the unchanged LoadSettings -> the raw writer (SaveSettings in the reference) -> LoadSettings. One text line per row; the whole text must equal the committed
// reference settings_corpus.ref.txt next to this file (PM_SETTINGS_CORPUS_REF overrides the path). The text of this run is
// written next to the exe (settings_corpus.out.txt) for review. Round-trip stability is recorded per row, not asserted.
// The real key is never touched: the settings root is this process's scratch root (own_root.h) before the first Save, and the
// real key's last write is the same after the module.
#include "logic_test.h"
#include "platform/store/own_root.h"
#include "../../routes/dshow/src/PushMpcSettings.h"
#include "../../routes/dshow/src/PushMpcPageRows.h"
#include "../../routes/dshow/src/PushMpcShows.h"   // the show store (B07-15)
#include "../../routes/dshow/src/page_table.h"   // the rows' field widths (the fit check)
#include "../../engine/src/PushCoreHdrResolve.h"   // the core's HDR curve preset list (the fit check)
#include "../../routes/vapoursynth/src/platform.h"   // ReadSetting: the hosts' reader by name
#include "../../routes/vapoursynth/src/vslog.h"      // Widen, Narrow
#include <cstdlib>
#include <format>
#include <fstream>
#include <map>
#include <set>
#include <vector>
#pragma comment(lib, "advapi32.lib")

using namespace pm;

namespace {
// a stored value: '#' = REG_DWORD, '%' = REG_EXPAND_SZ, '$' = REG_BINARY (the text's bytes), '~' = REG_SZ of kLong (as long as a
// long path); anything else = REG_SZ as written
struct In { const wchar_t* name; std::wstring v; };
const std::wstring kLong(1000, L'A');

std::string N(const std::wstring& w) {
    std::string s(WideCharToMultiByte(CP_UTF8, 0, w.c_str(), int(w.size()), nullptr, 0, nullptr, nullptr), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), int(w.size()), s.data(), int(s.size()), nullptr, nullptr);
    return s;
}
std::string G(double v) { char b[40]; std::snprintf(b, sizeof b, "%.9g", v); return b; }
std::string Shown(const std::wstring& s) {   // a long text: its start, length and FNV-1a of every character, so a line holds it whole
    unsigned long long h = 14695981039346656037ull;
    for (const wchar_t c : s) h = (h ^ c) * 1099511628211ull;
    return s.size() > 40 ? "\"" + N(s.substr(0, 4)) + "...\"(" + std::to_string(s.size()) + " #" + std::format("{:016x}", h) + ")" : "\"" + N(s) + "\"";
}
std::string ShowIn(const In& i) {
    const wchar_t c = i.v.empty() ? 0 : i.v[0];
    const std::wstring r = c ? i.v.substr(1) : i.v;
    return N(i.name) + "=" + (c == L'#' ? "DWORD:" + N(r) : c == L'%' ? "EXPAND:" + Shown(r) : c == L'$' ? "BINARY:" + Shown(r)
                              : c == L'~' ? "SZ:" + Shown(kLong) : "SZ:" + Shown(i.v));
}
void Put(HKEY k, const In& i) {
    const wchar_t c = i.v.empty() ? 0 : i.v[0];
    if (c == L'#') { const DWORD d = std::wcstoul(i.v.c_str() + 1, nullptr, 10); RegSetValueExW(k, i.name, 0, REG_DWORD, (const BYTE*)&d, sizeof d); return; }
    const std::wstring s = c == L'~' ? kLong : c == L'%' || c == L'$' ? i.v.substr(1) : i.v;
    const DWORD type = c == L'%' ? REG_EXPAND_SZ : c == L'$' ? REG_BINARY : REG_SZ;
    RegSetValueExW(k, i.name, 0, type, (const BYTE*)s.c_str(), DWORD((s.size() + (type == REG_BINARY ? 0 : 1)) * sizeof(wchar_t)));
}

using Kv = std::map<std::string, std::string>;
// every row as text: the word it is stored as ("Auto" for no value); a list of rows as their number, as the reference has them
Kv Fields(const Settings& s) {
    static const std::set<std::string> kNumbers = { "enable", "sdrGamma24", "hdrLimit", "osd", "osdDetail", "onBattery", "displayPeak", "hdrPin", "vrrSwitch", "hdr10PlusGaming", "animMode", "frameLog", "nrTone", "nrStructure", "grainStrength", "grainRestore" };
    Kv m;
    for (int i = 0; i < settings::kCount; ++i) settings::Visit(s, i, [&](const auto& v) {
        const settings::Desc& d = settings::kTable[i];
        if constexpr (stored::kText<std::remove_cvref_t<decltype(v)>>) m[d.field] = Shown(std::wstring(v.begin(), v.end()));
        else if (stored::Stored(d)) { const std::wstring w = stored::TextOf(d, v); m[d.field] = kNumbers.count(d.field) ? G(double(v)) : w.empty() ? "Auto" : N(w); }
    });
    return m;
}
Kv Stored(HKEY root) {
    Kv m; HKEY k = nullptr;
    if (RegOpenKeyExW(root, SettingsKey().c_str(), 0, KEY_READ, &k) != ERROR_SUCCESS) return m;
    for (DWORD i = 0;; ++i) {
        wchar_t name[256]; DWORD nl = 256, type = 0, dl = 4096; BYTE d[4096];
        if (RegEnumValueW(k, i, name, &nl, nullptr, &type, d, &dl) != ERROR_SUCCESS) break;
        const std::wstring sz((const wchar_t*)d, dl / sizeof(wchar_t) ? wcsnlen((const wchar_t*)d, dl / sizeof(wchar_t)) : 0);
        m[N(name)] = type == REG_DWORD ? "DWORD:" + std::to_string(*(const DWORD*)d) : type == REG_SZ ? "SZ:" + Shown(sz) : "type" + std::to_string(type);
    }
    RegCloseKey(k);
    return m;
}
std::string Diff(const Kv& now, const Kv& ref) {   // entries of now that differ from ref, then entries ref has and now lacks
    std::string o;
    for (auto& [k, v] : now) { auto it = ref.find(k); if (it == ref.end() || it->second != v) o += " " + k + "=" + v; }
    for (auto& [k, v] : ref) if (!now.count(k)) o += " " + k + "=(none)";
    return o.empty() ? " -" : o;
}

// every value name LoadSettings reads, with the values its parser treats specially (aliases, case, numeric edges); each
// name also gets kEveryName (missing as empty, junk, wrong types, overlong)
const std::vector<const wchar_t*> kOnOff = { L"Auto", L"AUTO", L"Off", L"off", L"On", L"ON", L"0", L"1", L"2", L"yes" };
const std::vector<const wchar_t*> kEveryName = { L"", L"junk", L"#0", L"#1", L"%On", L"$On", L"~" };
const std::vector<std::pair<const wchar_t*, std::vector<const wchar_t*>>> kTable = {
    { L"Enable", { L"0", L"1", L"On", L"off", L"Auto", L"#7" } },
    { L"Smoother", { L"Auto", L"auto", L"OFF", L"0", L"1", L"2", L"4", L"16", L"17", L"-1", L"4x", L" 4", L"#8", L"#16", L"#17" } },
    { L"Sharper", { L"Auto", L"Off", L"0", L"1", L"4", L"5", L"#4" } },
    { L"NrTone", { L"0", L"1", L"0.5", L"0.333", L"0.005", L"1.01", L"-0.1", L"nan", L"inf", L"0.5x", L"1e-1" } },
    { L"NrStructure", { L"0", L"1", L"0.5", L"0.333", L"1.01", L"-0.1", L"nan" } },
    { L"SdrToHdr", kOnOff }, { L"Deband", kOnOff }, { L"GrainRemoval", kOnOff }, { L"SubtitleHold", kOnOff }, { L"HudLock", kOnOff },
    { L"Animation", kOnOff }, { L"HoldTransients", kOnOff }, { L"HoldUnexplained", kOnOff }, { L"LineArt", kOnOff },
    { L"AutoPreset", { L"Visuals", L"PreferVisuals", L"Balanced", L"Smoothness", L"PreferSmoothness", L"Performance", L"PreferPerformance", L"visuals", L"SMOOTHNESS", L"Prefer visuals" } },
    { L"FgQuality", { L"Auto", L"High", L"Medium", L"Low", L"high", L"medium" } },
    { L"FgMethod", { L"Auto", L"VFG", L"vfg", L"DLSSG", L"DLSS-G", L"PushFlow", L"FSR", L"AMDFRC", L"FRC", L"NVOF", L"XeFG", L"XeSSFG", L"VPL", L"HELIXFG", L"HelixFG", L"Helix" } },
    { L"Vrr", { L"Auto", L"On", L"Off", L"on", L"1" } },
    { L"Upscaler", { L"Auto", L"RTX", L"rtx", L"FSR", L"NIS", L"XeSS", L"IntelVSR", L"IVSR", L"Anime", L"DLSS", L"ZLUDA" } },
    { L"AnimeModel", { L"Auto", L"auto", L"artcnn-c4f16", L"cunny-8x32", L"animesr-v2-ds" } },
    { L"UpscaleTarget", { L"Screen", L"1440p", L"4K", L"4k", L"5K", L"8K", L"1440" } },
    { L"CleanUpStrength", { L"Subtle", L"Balanced", L"Strong", L"subtle" } },
    { L"VsrStyle", { L"Auto", L"Standard", L"standard", L"HighBitrate", L"High bitrate", L"Streaming" } },
    { L"DebandStrength", { L"Low", L"Medium", L"High", L"Anime", L"low" } },
    { L"GrainStrength", { L"0.5", L"0.05", L"0.049", L"2", L"2.0", L"2.01", L"0.333", L"1.999", L"1e0", L"nan", L"-1" } },
    { L"AnimationMode", { L"Auto", L"Full", L"full", L"CameraOnly", L"Camera only", L"Off" } },
    { L"HdrBoost", { L"Auto", L"Off", L"Low", L"Medium", L"High", L"high" } },
    { L"HdrMethod", { L"Auto", L"RTX", L"rtx", L"RTX Video HDR" } },
    { L"SdrGamma", { L"2.2", L"2.4", L"2.40", L"#2" } },
    { L"HdrToSdr", { L"Auto", L"Player", L"Renderer", L"PushMPC", L"pushmpc" } },
    { L"HdrLimit", { L"0", L"1", L"Off", L"On" } },
    { L"DisplayPeak", { L"Auto", L"99", L"100", L"400", L"10000", L"10001", L"400nits", L"#400", L"#4000" } },
    { L"VrrSwitch", { L"Off", L"On", L"experimental", L"true" } }, { L"HdrPin", { L"Off", L"pushmpc", L"Everywhere" } }, { L"Hdr10PlusGaming", { L"Auto", L"Off", L"off" } },
    { L"NrHdrProtect", { L"Auto", L"Off", L"On" } }, { L"HdrCurve", { L"darkRoom", L"off", L"dark Room", L"darkAndBrightAndMore" } },
    { L"Osd", { L"Off", L"Brief", L"Always", L"always" } },
    { L"OsdDetail", { L"Basic", L"Detailed", L"Stats", L"stats" } }, { L"OsdCorner", { L"TopLeft", L"TopRight", L"topright" } },
    { L"NrAutoPreset", { L"Subtle", L"Balanced", L"Transformative", L"Maximum", L"maximum" } },
    { L"NrPriority", { L"Visuals", L"Performance", L"PreferVisuals", L"PreferPerformance", L"performance" } },
    { L"OnBattery", { L"Light", L"Same", L"same" } },
    { L"FrameLog", { L"0", L"1", L"On", L"#7" } },
    { L"TwoSteps", { L"On", L"off", L"1", L"0", L"#1" } }, { L"Supersampling", { L"On" } }, { L"Areas", { L"Off", L"TopLeft", L"bottomright", L"Mine", L"6" } },
    { L"AreaList", { L"10,20.5,30,40;TopRight", L"5, 5, 10, 10" } },
    { L"MlRuntime", { L"C:\\Programme\\Caf\u00e9\\\u30e9\u30f3\u30bf\u30a4\u30e0" } }, { L"MlModels", { L"Mod\u00e8les\\\u30e2\u30c7\u30eb" } },
};
// Neural Rendering: the drop-down and its legacy mirror are read together (the row's mirror): their cross product, nullptr = absent
const std::vector<const wchar_t*> kNr = { nullptr, L"Off", L"Auto", L"Custom", L"On", L"1", L"0", L"junk" };
const std::vector<const wchar_t*> kCleanUp = { nullptr, L"Off", L"On", L"Auto", L"1", L"0", L"Custom", L"junk" };
// the stored version numbers: absent (before version 2 existed), 1, 2, plus out-of-range ones that _wtoi still reads
const std::vector<const wchar_t*> kVersions = { nullptr, L"1", L"2", L"3", L"0", L"2x", L"junk", L"#2" };
// c02d (C02-10): Neural Rendering's multi-key cases, one row each under the current stored version: the drop-down with its legacy
// mirror and the Auto preset (Off and Custom keep their preset, the four Auto presets, an unknown preset word)
const std::vector<std::vector<In>> kNrPresets = {
    { { L"NeuralRendering", L"Off" }, { L"CleanUp", L"Off" }, { L"NrAutoPreset", L"Maximum" } },
    { { L"NeuralRendering", L"Custom" }, { L"CleanUp", L"On" }, { L"NrAutoPreset", L"Subtle" } },
    { { L"NeuralRendering", L"Auto" }, { L"CleanUp", L"Auto" }, { L"NrAutoPreset", L"Subtle" } },
    { { L"NeuralRendering", L"Auto" }, { L"CleanUp", L"Auto" }, { L"NrAutoPreset", L"Balanced" } },
    { { L"NeuralRendering", L"Auto" }, { L"CleanUp", L"Auto" }, { L"NrAutoPreset", L"Transformative" } },
    { { L"NeuralRendering", L"Auto" }, { L"CleanUp", L"Auto" }, { L"NrAutoPreset", L"Maximum" } },
    { { L"NeuralRendering", L"Auto" }, { L"CleanUp", L"Auto" }, { L"NrAutoPreset", L"nonsense" } },
    { { L"NeuralRendering", L"Custom" }, { L"CleanUp", L"auto" } } };   // c04c: a lower-case legacy auto (Off), unlike an unknown word (keeps Custom)

struct PageMap {   // the settings page's controls as a map; blank = every combo without a selection (a stored value its list lacks)
    bool blank; std::map<int, int> combo; std::map<int, bool> box; std::map<int, std::wstring> words; std::string curveId;
    int sel(int id) const { return blank ? -1 : combo.at(id); }
    void set(int id, int i) { combo[id] = i; }
    bool checked(int id) const { return box.at(id); }
    void check(int id, bool on) { box[id] = on; }
    std::wstring text(int id) const { return words.at(id); }
    void setText(int id, const std::wstring& s) { words[id] = s; }
    std::string curve() const { return curveId; }
    void setCurve(const std::string& id) { curveId = id; }
    std::map<int, std::vector<std::wstring>> items; void fill(int id, std::vector<std::wstring> v) { items[id] = std::move(v); }
    int autoState(int) const { return 0; }   // the check adds every state's word itself
    std::map<int, bool> on; void enable(int id, bool e) { on[id] = e; }
};
FILETIME RealKeyStamp() {   // the real settings key's last write (zero when absent): unchanged across the module
    FILETIME t{}; HKEY k = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, SettingsKey().c_str(), 0, KEY_READ, &k) == ERROR_SUCCESS) { RegQueryInfoKeyW(k, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, &t); RegCloseKey(k); }
    return t;
}
}  // namespace

LOGIC_MODULE(settings) {
    const FILETIME before = RealKeyStamp();
    std::string text = "# settings round-trip corpus: LoadSettings -> SaveSettings -> LoadSettings (tests/contract/settings_corpus.cpp)\n"
                       "# row: stored version | stored values | Load: fields unlike the defaults | Save: values unlike the defaults' Save | reload\n"
                       "# '#' before a number = REG_DWORD; \"AAAA...\"(1000 #h) = a string of 1000 characters, h its hash\n";
    std::map<std::string, int> perVersion, perName;
    {
        const pm::test::OwnRoot scratch(L"a3");
        CHECK(SettingsKey() == scratch.root);
        if (SettingsKey() != scratch.root) return;   // never Save outside the scratch root
        const Kv def = Fields(Settings{});
        std::string pageLost;   // the first stored value the page did not give back, with what it gave
        Kv defSaved;
        auto run = [&](const std::string& ver, const std::vector<In>& in, bool keyAbsent) {
            RegDeleteTreeW(HKEY_CURRENT_USER, SettingsKey().c_str());
            RegDeleteKeyW(HKEY_CURRENT_USER, SettingsKey().c_str());
            std::string shown;
            if (!keyAbsent) {
                HKEY k = nullptr;
                RegCreateKeyExW(HKEY_CURRENT_USER, SettingsKey().c_str(), 0, nullptr, 0, KEY_WRITE, nullptr, &k, nullptr);
                for (auto& i : in) { Put(k, i); shown += (shown.empty() ? "" : " ") + ShowIn(i); }
                RegCloseKey(k);
            }
            const Settings s1 = LoadSettings();
            for (bool blank : { false, true })   // the page shown and read back with no change gives exactly the stored settings
                for (bool show : { false, true }) {   // a show playing: its own rows (perShow) are the caller's
                    PageMap page{ blank }; PageRows(PageShow<PageMap>{ page }, s1, show);
                    Settings r = s1; ReadPage(page, s1, r, show);
                    if (!(r == s1) && pageLost.empty()) pageLost = ver + " | " + shown + " |" + Diff(Fields(r), Fields(s1));
                }
            detail::SaveAll(s1);
            const Kv saved = Stored(HKEY_CURRENT_USER);
            const Settings s2 = LoadSettings();
            if (keyAbsent) defSaved = saved;   // the first row: the defaults' Save from no key
            text += ver + " | " + (keyAbsent ? "(no key)" : shown.empty() ? "(empty key)" : shown) + " | load" + Diff(Fields(s1), def)
                  + " | save" + Diff(saved, defSaved) + " | reload" + (s1 == s2 ? std::string(" same") : Diff(Fields(s2), Fields(s1))) + "\n";
            ++perVersion[ver];
        };
        run("v-", {}, true);
        for (size_t vi = 0; vi < kVersions.size(); ++vi) {
            const wchar_t* v = kVersions[vi];
            const std::string ver = v ? "v=" + N(v) : "v-";
            std::vector<In> base; if (v) base.push_back({ L"SettingsVersion", v });
            run(ver, base, false);
            if (vi > 2) {   // out-of-range versions: only the rows a version changes
                for (const wchar_t* a : { L"Medium", L"Standard" }) { auto in = base; in.push_back({ a[0] == L'M' ? L"FgQuality" : L"VsrStyle", a }); run(ver, in, false); }
                continue;
            }
            for (auto& [name, values] : kTable)
                for (auto* list : { &values, &kEveryName })
                    for (const wchar_t* a : *list) { auto in = base; in.push_back({ name, a }); run(ver, in, false); if (!v) ++perName[N(name)]; }
            for (const wchar_t* nr : kNr)
                for (const wchar_t* cu : kCleanUp) {
                    auto in = base;
                    if (nr) in.push_back({ L"NeuralRendering", nr });
                    if (cu) in.push_back({ L"CleanUp", cu });
                    run(ver, in, false);
                    if (!v) ++perName["NeuralRendering x CleanUp"];
                }
        }
        for (const auto& c : kNrPresets) { std::vector<In> in = { { L"SettingsVersion", L"2" } }; in.insert(in.end(), c.begin(), c.end()); run("v=2", in, false); }
        // the wire rows: every legal value of every row (its words, a ranged row's lo / hi) survives Save -> Load, Auto stores no
        // value and reads back as Auto; one table-driven check over the scratch key (the scratch root above)
        int bad = 0, n = 0;
        for (int i = 0; i < wire::kRowCount; ++i) {
            const pm::settings::Desc& d = pm::settings::kTable[wire::kRows[i].desc];
            std::vector<int> vals = { kAuto };
            for (int j = 0; j < d.nWords; ++j) if (wire::Legal(wire::kRows[i], int(d.words[j].v))) vals.push_back(int(d.words[j].v));
            if (d.ranged) { vals.push_back(int(d.lo)); vals.push_back(int(d.hi)); }
            for (int v : vals) {
                Settings s; s.*wire::kMembers<Settings>[i] = v;
                detail::SaveAll(s);
                const bool stored = Stored(HKEY_CURRENT_USER).count(d.key) != 0;
                bad += !(LoadSettings() == s && stored == (v != kAuto)); ++n;
            }
        }
        CHECK(bad == 0 && n > wire::kRowCount);
        CHECK_EQ(pageLost, std::string());
        {   // the hosts' reader by name hands back the stored text as UTF-8, without loss, at any size (D17): short, empty, several
            // scripts, the old 512-byte buffer's edge, long; the stored text's one conversion keeps bytes that are not UTF-8 (D5)
            HKEY k = nullptr; RegCreateKeyExW(HKEY_CURRENT_USER, SettingsKey().c_str(), 0, nullptr, 0, KEY_WRITE, nullptr, &k, nullptr);
            const std::wstring u = L"café Ω 中 \U0001F600";
            for (const std::wstring& v : { std::wstring(L"x"), std::wstring(), u, std::wstring(510, L'A'), std::wstring(511, L'A'), std::wstring(512, L'A'), kLong }) {
                Put(k, { L"MlRuntime", v }); Put(k, { L"NvidiaVfxRuntime", v });   // a row (read through the row only) and a key read by name (D30)
                const std::string want = v == u ? "caf\xC3\xA9 \xCE\xA9 \xE4\xB8\xAD \xF0\x9F\x98\x80" : std::string(v.begin(), v.end());
                CHECK_EQ(std::to_string(v.size()) + ": " + Shown(stored::Wide(pmvs::ReadSetting("NvidiaVfxRuntime"))), std::to_string(v.size()) + ": " + Shown(stored::Wide(want)));
                CHECK_EQ(pmvs::LoadPortableSettings().runtime, want);   // a path row's text comes back as it went in (D5)
            }
            RegCloseKey(k);
            const std::string raw = "\xFF\xC0\xAF\xED\xB2\x80 caf\xC3\xA9 \xF0\x9F\x98\x80";   // not UTF-8 (a stray byte, an overlong, a surrogate), then UTF-8
            CHECK_EQ(Shown(stored::Wide(pmvs::Narrow(pmvs::Widen(raw)))), Shown(stored::Wide(raw)));   // the hosts' log and path words (vslog.h) keep them too
            CHECK(stored::Bytes(stored::Wide(raw)) == raw && stored::Wide("caf\xC3\xA9 \xF0\x9F\x98\x80") == L"café \U0001F600");
        }
        {   // a text names its file whatever its characters (D20): the folder made by a wide name, opened through the one home from its
            // UTF-8 bytes (Open, Path) and given back as them (Text); a narrow open reads the bytes through the code page and misses it
            const std::wstring pid = std::to_wstring(GetCurrentProcessId());
            const std::filesystem::path dir = std::filesystem::temp_directory_path() / (L"pm-caf\u00e9-\u4e2d-" + pid);
            std::filesystem::create_directories(dir);
            std::ofstream(dir / L"m.param", std::ios::binary) << "7767517";
            const std::string text = stored::Text(dir.parent_path()) + "\\pm-caf\xC3\xA9-\xE4\xB8\xAD-" + stored::Bytes(pid), acp = std::to_string(GetACP()) + ": ";
            std::string viaOpen(7, ' '), viaPath;
            if (std::FILE* f = stored::Open(text + "/m.param", "rb")) { viaOpen.resize(std::fread(viaOpen.data(), 1, 7, f)); std::fclose(f); }
            std::getline(std::ifstream(stored::Path(text + "/m.param")), viaPath);
            CHECK_EQ(acp + viaOpen + " " + viaPath + (stored::Text(dir) == text ? "" : " Text differs"), acp + "7767517 7767517");
            std::filesystem::remove_all(dir);
        }
        {   // B07-15: the show store keeps a perShow row under its own key: absent reads as the row's default, every word round-trips,
            // and a second row (a copy of the descriptor under another key) keeps its own value beside it
            std::string showBad; int rows = 0; const std::wstring show = L"0123456789abcdef";
            for (const settings::Desc& d : settings::kTable) if (d.perShow) {
                ++rows; settings::Desc twin = d; twin.key = "ShowStoreTwin";
                double def = 0; stored::ReadValue(d, stored::Value{ stored::Wide(d.def) }, def);
                std::vector<double> vals; for (int j = 0; j < d.nWords; ++j) if (!d.words[j].means) vals.push_back(d.words[j].v);
                if (ShowValue(show, d) != def) showBad += std::format(" {} absent read {}", d.key, ShowValue(show, d));
                for (size_t j = 0; j < vals.size(); ++j) {
                    const double other = vals[(j + 1) % vals.size()];
                    WriteShowValue(show, d, vals[j]); WriteShowValue(show, twin, other);
                    if (ShowValue(show, d) != vals[j] || ShowValue(show, twin) != other) showBad += std::format(" {} {}/{} read {}/{}", d.key, vals[j], other, ShowValue(show, d), ShowValue(show, twin));
                }
                WriteShowValue(show, d, def); WriteShowValue(show, twin, def);
                if (ShowValue(show, d) != def || ShowValue(show, twin) != def) showBad += std::format(" {} default not absent", d.key);
            }
            CHECK_EQ(showBad + (rows ? "" : " no perShow row"), std::string());
        }
        // the page shows the defaults, every stored value changes behind it, the user changes one row: only that row is applied
        const Settings shown; Settings stored; settings::Poison(stored); Settings want = stored; want.deband = kOff;
        PageMap page{ false }; PageRows(PageShow<PageMap>{ page }, shown);
        page.set(IDC_PM_DEBAND, ItemIdx(settings::kTable[settings::kRow_deband], kOff)); ReadPage(page, shown, stored);
        CHECK_EQ(settings::Diffs(stored, want), 0);
    }
    const FILETIME after = RealKeyStamp();
    CHECK(CompareFileTime(&before, &after) == 0);   // the real key was not written
    {   // the page's combo items from the descriptors (b07) and the row maps with their own items (S23: the preset set's labels):
        // a changed shown word, label or order moves the reference
        // a combo row by its field; Veyra's curve presets through the page's own functions (this tree's core list); every combo
        // row of the page has items
        PageMap page{ false }; Settings none; CHECK_EQ(PageRows(PageFill<PageMap>{ page }, none), int(std::size(page::kRows)));   // every row by its kind
        char core[256]; pushmpc::hdrcurve::Presets(core, sizeof core); int combos = 0, filled = 0;
        for (const page::Row& r : page::kRows) if (r.row == settings::kRow_hdrCurve) for (const std::string& id : HdrCurveItems(core, "")) page.items[r.ctl].push_back(HdrCurveLabel(id));
        const auto say = [&](const std::vector<std::wstring>& l) { for (auto& w : l) { text += " "; for (wchar_t ch : w) text += char(ch); text += ";"; } text += "\n"; };
        for (const page::Row& r : page::kRows) if (r.lbl) {
            combos++; filled += !page.items[r.ctl].empty(); text += std::string("# page combo ") + settings::kTable[r.row].field + ":"; say(page.items[r.ctl]); }
        text += std::format("# page combos with items: {} of {}\n", filled, combos); CHECK_EQ(filled, combos);
        {   // B07-11: the rows a playing show leaves to the caller (the descriptors' perShow, through the page walk)
            PageMap idle{ false }, m{ false }; PageRows(PageFill<PageMap>{ idle }, none); PageRows(PageFill<PageMap>{ m }, none, true); text += "# page rows a playing show keeps:";
            for (const page::Row& r : page::kRows) if (!idle.items[r.ctl].empty() && m.items[r.ctl].empty()) text += std::string(" ") + settings::kTable[r.row].field;
            text += "\n"; }
        // the run-time words beside them: every Auto state's word, and the capped rows' words for three GPU states
        for (const page::Row& r : page::kRows) for (const std::wstring& w : Split(settings::kTable[r.row].autoSay, '|')) page.items[r.ctl].push_back(w);
        Gpu limit; limit.family = kRdna4; limit.available = limit.hardware = 0; Gpu files = limit, nv = limit; files.hardware = ~0u; nv.family = kRtx50;   // the GPU facts' words: limits (DirectML VFG, NVIDIA VFG), missing files
        for (const Gpu* g : { &limit, &nv, &files }) { PageMap m{ false }; PageRows(PageFill<PageMap>{ m, g, true }, none); for (auto& [id, w] : m.items) page.items[id].insert(page.items[id].end(), w.begin(), w.end()); }
        // a capped row is greyed with fewer than two of its items running: none (limit), one FG method and one upscaler (one), all (all)
        Gpu one = limit, all = limit; one.available = 1u << CapOf(FgMethod::PushFlow) | 1u << kCapRtxVsr; all.available = ~0u;
        {   // B07-11: each capped row's words on the GPU whose capabilities differ per type (its descriptor's capType reads them)
            PageMap m{ false }; PageRows(PageFill<PageMap>{ m, &one, true }, none);
            for (const page::Row& r : page::kRows) if (!m.items[r.ctl].empty()) { text += std::string("# page capped ") + settings::kTable[r.row].field + " (one FG method, one upscaler):"; say(m.items[r.ctl]); } }
        for (auto [g, want] : { std::pair{ &limit, false }, { &one, false }, { &all, true } }) { PageMap m{ false }; PageRows(PageFill<PageMap>{ m, g, true }, none); CHECK(m.on[IDC_PM_FGMETHOD] == want && m.on[IDC_PM_UPSCALER] == want); }
        // F1: every word fits its closed field (b16b's measure): its width in the dialog's font against the field (page::kRows w,
        // dialog units of that font: base X from the 52 letters, as Windows sizes a dialog) less the arrow and the 6 px insets
        HDC dc = CreateCompatibleDC(nullptr); const HGDIOBJ was = SelectObject(dc, CreateFontW(-MulDiv(8, GetDeviceCaps(dc, LOGPIXELSY), 72), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, 0, 0, L"MS Shell Dlg"));
        SIZE z{}; GetTextExtentPoint32W(dc, L"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz", 52, &z); const int baseX = (z.cx / 26 + 1) / 2; std::string cut;
        for (const page::Row& r : page::kRows) for (const std::wstring& w : page.items[r.ctl])
            if (GetTextExtentPoint32W(dc, w.c_str(), int(w.size()), &z), z.cx > MulDiv(r.w, baseX, 4) - GetSystemMetrics(SM_CXVSCROLL) - 6) cut += std::format(" {} {}/{}", settings::kTable[r.row].field, z.cx, MulDiv(r.w, baseX, 4) - GetSystemMetrics(SM_CXVSCROLL) - 6);
        // and every caption its field: two lines of whole words beside a drop-down, one line beside a check box's square (kept as wide as a line is high)
        TEXTMETRICW tm{}; GetTextMetricsW(dc, &tm);
        for (const page::Row& r : page::kRows) {
            const std::wstring w = stored::Wide(settings::kTable[r.row].label); RECT b{ 0, 0, MulDiv(r.lbl ? page::kLabelW : page::kLabelW + 1 + r.w, baseX, 4), 0 }; const int room = b.right - (r.lbl ? 0 : tm.tmHeight);
            b.right = room; DrawTextW(dc, w.c_str(), int(w.size()), &b, DT_CALCRECT | DT_WORDBREAK | DT_NOPREFIX);
            if (b.right > room || b.bottom > (r.lbl ? MulDiv(page::kLabelH, tm.tmHeight, 8) : tm.tmHeight)) cut += std::format(" caption {} {}x{} in {}", settings::kTable[r.row].field, b.right, b.bottom, room); }
        DeleteObject(SelectObject(dc, was)); DeleteDC(dc); CHECK_EQ(cut, std::string());
    }
    // the page's Neural Rendering menu, each item picked over a stored choice through the page's own reader: what changes (Off and Custom keep the
    // stored preset; the item is named by the state it gives, shown back), and the rows open under each item (-1 = nothing selected)
    for (auto [mode, preset] : { std::pair{ kNrAuto, NrPreset::Maximum }, { kNrCustom, NrPreset::Subtle }, { kOff, NrPreset::Transformative } }) {
        Settings stored; stored.cleanUp = mode; stored.nrPreset = preset; const Kv was = Fields(stored);
        text += "# page NR menu over" + Diff(was, Fields(Settings{})) + ":";
        for (int i = 0; i <= kNrPageCustom; ++i) {
            PageMap page{ false }; PageRows(PageShow<PageMap>{ page }, stored, false); page.set(IDC_PM_CLEAN, i);
            Settings s = stored; ReadPage(page, stored, s, false);
            text += " " + N(NrPageLabel(NrPageIndex(s.cleanUp, s.nrPreset))) + " ->" + Diff(Fields(s), was) + ";";
        }
        text += "\n";
    }
    text += "# page NR rows under item:";
    for (int i = -1; i <= kNrPageCustom; ++i) {
        const NrRows on = NrRowsOn(i);
        text += std::format(" {} {}:{}{}{};", i, N(NrPageLabel(i)), on.strength ? " strength" : "", on.hdrProtect ? " highlight" : "", on.strength || on.hdrProtect ? "" : " -");
    }
    text += "\n";
    // an Off / On row over an Auto default: the default's own item stays Auto (-1), the other pins; the HDR curve list keeps a stored id the core lacks
    for (bool def : { false, true }) text += std::format("# page pin row, default {}: picks {} {}, shows {} {} {}\n", int(def), PinVal(0, def), PinVal(1, def), PinIdx(kAuto, def), PinIdx(kOff, def), PinIdx(1, def));
    for (auto [core, stored] : { std::pair{ "darkLift,darkAndBright", "darkRoom" }, { "darkLift", "darkLift" }, { "", "" }, { "", "darkRoom" } }) {
        text += std::format("# page HDR curve items, core \"{}\", stored \"{}\":", core, stored);
        for (const std::string& id : HdrCurveItems(core, stored)) text += " \"" + id + "\"";
        text += "\n";
    }
    // the option-string parsers (option cleanup / neural_rendering; LoadSettings never calls them): a legacy Auto is Off whatever the
    // prior, the words, an unknown or empty word keeps the prior, the drop-down's own words
    CHECK(Settings{}.cleanUp == kOff && ParseNeuralRendering(L"Auto", kOff) == kOff && ParseNeuralRendering(L"auto", 1) == kOff && ParseNeuralRendering(L"Auto", kNrCustom) == kOff);
    CHECK(ParseNeuralRendering(L"On", kOff) == 1 && ParseNeuralRendering(L"1", kOff) == 1 && ParseNeuralRendering(L"Off", 1) == kOff && ParseNeuralRendering(L"Custom", kOff) == kNrCustom);
    CHECK(ParseNeuralRendering(L"", kOff) == kOff && ParseNeuralRendering(L"nonsense", 1) == 1 && ParseNeuralRendering(L"nonsense", kNrAuto) == kNrAuto);
    CHECK(ParseNrMode(L"on", kOff) == kNrCustom && ParseNrMode(L"nonsense", kNrAuto) == kNrAuto);
    CHECK(NrPageLabel(kNrPageCustom + 1) == L"Off");   // past the menu's last entry
    {   // neural_rendering's menu words: modes, preset words bare and as auto-<preset>, bad words keep both
        auto menu = [](const wchar_t* w, int m0, NrPreset p0, int wm, NrPreset wp) { int m = m0; NrPreset p = p0; ParseNrMenu(w, m, p); return m == wm && p == wp; };
        CHECK(menu(L"maximum", kOff, NrPreset::Balanced, kNrAuto, NrPreset::Maximum) && menu(L"Auto-Subtle", kNrCustom, NrPreset::Balanced, kNrAuto, NrPreset::Subtle) &&
              menu(L"auto", kOff, NrPreset::Transformative, kNrAuto, NrPreset::Transformative) && menu(L"custom", kNrAuto, NrPreset::Maximum, kNrCustom, NrPreset::Maximum) &&
              menu(L"on", kOff, NrPreset::Subtle, kNrCustom, NrPreset::Subtle) && menu(L"off", kNrAuto, NrPreset::Subtle, kOff, NrPreset::Subtle) &&
              menu(L"auto-foo", kNrCustom, NrPreset::Subtle, kNrCustom, NrPreset::Subtle) && menu(L"auto-", kNrCustom, NrPreset::Subtle, kNrCustom, NrPreset::Subtle) &&
              menu(L"nonsense", kNrAuto, NrPreset::Maximum, kNrAuto, NrPreset::Maximum) && ParseNrPreset(L"x", NrPreset::Subtle) == NrPreset::Subtle &&
              ParseNrMode(L"maximum", kOff) == kOff);   // ParseNrMode itself unchanged
    }
    {   // the NR drop-down: the page keeps Custom's exact values until another strength is picked; Auto's empty tone stores nothing (the one
        // writer), a set one does; Custom runs its strength's look, then its exact values
        Settings saved; saved.strength = CleanStrength::Balanced; saved.nrTone = 0.6f; saved.nrStructure = 0.9f;
        Settings same; same.strength = CleanStrength::Balanced; KeepNrExact(same, saved);
        Settings other; other.strength = CleanStrength::Subtle; KeepNrExact(other, saved);
        CHECK(same.nrTone == 0.6f && same.nrStructure == 0.9f && other.nrTone < 0 && other.nrStructure < 0);
        auto nrTone = [](const Settings& s) { std::wstring t; stored::Write(s, [&](const char* n, const stored::Value& v) { if (std::string(n) == "NrTone") t = v.text; }, [](const char*) {}); return t; };
        Settings set; set.nrTone = set.nrStructure = 0.35f;
        CHECK(nrTone(Settings{}).empty() && !nrTone(set).empty());
        Settings cu; cu.cleanUp = kNrCustom; cu.strength = CleanStrength::Subtle;
        float t0 = 0, s0 = 0, t1 = 0, s1 = 0; NrLook(cu, t0, s0); cu.nrTone = 0.25f; NrLook(cu, t1, s1);
        const NrStrengthLook& sub = kStrengthLook[size_t(CleanStrength::Subtle)];
        CHECK(t0 == sub.tone && s0 == sub.structure && t1 == 0.25f && s1 == sub.structure);
    }
    {   // an Import keeps PushFPS's exact tone / structure while the page's strength is the imported one; another strength drops them
        const NrImported in{ true, NearestStrength(0.55f, 0.65f), 0.55f, 0.65f };
        Settings saved; saved.strength = in.strength;   // nothing exact stored yet
        Settings same; same.strength = in.strength; KeepNrExact(same, saved); KeepNrImported(same, in);
        Settings other; other.strength = in.strength == CleanStrength::Strong ? CleanStrength::Subtle : CleanStrength::Strong; KeepNrExact(other, saved); KeepNrImported(other, in);
        Settings none; none.strength = in.strength; KeepNrExact(none, saved); KeepNrImported(none, NrImported{});
        CHECK(same.nrTone == 0.55f && same.nrStructure == 0.65f && other.nrTone < 0 && other.nrStructure < 0 && none.nrTone < 0);
    }
    {   // Import -> Apply uses the import up: the saved exact values still read back, but after another strength is applied, going back
        // to the imported strength no longer restores PushFPS's values (an uncleared import would)
        NrImported in{ true, NearestStrength(0.55f, 0.65f), 0.55f, 0.65f };
        const NrImported kept = in;
        Settings none; none.strength = in.strength;                                     // nothing exact stored yet
        Settings page; page.strength = in.strength; KeepNrExact(page, none); KeepNrImported(page, in);
        Settings saved = page; NrImportApplied(in);                                     // Apply: saved, import used up
        const CleanStrength imp = kept.strength;                                        // the cleared import no longer names it
        Settings again; again.strength = imp; KeepNrExact(again, saved); KeepNrImported(again, in);
        Settings other; other.strength = imp == CleanStrength::Strong ? CleanStrength::Subtle : CleanStrength::Strong;
        KeepNrExact(other, saved); KeepNrImported(other, in); saved = other;           // another strength applied
        Settings back; back.strength = imp; KeepNrExact(back, saved); KeepNrImported(back, in);
        Settings backOld; backOld.strength = imp; KeepNrExact(backOld, saved); KeepNrImported(backOld, kept);
        CHECK(page.nrTone == 0.55f && !in.valid && again.nrTone == 0.55f && again.nrStructure == 0.65f && back.nrTone < 0 && back.nrStructure < 0 && backOld.nrTone == 0.55f);
    }
    // the NR Auto presets' values as shipped (kNrPresetDials, the only copy; read, never typed here): a changed value moves the reference
    for (NrPreset p : { NrPreset::Subtle, NrPreset::Balanced, NrPreset::Transformative, NrPreset::Maximum }) {
        const NrDials d = NrPresetDials(p);
        text += std::format("# NR preset {}: intensity {} tone {} structure {} skin {} residual {} style {} mask {} temporal {} size {} model {}\n", N(NrPresetStr(p)),
                            d.intensity, d.tone, d.structure, d.skin, d.residual, d.style, d.autoMask, int(d.temporal), d.size, d.modelB ? "B" : "A");
    }
    text += "# rows per stored version:";
    for (auto& [v, n] : perVersion) text += " " + v + "=" + std::to_string(n);
    text += "\n# values per name (each stored version):";
    for (auto& [k, n] : perName) text += " " + k + "=" + std::to_string(n);
    text += "\n";

    logic_test::Golden(lt_counts_, text, __FILE__, "settings_corpus", "PM_SETTINGS_CORPUS_REF", __LINE__);
}

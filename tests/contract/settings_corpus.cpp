// Module "settings": the settings round-trip corpus. Every stored value the parsers of filter/src/PushMpcSettings.h accept
// (aliases, case, numeric edges), plus wrong types, junk and missing values, under each stored SettingsVersion, goes through
// the unchanged LoadSettings -> the raw writer (SaveSettings in the reference) -> LoadSettings. One text line per row; the whole text must equal the committed
// reference settings_corpus.ref.txt next to this file (PM_SETTINGS_CORPUS_REF overrides the path). The text of this run is
// written next to the exe (settings_corpus.out.txt) for review. Round-trip stability is recorded per row, not asserted.
// The real key is never touched: HKCU is overridden for this process (RegOverridePredefKey) to a private scratch key, and a
// sentinel written through HKCU must appear there before the first Save. (pm::Root() on feat/app replaces this once merged.)
#include "logic_test.h"
#include "../../filter/src/PushMpcSettings.h"
#include "../../filter/src/PushMpcPageRows.h"
#include <cstdlib>
#include <map>
#include <vector>
#pragma comment(lib, "advapi32.lib")

using namespace pm;

namespace {
// a stored value: '#' = REG_DWORD, '%' = REG_EXPAND_SZ, '$' = REG_BINARY (the text's bytes), '~' = REG_SZ of 300 'A'
// (longer than RegReadStr's buffer); anything else = REG_SZ as written
struct In { const wchar_t* name; std::wstring v; };

std::string N(const std::wstring& w) {
    std::string s(WideCharToMultiByte(CP_UTF8, 0, w.c_str(), int(w.size()), nullptr, 0, nullptr, nullptr), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), int(w.size()), s.data(), int(s.size()), nullptr, nullptr);
    return s;
}
std::string G(double v) { char b[40]; std::snprintf(b, sizeof b, "%.9g", v); return b; }
std::string Shown(const std::wstring& s) { return s.size() > 40 ? "\"" + N(s.substr(0, 4)) + "...\"(" + std::to_string(s.size()) + ")" : "\"" + N(s) + "\""; }
std::string ShowIn(const In& i) {
    const wchar_t c = i.v.empty() ? 0 : i.v[0];
    const std::wstring r = c ? i.v.substr(1) : i.v;
    return N(i.name) + "=" + (c == L'#' ? "DWORD:" + N(r) : c == L'%' ? "EXPAND:" + Shown(r) : c == L'$' ? "BINARY:" + Shown(r)
                              : c == L'~' ? "SZ:" + Shown(std::wstring(300, L'A')) : "SZ:" + Shown(i.v));
}
void Put(HKEY k, const In& i) {
    const wchar_t c = i.v.empty() ? 0 : i.v[0];
    if (c == L'#') { const DWORD d = std::wcstoul(i.v.c_str() + 1, nullptr, 10); RegSetValueExW(k, i.name, 0, REG_DWORD, (const BYTE*)&d, sizeof d); return; }
    const std::wstring s = c == L'~' ? std::wstring(300, L'A') : c == L'%' || c == L'$' ? i.v.substr(1) : i.v;
    const DWORD type = c == L'%' ? REG_EXPAND_SZ : c == L'$' ? REG_BINARY : REG_SZ;
    RegSetValueExW(k, i.name, 0, type, (const BYTE*)s.c_str(), DWORD((s.size() + (type == REG_BINARY ? 0 : 1)) * sizeof(wchar_t)));
}

using Kv = std::map<std::string, std::string>;
Kv Fields(const Settings& s) {
    auto oo = [](int v) { return N(OnOffStr(v)); };
    Kv m = { { "enable", std::to_string(s.enable) }, { "smoother", N(ChoiceStr(s.smoother)) }, { "sharper", N(ChoiceStr(s.sharper)) },
             { "cleanUp", N(NrModeStr(s.cleanUp)) }, { "nrTone", G(s.nrTone) }, { "nrStructure", G(s.nrStructure) }, { "sdrToHdr", oo(s.sdrToHdr) },
             { "hdrBoost", N(HdrBoostStr(s.hdrBoost)) }, { "hdrMethod", N(HdrMethodStr(s.hdrMethod)) }, { "sdrGamma24", std::to_string(s.sdrGamma24) },
             { "hdrToSdr", N(HdrToSdrStr(s.hdrToSdr)) }, { "hdrLimit", std::to_string(s.hdrLimit) }, { "osd", std::to_string(int(s.osd)) }, { "osdDetail", std::to_string(int(s.osdDetail)) }, { "osdCorner", N(OsdCornerStr(s.osdCorner)) },
             { "nrPreset", N(NrPresetStr(s.nrPreset)) }, { "nrPriority", N(NrPriorityStr(s.nrPriority)) },
             { "onBattery", std::to_string(int(s.onBattery)) }, { "displayPeak", std::to_string(s.displayPeak) }, { "hdrPin", std::to_string(s.hdrPin) }, { "fgQuality", N(FgQualityStr(s.fgQuality)) },
             { "preset", N(AutoPresetStr(s.preset)) }, { "fgMethod", N(FgMethodStr(s.fgMethod)) }, { "vrr", N(VrrStr(s.vrr)) },
             { "upscaler", N(UpscalerStr(s.upscaler)) }, { "animeModel", Shown(s.animeModel) }, { "target", N(TargetStr(s.target)) },
             { "strength", N(StrengthStr(s.strength)) }, { "vsrStyle", N(VsrStyleStr(s.vsrStyle)) }, { "deband", oo(s.deband) },
             { "debandStrength", N(DebandStrengthStr(s.debandStrength)) }, { "grainRemoval", oo(s.grainRemoval) }, { "grainStrength", G(s.grainStrength) },
             { "subtitleHold", oo(s.subtitleHold) }, { "hudLock", oo(s.hudLock) }, { "animation", oo(s.animation) }, { "animMode", std::to_string(s.animMode) },
             { "holdTransients", oo(s.holdTransients) }, { "holdUnexplained", oo(s.holdUnexplained) }, { "lineArt", oo(s.lineArt) },
             { "frameLog", std::to_string(s.frameLog) }, { "hdrCurve", "\"" + s.hdrCurve + "\"" } };
    for (int i = 0; i < wire::kRowCount; ++i) {   // the wire rows from the table: the stored word, Auto when unset
        const std::string w = wire::Word(wire::kRows[i], s.*wire::kMembers<Settings>[i]);
        m[pm::settings::kTable[wire::kRows[i].desc].field] = w.empty() ? "Auto" : w;
    }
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
    { L"HdrPin", { L"Off", L"pushmpc", L"Everywhere" } },
    { L"NrHdrProtect", { L"Auto", L"Off", L"On" } }, { L"HdrCurve", { L"darkRoom", L"off", L"dark Room", L"darkAndBrightAndMore" } },
    { L"Osd", { L"Off", L"Brief", L"Always", L"always" } },
    { L"OsdDetail", { L"Basic", L"Detailed", L"Stats", L"stats" } }, { L"OsdCorner", { L"TopLeft", L"TopRight", L"topright" } },
    { L"NrAutoPreset", { L"Subtle", L"Balanced", L"Transformative", L"Maximum", L"maximum" } },
    { L"NrPriority", { L"Visuals", L"Performance", L"PreferVisuals", L"PreferPerformance", L"performance" } },
    { L"OnBattery", { L"Light", L"Same", L"same" } },
    { L"FrameLog", { L"0", L"1", L"On", L"#7" } },
};
// Neural Rendering: the drop-down and its legacy mirror are read together (NrFromStored): their cross product, nullptr = absent
const std::vector<const wchar_t*> kNr = { nullptr, L"Off", L"Auto", L"Custom", L"On", L"1", L"0", L"junk" };
const std::vector<const wchar_t*> kCleanUp = { nullptr, L"Off", L"On", L"Auto", L"1", L"0", L"Custom", L"junk" };
// the stored version numbers: absent (before version 2 existed), 1, 2, plus out-of-range ones that _wtoi still reads
const std::vector<const wchar_t*> kVersions = { nullptr, L"1", L"2", L"3", L"0", L"2x", L"junk", L"#2" };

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
};
struct Redirect {   // HKCU -> HKCU\<path> for this process; ok only when a sentinel written through HKCU arrived there
    std::wstring path = L"Software\\PushMPC-test-a3-" + std::to_wstring(GetCurrentProcessId());
    HKEY root = nullptr; bool ok = false;
    Redirect() {
        if (RegCreateKeyExW(HKEY_CURRENT_USER, path.c_str(), 0, nullptr, 0, KEY_ALL_ACCESS, nullptr, &root, nullptr) != ERROR_SUCCESS) return;
        if (RegOverridePredefKey(HKEY_CURRENT_USER, root) != ERROR_SUCCESS) return;
        HKEY k = nullptr, c = nullptr;   // the sentinel key is a private name too, so a failed override writes nothing real
        if (RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\PushMPC-test-a3-sentinel", 0, nullptr, 0, KEY_WRITE, nullptr, &k, nullptr) == ERROR_SUCCESS) RegCloseKey(k);
        ok = RegOpenKeyExW(root, L"Software\\PushMPC-test-a3-sentinel", 0, KEY_READ, &c) == ERROR_SUCCESS;
        if (c) RegCloseKey(c);
    }
    ~Redirect() {
        RegOverridePredefKey(HKEY_CURRENT_USER, nullptr);
        if (root) RegCloseKey(root);
        RegDeleteTreeW(HKEY_CURRENT_USER, path.c_str());
        RegDeleteKeyW(HKEY_CURRENT_USER, path.c_str());
    }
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
                       "# '#' before a number = REG_DWORD; \"AAAA...\"(300) = a string longer than the reader's buffer\n";
    std::map<std::string, int> perVersion, perName;
    {
        Redirect r;
        CHECK(r.ok);
        if (!r.ok) return;   // never Save without the proven redirect
        const Kv def = Fields(Settings{});
        std::string pageLost;   // the first stored value the page did not give back, with what it gave
        Kv defSaved;
        auto run = [&](const std::string& ver, const std::vector<In>& in, bool keyAbsent) {
            RegDeleteTreeW(r.root, SettingsKey().c_str());
            RegDeleteKeyW(r.root, SettingsKey().c_str());
            std::string shown;
            if (!keyAbsent) {
                HKEY k = nullptr;
                RegCreateKeyExW(r.root, SettingsKey().c_str(), 0, nullptr, 0, KEY_WRITE, nullptr, &k, nullptr);
                for (auto& i : in) { Put(k, i); shown += (shown.empty() ? "" : " ") + ShowIn(i); }
                RegCloseKey(k);
            }
            const Settings s1 = LoadSettings();
            for (bool blank : { false, true })   // the page shown and read back with no change gives exactly the stored settings
                for (bool show : { false, true }) {
                    PageMap page{ blank }; PageRows(PageShow<PageMap>{ page }, s1, show);
                    Settings r = s1; ReadPage(page, s1, r, show);
                    if (!(r == s1) && pageLost.empty()) pageLost = ver + " | " + shown + " |" + Diff(Fields(r), Fields(s1));
                }
            detail::SaveAll(s1);
            const Kv saved = Stored(r.root);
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
        // the wire rows: every legal value of every row (its words, a ranged row's lo / hi) survives Save -> Load, Auto stores no
        // value and reads back as Auto; one table-driven check over the scratch key (the redirect above)
        int bad = 0, n = 0;
        for (int i = 0; i < wire::kRowCount; ++i) {
            const pm::settings::Desc& d = pm::settings::kTable[wire::kRows[i].desc];
            std::vector<int> vals = { kAuto };
            for (int j = 0; j < d.nWords; ++j) if (wire::Legal(wire::kRows[i], int(d.words[j].v))) vals.push_back(int(d.words[j].v));
            if (d.ranged) { vals.push_back(int(d.lo)); vals.push_back(int(d.hi)); }
            for (int v : vals) {
                Settings s; s.*wire::kMembers<Settings>[i] = v;
                detail::SaveAll(s);
                const bool stored = Stored(r.root).count(d.key) != 0;
                bad += !(LoadSettings() == s && stored == (v != kAuto)); ++n;
            }
        }
        CHECK(bad == 0 && n > wire::kRowCount);
        CHECK_EQ(pageLost, std::string());
        // the page shows the defaults, every stored value changes behind it, the user changes one row: only that row is applied
        const Settings shown; Settings stored; settings::Poison(stored); Settings want = stored; want.deband = kOff;
        PageMap page{ false }; PageRows(PageShow<PageMap>{ page }, shown, false);
        page.set(IDC_PM_DEBAND, Level<1>::idx(kOff)); ReadPage(page, shown, stored, false);
        CHECK_EQ(settings::Diffs(stored, want), 0);
    }
    const FILETIME after = RealKeyStamp();
    CHECK(CompareFileTime(&before, &after) == 0);   // the real key was not written
    text += "# rows per stored version:";
    for (auto& [v, n] : perVersion) text += " " + v + "=" + std::to_string(n);
    text += "\n# values per name (each stored version):";
    for (auto& [k, n] : perName) text += " " + k + "=" + std::to_string(n);
    text += "\n";

    logic_test::Golden(lt_counts_, text, __FILE__, "settings_corpus", "PM_SETTINGS_CORPUS_REF", __LINE__);
}

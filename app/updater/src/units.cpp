// The units on disk: where they lie, what version and build they are, what failed here before, and the copies at the install root.
#include "win_host.h"

namespace pm::updater {
Names ManifestList(const Manifest& m, const char* key, bool lower) {
    Names r;
    const std::wstring v = lower ? Lower(Widen(m.get(key))) : Widen(m.get(key));
    for (size_t p = 0; p <= v.size();) {
        const size_t e = (std::min)(v.find(L'|', p), v.size());
        if (e > p) r.insert(v.substr(p, e - p));
        p = e + 1;
    }
    return r;
}
std::wstring UnitDir(const cl::Row& r) { return Dir(Widen(r.folder).c_str()); }
int RunSetupStep(const std::wstring& action, const std::wstring& id, const std::wstring& stage, std::string* why) {
    const StoreLock::Lent lent;
    return RunHidden(QuoteArg(PowerShellExe()) + L" -NoProfile -NonInteractive -ExecutionPolicy Bypass -File " + QuoteArg(Dir(pm::install_root::kSetupScript)) + L" " + action +
                     L" -Machine -Part " + id + L" -InstallDir " + QuoteArg(InstallDir()) + (stage.empty() ? L"" : L" -StageDir " + QuoteArg(stage)),
                     [&](const std::string& l) { for (const char* said : { "@@warn|", "@@fail|" }) if (why && l.starts_with(said)) *why = l.substr(strlen(said)); });
}
std::wstring ProductVersion() { return Widen(InstalledRelease(InstallDir())); }
void KeepList(const std::string& release) {
    const std::wstring from = JoinPath(Dir(L"staging"), pm::install_root::kReleaseJson), to = Dir(pm::install_root::kReleaseJson);
    Release list; std::string text, sig, err;
    if (!ReadFileBytes(from, text) || !ParseRelease(text, list, err) || (!release.empty() && list.release != release) ||
        CompareVersions(list.release, InstalledRelease(InstallDir())) < 0) return;
    if (ReadFileBytes(from + L".sig", sig)) WriteFileBytes(to + L".sig", sig); else DeleteFileW((to + L".sig").c_str());
    WriteFileBytes(to, text);
}
// a unit's build identity as the release names it: the SHA-256 of its manifest.txt
update::Installed InstalledUnit(const cl::Row& r) {
    const std::wstring dir = UnitDir(r);
    const Manifest m = ReadManifest(dir);
    update::Installed in{ m.valid, m.get("version") };
    if (!m.valid) {   // no list in its folder: its record's
        const cl::State s = cl::Load(InstallDir()); const std::string below = std::string(r.folder) + "/";
        if (const cl::Record* had = cl::Find(s, r.id); had && had->status != cl::Status::Removed) for (const cl::File& f : had->files) if (f.path.starts_with(below)) in.files.push_back({ stored::Path(f.path.substr(below.size())), f.sha256 });
        return in;
    }
    in.files.push_back({ cl::kManifestFile, "" });
    Sha256File(JoinPath(dir, L"manifest.txt"), in.identity);
    in.filesOk = CheckManifestFiles(dir, m, false).empty();
    JValue said; std::string err;
    if (JsonParse(m.get("contract"), said, err)) in.part = PartOf(said, r.folder);
    in.part.version = in.version;
    for (auto& f : m.files) { in.part.files[update::Rel(std::string(r.folder) + "/" + Narrow(f.rel))] = f.sha; in.files.push_back({ fs::path(f.rel), f.sha }); }
    return in;
}
// Do the parts of this install belong together, by the rule an update asks (every tie counts: no card is named)? For the check of a packed
// release, which mixes new parts with unchanged ones of the release before. What does not fit is printed
int SelfTestSet() {
    std::vector<update::Part> here;
    int bad = 0;
    const auto no = [&](const std::string& why) { Out(Widen(why)); bad++; };
    for (auto& r : kUnits) {
        update::Installed in = InstalledUnit(r);
        if (!in.present) continue;
        if (!in.filesOk) no(std::string(r.id) + ": a file is missing or not the one its manifest names");
        in.part.id = r.id; in.part.needs = r.needs;
        for (const update::Part& p : here) if (const std::string why = update::Fits(in.part, p, ""); !why.empty()) no(why);
        here.push_back(std::move(in.part));
    }
    for (const update::Part& p : here) for (auto& r : kUnits)
        if (update::Needs(p, r.id) && std::none_of(here.begin(), here.end(), [&](const update::Part& q) { return q.id == r.id; }))
            no(update::Say(pm::components::kSayMissing, { { "part", p.id }, { "other", std::string(r.id) } }));
    Out(std::to_wstring(here.size()) + L" parts, " + std::to_wstring(bad) + L" faults");
    return here.empty() || bad ? 1 : 0;
}
// failure records: Update\Failed\<unit> = "<unit>=<version>|<other blamed unit>=<version>..." (the combination that failed)
std::wstring FailedKey() { return g.regKey + L"\\Failed"; }
std::vector<update::Record> ReadFailed() {
    std::vector<update::Record> out;
    for (auto& r : kUnits) {
        const std::string s = Narrow(RegGetStr(HKEY_CURRENT_USER, FailedKey(), Widen(r.id)));
        update::Record rec{ r.id };
        for (size_t p = 0; p < s.size();) {
            size_t e = s.find('|', p); if (e == std::string::npos) e = s.size();
            const std::string t = s.substr(p, e - p); const size_t q = t.find('=');
            if (q != std::string::npos) rec.versions.push_back({ t.substr(0, q), t.substr(q + 1) });
            p = e + 1;
        }
        if (!rec.versions.empty()) out.push_back(rec);
    }
    return out;
}
// Update\\Vanished\\<unit> = "<version>|<files>": an installed unit lost these files and was mended. Lost again: something on this PC takes them away, so
// the unit is held like one that failed (no new fetch by itself; a new version, or the user's own ask, tries again). gone: each with its files, in words
std::wstring VanishedKey() { return g.regKey + L"\\Vanished"; }
std::vector<update::Record> Vanished(std::wstring& gone) {
    std::vector<update::Record> out;
    for (auto& r : kUnits) {
        const std::wstring was = RegGetStr(HKEY_CURRENT_USER, VanishedKey(), Widen(r.id));
        if (was.empty()) continue;
        const Manifest m = ReadManifest(UnitDir(r));
        const std::wstring now = CheckManifestFiles(UnitDir(r), m, false);
        if (!m.valid || now.empty() || was != Widen(m.get("version")) + L"|" + now) continue;
        out.push_back({ r.id, { { r.id, m.get("version") } } });
        gone += (gone.empty() ? L"" : L"; ") + Widen(r.id) + L": " + now;
    }
    return out;
}

namespace {
std::wstring OldName(const std::wstring& n) {   // <stem>.old<ext>: where an update moves a running root program
    const size_t dot = n.rfind(L'.');
    return dot == std::wstring::npos ? n + L".old" : n.substr(0, dot) + L".old" + n.substr(dot);
}
}
// The programs a unit runs from the install root (its installed manifest's root=: the updater, the companion app), so an open one
// never holds the unit's folder: each root copy is kept equal to the unit's (a missing one is made). A running exe can be renamed,
// not overwritten: the old one moves to OldName (deleted at the next start), the copy goes in, a failed copy moves it back.
void SyncRootCopies() {
    for (auto& r : kUnits) for (auto& n : ManifestList(ReadManifest(UnitDir(r)), "root", false)) {
        const std::wstring src = JoinPath(UnitDir(r), n), dst = JoinPath(InstallDir(), n), old = JoinPath(InstallDir(), OldName(n));
        if (!FileExists(src) || FilesEqual(src, dst)) continue;
        DeleteFileW(old.c_str());
        if (FileExists(dst)) MoveFileExW(dst.c_str(), old.c_str(), MOVEFILE_REPLACE_EXISTING);
        if (CopyFileW(src.c_str(), dst.c_str(), FALSE)) Log::Write(n + L" at the install root replaced by the " + Widen(r.id) + L" unit's copy");
        else { Log::Write(n + L" at the install root could not be replaced (" + Format(L"%lu", GetLastError()) + L")"); MoveFileExW(old.c_str(), dst.c_str(), MOVEFILE_REPLACE_EXISTING); }
    }
}
// leftovers of a root copy's update (the renamed old program, once it has closed)
void DropOldRootCopies() {
    for (auto& r : kUnits) for (auto& n : ManifestList(ReadManifest(UnitDir(r)), "root", false)) DeleteFileW(JoinPath(InstallDir(), OldName(n)).c_str());
}
}  // namespace pm::updater

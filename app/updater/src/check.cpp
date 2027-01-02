// The feed, the check against it, pending.json, and the fetch into staging\.
#include "win_host.h"
#include "../../../platform/os/pc_arch.h"
#include "../../host/components_host.h"   // this PC's facts, as the app hands them to the component engine
#include <algorithm>

namespace pm::updater {
namespace {
constexpr int kNotThere = 404;   // HTTP's word for it
constexpr int kFetchPct = 5, kFetchedPct = 88;   // where the download stands on Setup's bar, in per cent
}
// ------------------------------------------------------------------ the release key
std::string ReleaseKey() {
    HRSRC r = FindResourceW(nullptr, L"RELEASEKEY", RT_RCDATA);
    if (r) {
        HGLOBAL h = LoadResource(nullptr, r);
        DWORD n = SizeofResource(nullptr, r);
        if (h && n > 32) return std::string(static_cast<const char*>(LockResource(h)), n);
    }
    for (auto p : { JoinPath(ParentDir(ModulePath()), L"release-key.xml"), JoinPath(Dir(pm::install_root::kAppPart), L"release-key.xml") }) {
        std::string s; if (ReadFileBytes(p, s) && s.find("<Modulus>") != std::string::npos) return s;
    }
    return {};
}
bool AllowUnsigned() {
    if (g.allowUnsigned) return true;
    return RegGetDword(HKEY_CURRENT_USER, g.regKey, L"AllowUnsigned", PUSHMPC_UPDATER_DEV ? 1 : 0) != 0;
}

// ------------------------------------------------------------------ the feed
static std::optional<std::vector<JValue>> ReleasesNow(bool early, std::wstring& err) {
    std::string text, why; if (!Fetch(g.releasesApi, text, err)) return {};
    auto all = Releases(text, early, why); if (!all) err = Widen(why);
    return all;
}
bool ResolveFeed(Feed& f, std::wstring& err) {
    if (!g.feed.empty()) { f.url = g.feed; }
    else if (!Setting(L"FeedUrl").empty()) { f.url = Setting(L"FeedUrl"); }
    else {
        std::wstring ch = g.channel.empty() ? Setting(L"Channel") : g.channel;
        if (_wcsicmp(ch.c_str(), L"Beta") == 0) {
            if (!Setting(L"BetaFeedUrl").empty()) f.url = Setting(L"BetaFeedUrl");
            else {
                // the newest release, pre-release or not, that carries a release.json (GitHub lists newest first)
                const auto all = ReleasesNow(true, err);
                if (!all) {
                    // GitHub's API limits anonymous calls (60 an hour per address): the stable feed still works
                    Log::Write(L"beta channel: the release list is not available (" + err + L"); using the stable feed");
                    err.clear();
                    f.url = kDefaultFeed;
                    f.sigUrl = f.url + L".sig";
                    return true;
                }
                if (all->empty()) { f.none = true; return true; }
                for (auto& r : *all) {
                    const JValue* assets = r.get("assets");
                    if (!assets || assets->type != JValue::Array) continue;
                    std::wstring json, sig;
                    for (auto& a : assets->a) {
                        if (a.str("name") == pm::install_root::kReleaseJsonA) json = Widen(a.str("browser_download_url"));
                        if (a.str("name") == pm::install_root::kReleaseJsonSigA) sig = Widen(a.str("browser_download_url"));
                    }
                    if (!json.empty()) { f.url = json; f.sigUrl = sig; break; }
                }
                if (f.url.empty()) { err = L"no release with a signed list found"; return false; }
            }
        } else f.url = kDefaultFeed;
    }
    if (f.sigUrl.empty()) f.sigUrl = f.url + L".sig";
    if (!IsHttpUrl(f.url) && !IsFileUrl(f.url) && DirExists(f.url)) { f.url = JoinPath(f.url, pm::install_root::kReleaseJson); f.sigUrl = f.url + L".sig"; }
    return true;
}

// fetch + verify + compare; writes LastCheck and the status. false = error (status Error written)
bool Check(Plan& plan) {
    std::wstring err;
    RegSetStr(HKEY_CURRENT_USER, g.regKey, L"LastCheck", UtcNowIso());
    Prog(2, L"Checking for updates");
    if (!ResolveFeed(plan.feed, err)) { SetStatus(L"Error", L"Update check failed: " + err); return false; }
    int answered = 0; const bool got = !plan.feed.none && (Log::Write(L"feed " + plan.feed.url), Fetch(plan.feed.url, plan.releaseBytes, err, 8 << 20, &answered));
    if (!got && answered == kNotThere && plan.feed.url == kDefaultFeed) {   // PushMPC's own address leads nowhere before the first finished release; any other that is not there is a fault
        std::wstring no; const auto all = ReleasesNow(false, no); plan.feed.none = all && all->empty();
    }
    if (plan.feed.none) { const std::wstring none; SetStatus(L"UpToDate", Widen(kSayNoRelease), &none); return plan.upToDate = true; }
    if (!got) { SetStatus(L"Error", L"Update check failed: " + err); return false; }
    // signature
    std::string key = ReleaseKey();
    std::wstring sigErr;
    bool haveSig = Fetch(plan.feed.sigUrl, plan.sigBytes, sigErr, 64 << 10) && !Trim(plan.sigBytes).empty();
    if (!key.empty() && haveSig) {
        if (const std::string why = CheckSignature(plan.releaseBytes, plan.sigBytes, key, WindowsRsa); !why.empty()) { SetStatus(L"Error", L"The update was refused: " + Widen(why) + L"."); return false; }
        Log::Write(L"release manifest signature verified");
    } else if (!AllowUnsigned()) {
        SetStatus(L"Error", key.empty() ? L"The update was refused: this build has no release key and unsigned updates are off."
                                        : L"The update was refused: the release manifest is not signed (" + sigErr + L").");
        return false;
    } else Log::Write(key.empty() ? L"no release key: unsigned manifest accepted (AllowUnsigned)" : L"manifest not signed: accepted (AllowUnsigned)");
    std::string perr;
    if (!ParseRelease(plan.releaseBytes, plan.rel, perr)) { SetStatus(L"Error", perr == cl::kSayTooNew ? Widen(perr) : L"Update check failed: the release manifest is not valid (" + Widen(perr) + L")."); return false; }
    for (auto& n : plan.rel.skipped) Log::Write(L"the list's entry '" + Widen(n) + L"' is not complete: skipped");
    plan.rel.For(pm::PcArch(), cl::kThisOs);
    const std::wstring relV = Widen(plan.rel.release);
    RegSetStr(HKEY_CURRENT_USER, g.regKey, L"LatestVersion", relV);
    // compare: one plan over the component list
    for (auto& r : kUnits)
        if (r.kind == cl::Kind::Built && r.install == cl::Install::Required && !ReadManifest(UnitDir(r)).valid) { SetStatus(L"Error", PN + L" is not installed completely: run " + PN + L" setup (Repair)."); return false; }
    RegSetStr(HKEY_CURRENT_USER, g.regKey, L"InstalledVersion", ProductVersion());
    // the rows a list brings are known here (offer.rows); this program still works on its own table, so the new app's updater sets them up
    const Offer offer = Offered(plan.rel, kUnits, { cl::kThisOs, pm::PcArch(), "", ReadManifest(Dir(pm::install_root::kAppPart)).get("version") }, [](const ReleaseComponent& c) { return c.manifestSha256; });
    for (auto& w : offer.refused) Log::Write(Widen(w));
    std::vector<update::Record> held; std::wstring gone;
    if (!g.force) { held = ReadFailed(); for (auto& v : Vanished(gone)) held.push_back(v); }
    const update::PlanResult pr = update::Plan(kUnits, offer.entries, InstalledUnit, held);
    for (auto& ch : pr.changes) {
        const cl::Row& r = kUnits[ch.row];
        const ReleaseComponent* c = plan.rel.find(r.id);
        if (!c) continue;
        if (!ch.stay.empty()) { Log::Write(Widen(r.id) + L" waits: " + Widen(ch.stay[0]) + L" would have to stay, and this program swaps whole folders"); continue; }
        plan.changes.push_back({ &r, *c });
    }
    std::wstring waits;   // newer, but it does not fit yet
    for (auto& w : pr.waits) waits += L" " + Widen(w.why);
    if (!waits.empty()) Log::Write(waits.substr(1));
    for (int i : pr.held) Log::Write(Widen(kUnits[i].id) + L": the same combination failed its check here before; it waits for a new version of a unit it was blamed with");
    // keep the verified manifest for the download step
    EnsureDir(Dir(L"staging"));
    WriteFileBytes(JoinPath(Dir(L"staging"), pm::install_root::kReleaseJson), plan.releaseBytes);
    if (haveSig) WriteFileBytes(JoinPath(Dir(L"staging"), pm::install_root::kReleaseJsonSig), plan.sigBytes);
    plan.upToDate = plan.changes.empty();
    if (!gone.empty()) Log::Write(L"gone again after they were mended, not fetched by itself: " + gone);
    if (plan.upToDate && !gone.empty()) {
        std::wstring none;
        SetStatus(L"Error", L"Files of " + PN + L" disappeared again after they were restored (" + gone + L"). A virus scanner may be removing them: allow the " + PN + L" folder there, then repair " + PN + L".", &none);
        return true;
    }
    if (plan.upToDate && !pr.held.empty()) {
        SetStatus(L"Error", PN + L" " + relV + L" failed its self-test here and was rolled back; waiting for a newer release.", &relV);
        return true;
    }
    if (plan.upToDate) {
        std::wstring none;
        KeepList(plan.rel.release);
        RegSetStr(HKEY_CURRENT_USER, g.regKey, L"InstalledVersion", ProductVersion());
        SetStatus(L"UpToDate", Format(L"%s %s is up to date.", PN.c_str(), ProductVersion().c_str()) + waits, &none);
        return true;
    }
    std::wstring list;
    for (auto& [row, c] : plan.changes) list += (list.empty() ? L"" : L", ") + Widen(c.name) + L" " + Widen(c.version);
    Log::Write(L"available: " + list);
    SetStatus(L"Available", PN + L" " + relV + L" is available (" + list + L")." + waits, &relV);
    return true;
}

// ------------------------------------------------------------------ pending.json (the installer script hands its own list to --apply: TakeEntries)
std::vector<Pending> ReadPending(const std::wstring& from) {
    std::vector<Pending> out;
    std::string text, err;
    if (!ReadFileBytes(from, text)) return out;
    JValue v;
    if (!JsonParse(text, v, err)) { Log::Write(FileName(from) + L" unreadable: " + Widen(err)); return out; }
    auto add = [&](const JValue& o) { out.push_back({ o.str("name"), o.str("version"), o.str("staging"), o.str("release") }); };
    if (v.type == JValue::Array) for (auto& o : v.a) add(o); else if (v.type == JValue::Object) add(v);
    return out;
}
bool WritePending(const std::vector<Pending>& p) {
    std::string s = "[\r\n";
    for (size_t i = 0; i < p.size(); i++) {
        s += "  { \"name\": \"" + JsonEscape(p[i].name) + "\", \"version\": \"" + JsonEscape(p[i].version) + "\", \"staging\": \"" +
             JsonEscape(p[i].staging) + "\", \"release\": \"" + JsonEscape(p[i].release) + "\" }" + (i + 1 < p.size() ? ",\r\n" : "\r\n");
    }
    s += "]\r\n";
    return WriteFileBytes(Dir(pm::install_root::kPendingJson), s);
}

// Its folders carry names of their own until here, so no other run, which may be at work while the script waits for its turn, takes them for its own or clears them away
// had: what waited for the graphics card before (card_wait.h). A list that comes meanwhile, a player's part that Setup adds, joins it: neither takes the other's place
int TakeEntries(std::vector<Pending>& own, std::vector<Pending>& had) {
    if (g.entries.empty()) return 0;
    if (g.alone && FileExists(Dir(pm::install_root::kPendingJson))) return update::kWaitsExit;
    own = ReadPending(g.entries); DeleteFileW(g.entries.c_str());
    if (g.setup && CardWaiting().what == update::kWaitsUpdate) had = ReadPending();
    std::erase_if(had, [&](const Pending& w) { return std::any_of(own.begin(), own.end(), [&](const Pending& p) { return p.name == w.name; }); });
    for (Pending& p : own) if (const std::wstring to = JoinPath(Dir(L"staging"), Widen(p.name + "-" + p.version)), from = Widen(p.staging); _wcsicmp(from.c_str(), to.c_str()) != 0) {
        RemoveTree(to);
        if (!MoveDir(from, to)) { SetStatus(L"Error", L"Cannot stage " + to + L": " + ErrorText(GetLastError())); return 1; }
        p.staging = Narrow(to);
    }
    std::vector<Pending> all = had; all.insert(all.end(), own.begin(), own.end());
    if (own.empty() || WritePending(all)) return 0;
    SetStatus(L"Error", L"The list of what is to be installed could not be written."); return 1;
}

bool Extract(const std::wstring& zip, const std::wstring& to, std::wstring& err, const std::vector<std::string>& members, const std::wstring& sevenZr) {
    RemoveTree(to);
    EnsureDir(to);
    std::wstring cmd = sevenZr.empty() ? QuoteArg(SystemExe(L"tar.exe")) + L" -xf " + QuoteArg(zip) + L" -C " + QuoteArg(to)
                                       : QuoteArg(sevenZr) + L" x -y -bso0 -bsp0 " + QuoteArg(L"-o" + to) + L" " + QuoteArg(zip);
    std::wstring named; for (const std::string& m : members) named += L" " + QuoteArg(Widen(m));
    if (cmd.size() + named.size() < SHRT_MAX) cmd += named;   // a longer command line does not start (CreateProcess): then all of it is unpacked
    std::string out;
    int rc = RunHidden(cmd, [&](const std::string& l) { out += l + "\n"; });
    if (rc != 0) { err = Format(L"unpacking %s failed (%s exit %d): ", zip.c_str(), sevenZr.empty() ? L"tar" : L"7zr", rc) + Widen(out); return false; }
    return true;
}

// The parts, with nobody asking: the installed updater does it, whose list they are in. One way for all of their files (logic/components/newest.h): the makers' newer versions (look) and, once
// per version, graphics card and set of switches, what this version's list names, are loaded and checked beside the files a film runs on, and go in at the first run that finds no
// player: this one, the tray's when the last video has ended, the app's start, the logon task (none of them with automatic updates off: then by Put in place alone). No run waits for a player's end. What is left for a
// new list then (a part no longer wanted, Setup's steps, a damaged file) is provision's, with no player open; tried again at the next run until all of it is done. A newer version that could not be
// loaded is asked for again with the makers' pages, once a day; until then the parts' page says that it is out, and why it is not here.
void BringParts(bool look) {
    const std::wstring version = ProductVersion(), exe = JoinPath(InstallDir(), kUpdaterExe), pins = JoinPath(Dir(Widen(cl::kPinsFolder).c_str()), Widen(cl::kPinsFile));
    if (g.parentPid && RegGetDword(HKEY_CURRENT_USER, g.regKey, L"Enabled", 1) == 0) { Log::Write(L"automatic updates are off: the parts are left as they are"); return; }   // a player's start that ended a broken-off exchange (player_core.h): nobody asked
    std::wstring facts; std::string list; for (const std::string& w : app::FactsArgs(app::HostComponents::Facts())) facts += L" " + QuoteArg(Widen(w));
    if (version.empty() || !FileExists(exe) || !Sha256File(pins, list) || ParentGone()) return;
    const std::wstring all = version + facts + L" " + Widen(list);   // done with this list: one older than the program may lack a part (the run says which), and the next one brings it
    const std::wstring today = version + facts + L" " + UtcNowIso().substr(0, std::size("2026-01-01") - 1);
    const bool anew = !g.noRegister && !g.machine && !g.put && RegGetStr(HKEY_CURRENT_USER, g.regKey, kPartsFor) != all, ask = look || (anew && RegGetStr(HKEY_CURRENT_USER, g.regKey, kPartsAsked) != today);   // no-register: a test's install; put: without the network; machine: Setup or its script, which bring the parts themselves
    const auto run = [&](const std::wstring& what, HANDLE cancel) {
        return RunHidden(QuoteArg(exe) + L" --components " + what + L" --install-dir " + QuoteArg(InstallDir()) + facts + (g.testLoopback ? L" --test-loopback" : L"") + (g.beside ? L" --beside" : L"") + (SecondsLeft() ? Format(L" --within %d", SecondsLeft()) : L""), [](const std::string& l) { if (l.find("\"load\"") == l.npos) Log::Write(L"  parts: " + Widen(l)); }, cancel); };
    Log::Writef(L"the parts' newer versions and missing parts%s -> %d (2 = they wait, a player has them open)", ask ? L"" : L", what is loaded already", run(std::wstring(L"newest --by auto") + (ask ? L"" : L" --put") + (g.parentPid ? Format(L" --parent-pid %lu", g.parentPid) : L""), nullptr));   // it ends by itself with the player: an exchange that has begun is finished
    if (ask && !ParentGone()) RegSetStr(HKEY_CURRENT_USER, g.regKey, kPartsAsked, today);   // every start of a player comes here; the makers are asked once a day
    if (!anew || ParentGone()) return;
    if (const auto who = WinFs().Holders({ Dir(L"core"), Dir(L"filter"), Dir(L"runtime") })) { Log::Write(L"the rest of " + version + L"'s list waits: " + Widen(who.Why())); return; }
    const int rc = run(L"provision --by auto", g_cancelEvent);   // nobody asked: a part stays at its version, which only a trial changes
    Log::Writef(L"the parts of %s -> %d", version.c_str(), rc);
    if (rc == 0) RegSetStr(HKEY_CURRENT_USER, g.regKey, kPartsFor, all);
    else if (rc == 1 && !ParentGone()) { g_late = L"A part could not be fetched; it is tried again at the next check."; SetStatus(nullptr, RegGetStr(HKEY_CURRENT_USER, g.regKey, L"Message")); }
}

// Which methods work here is asked again after other files, a new driver or another card: by the installed updater (measure.cpp SelfTests), which ends at once where all is known, where a
// video is open or on a battery. The graphics card is used with no player open right after an update went in, and once after a new driver or card, right after a player has closed; never at
// a mere logon. So a run asks when it put files in, when a test waited for the card (card_wait.h), or when a player started it; where a film plays in that player it waits for its end first. What a new film stops goes on after the next one.
// true = nothing is left to ask, or the asking came to its end (what said nothing is tried again by the rule of three); false = it was stopped or could not begin: a film, the card, a battery, another run that measures
bool AskMethods(bool putIn, bool playing, bool waited) {
    const std::wstring exe = JoinPath(InstallDir(), kUpdaterExe);
    if (g.machine || (!putIn && !playing && !(waited && Unasked())) || !FileExists(exe)) return !Unasked();
    if (playing) {
        if (!Unasked()) return true;
        if (!ParentGone()) { Log::Write(L"methods nobody has asked about here: they are asked once the player has closed"); WaitForSingleObject(g_cancelEvent, INFINITE); }
        if (!Unasked() || FileExists(Dir(pm::install_root::kPendingJson))) return !Unasked();   // another run asked meanwhile; or an update goes in first, and that run asks
    }
    bool ended = false; const int rc = RunHidden(QuoteArg(exe) + L" --components measure --methods --install-dir " + QuoteArg(InstallDir()) + (g.beside ? L" --beside" : L"") + (SecondsLeft() ? Format(L" --within %d", SecondsLeft()) : L""), [&](const std::string& l) { ended = l.find("\"step\":\"got\"") != l.npos; Log::Write(L"  methods: " + Widen(l)); });
    Log::Writef(L"the methods nobody had asked about on this PC -> %d", rc);
    return ended;
}

// staging\ keeps the units pending.json names: an older release's, left there while Microsoft's server was unreachable, go.
// <unit>-<version> folders with a manifest only: one without is being filled (Setup), and the script has folders of its own there
void DropStaged() {
    const std::vector<Pending> waiting = ReadPending();
    std::vector<std::wstring> old;
    std::error_code ec;
    for (fs::directory_iterator d(Dir(L"staging"), ec), end; !ec && d != end; d.increment(ec)) {
        const std::wstring dir = d->path().wstring(), name = FileName(dir);
        if (std::any_of(std::begin(cl::kCatalogue), std::end(cl::kCatalogue), [&](auto& r) { return StartsWithI(name, Widen(r.id) + L"-"); }) && ReadManifest(dir).valid &&
            std::none_of(waiting.begin(), waiting.end(), [&](auto& p) { return _wcsicmp(FileName(Widen(p.staging)).c_str(), name.c_str()) == 0; })) old.push_back(dir);
    }
    for (auto& dir : old) { Log::Write(L"no longer needed: " + dir); RemoveTree(dir); }
}

bool Download(Plan& plan) {
    if (plan.upToDate) { DropStaged(); return true; }
    const std::wstring dl = Dir(L"download"), st = Dir(L"staging");
    EnsureDir(dl); EnsureDir(st);
    std::vector<Pending> pend;
    // the player that started this updater closed (--parent-pid): stop here, without an error status (resumes next time)
    auto stopped = [](const wchar_t* where) { Log::Write(std::wstring(L"the player closed: stopped ") + where + L" (it continues the next time)"); return false; };
    if (ParentGone()) return stopped(L"before the download");
    // room for the packages and what is unpacked from them, before the first byte: a package is no larger than its content, and the content about what
    // the installed unit takes now. What goes to previous\\ only changes its place
    uint64_t need = 0; for (auto& ch : plan.changes) need += 2 * TreeSize(UnitDir(*ch.row));
    if (const std::string why = cl::Room(InstallDir(), need); !why.empty()) { SetStatus(L"Error", L"The update could not be downloaded: " + Widen(why) + L"."); return false; }
    int idx = 0;
    for (auto& [row, c] : plan.changes) {
        idx++;
        const std::wstring name = Widen(c.name), ver = Widen(c.version);
        const std::wstring target = JoinPath(st, name + L"-" + ver);
        Manifest have = ReadManifest(target);
        std::string haveSha;
        const bool stagedBuild = c.manifestSha256.empty() || (Sha256File(JoinPath(target, L"manifest.txt"), haveSha) && _stricmp(haveSha.c_str(), c.manifestSha256.c_str()) == 0);
        if (have.valid && have.get("version") == c.version && stagedBuild && CheckManifestFiles(target, have, true).empty()) {
            Say(L"Already staged: " + name + L" " + ver);
            pend.push_back({ c.name, c.version, Narrow(target), plan.rel.release });
            continue;
        }
        const std::wstring url = ResolveUrl(plan.feed.url, plan.rel, c.url);
        Say(L"Downloading " + name + L" " + ver + L" from " + url);
        WinFs files; WinFetch fetch;
        fetch.feed = true; fetch.pr.cancel = &g_parentGone;
        fetch.onBytes = [&](uint64_t d, uint64_t t) { if (t) Prog(kFetchPct + int((kFetchedPct - kFetchPct) * d / t), Format(L"Downloading %s (%s of %s)", name.c_str(), HumanBytes(d).c_str(), HumanBytes(t).c_str())); };
        fs::path unpacked;
        const std::string why = cl::Open(dl, Narrow(url), c.sha256, {}, files, fetch, unpacked);   // as the component engine opens the installed release's package
        if (fetch.stopped || ParentGone()) return stopped(L"the download");
        if (!why.empty()) { SetStatus(L"Error", L"Download of " + name + L" " + ver + L" failed: " + (fetch.err.empty() ? Widen(why) : fetch.err)); return false; }
        const std::wstring tmp = unpacked.wstring();
        Manifest m = ReadManifest(tmp);
        std::wstring bad = CheckManifestFiles(tmp, m, true);
        std::string gotSha;
        if (bad.empty() && !c.manifestSha256.empty() && (!Sha256File(JoinPath(tmp, L"manifest.txt"), gotSha) || _stricmp(gotSha.c_str(), c.manifestSha256.c_str()) != 0))
            bad = L"manifest.txt does not match manifestSha256 in the release manifest";
        if (!m.valid || m.get("component") != c.name || m.get("version") != c.version || !bad.empty()) {
            RemoveTree(tmp);
            SetStatus(L"Error", L"The " + name + L" package does not match its manifest: " + (bad.empty() ? L"wrong component or version" : bad)); return false;
        }
        RemoveTree(target);
        if (!MoveDir(tmp, target)) { SetStatus(L"Error", L"Cannot stage " + target + L": " + ErrorText(GetLastError())); return false; }
        DeleteFileW((tmp + L".archive").c_str());
        pend.push_back({ c.name, c.version, Narrow(target), plan.rel.release });
        Say(L"Staged " + name + L" " + ver);
    }
    if (pend.empty()) { DropStaged(); SetStatus(L"UpToDate", L"Nothing to install."); return true; }
    // pending.json in row order (Apply names the installed and restored units in this order)
    std::stable_sort(pend.begin(), pend.end(), [](const Pending& a, const Pending& b) { return update::IndexOf(kUnits, a.name) < update::IndexOf(kUnits, b.name); });
    if (WritePending(pend)) DropStaged();
    std::wstring rv = Widen(plan.rel.release);
    SetStatus(L"Downloaded", PN + L" " + rv + L" is downloaded and installs when no player uses it.", &rv);
    Prog(kFetchedPct, L"Downloaded");
    return true;
}
}  // namespace pm::updater

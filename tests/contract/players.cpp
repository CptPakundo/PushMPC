// Module "players": contract check of logic/players/players.h on stand-in players in a folder of its own: the state each one is in, the list a page
// shows, and the one operation (what is refused before it, what it goes through, what it answers). No player of this PC is asked or changed.
#include "logic_test.h"
#include "../../logic/players/install.h"
#include <fstream>
#include <map>
#include "../../platform/os/players_pc.h"
#if defined(_WIN32)
#include "../../platform/os/player_files.h"
#include "../../logic/vrr/policy.h"   // kNvPlayers
#include "../../platform/store/own_root.h"
#endif
using namespace pm;
namespace fs = std::filesystem;

namespace {
struct FakePc : players::Pc {
    fs::path dir; std::vector<std::string> here, running; std::vector<std::string> entries;
    std::vector<fs::path> Files(const players::Row& r) const override {
        for (const std::string& p : here) if (p == r.player) return { dir / r.player / (r.file ? *r.file : "x") };
        return {}; }
    std::string Version(const fs::path&) const override { return "1.2.3"; }
    std::vector<std::string> Running() const override { return running; }
    bool Entry(const std::string& key, const std::string& value, int on) const override { const std::string e = key + "|" + value + "|" + std::to_string(on); for (const std::string& x : entries) if (x == e) return true; return false; }
    fs::path Place(std::string_view n) const override { return dir / (n == "HOME" ? "home" : "config"); }
};
void Put(const fs::path& p, const std::string& text) { fs::create_directories(p.parent_path()); std::ofstream(p, std::ios::binary) << text; }
}  // namespace

LOGIC_MODULE(players) {
    const fs::path scratch = fs::temp_directory_path() / ("pm-players-" + std::to_string(std::hash<std::string>{}(std::to_string(reinterpret_cast<uintptr_t>(&lt_counts_)))));
    const fs::path root = scratch / "install"; std::error_code ec;
    const auto report = [&](const char* name, const std::string& got, const std::string& want) { logic_test::Report(lt_counts_, got == want, name, __FILE__, __LINE__, "(got '" + got + "', want '" + want + "')"); };
    const char* const ax = "filter/PushMpcFilter.ax";
    const std::string hc = "Software\\MPC-HC\\MPC-HC\\Filters\\x64|Enabled|1", pot = "Software\\DAUM\\PotPlayerMini64\\Override|Disabled|0";
    const std::string mpv = R"j({"targets":[{"Kind":"mpvconf","Config":"a","Player":"mpv (a build)"},{"Kind":"shim","Config":"b","Player":"Plex-MPV-Shim"}]})j";
    const std::string both = R"j({"targets":[{"Player":"mpv"},{"Player":"SMPlayer"}]})j";

    // ---- states: one player, what lies in the install folder, what the player says
    struct StateRow { const char *name, *player; std::vector<std::pair<std::string, std::string>> files; std::vector<std::string> entries; const char* running; const char* want; const char* os = "win"; };
    const char* const hook = "mpvnative-installer/pushmpc-native.sh", *const block = "# >>> PushMPC managed: do not edit between these lines (PushMPC uninstall removes them)\n";
    const StateRow states[] = {
        { "found: no entry of ours", "mpc-hc", { { ax, "" } }, {}, "", "found" },
        { "found: only another player's entry", "mpc-hc", { { ax, "" } }, { pot }, "", "found" },
        { "connected: our entry is switched on", "mpc-hc", { { ax, "" } }, { hc }, "", "connected" },
        { "connected: PotPlayer's entry reads the other way round", "potplayer", { { ax, "" } }, { pot }, "", "connected" },
        { "repair: the module file is gone", "mpc-hc", {}, { hc }, "", "repair" },
        { "in use: the program runs", "mpc-hc", { { ax, "" } }, { hc }, "mpc-hc64", "connected+" },
        { "in use: known by its file alone", "kodi", {}, {}, "kodi", "found+" },
        { "connected: named in a route's record, with a note", "mpv", { { "mpv-integration.json", mpv }, { "vsplugin/manifest.txt", "x" } }, {}, "", "connected" },
        { "connected: by its other name", "plex-mpv-shim", { { "mpv-integration.json", mpv }, { "vsplugin/manifest.txt", "x" } }, {}, "", "connected" },
        { "found: another player of the record", "mpvnet", { { "mpv-integration.json", mpv }, { "vsplugin/manifest.txt", "x" } }, {}, "", "found" },
        { "connected: a record of one, as PowerShell writes it", "mpv", { { "mpv-integration.json", R"({"targets":{"Player":"mpv"}})" }, { "vsplugin/manifest.txt", "x" } }, {}, "", "connected" },
        { "found: a damaged record", "mpv", { { "mpv-integration.json", "{\"targets\":[" }, { "vsplugin/manifest.txt", "x" } }, {}, "", "found" },
        { "connected: a folder the state names", "vlc", { { install_root::kStateJsonA, "{\"vlcRoute\":\"@/vlc\"}" }, { "vlc/libpushmpc_plugin.dll", "x" } }, {}, "", "connected" },
        { "repair: that folder is empty", "vlc", { { install_root::kStateJsonA, "{\"vlcRoute\":\"@/vlc\"}" } }, {}, "", "repair" },
        { "repair: the player replaced the file beside it", "plex", { { install_root::kStateJsonA, "{\"plexNative\":\"t\"}" }, { "plexnative/manifest.txt", "x" } }, {}, "", "repair" },
        { "connected: Plex by its second way", "plex", { { "plex/plex.json", R"([{"Name":"Plex for Windows"}])" } }, {}, "", "connected" },
        { "Linux: nothing of ours", "mpv", { { "vsplugin/pushmpc_vs.so", "x" } }, {}, "", "found", "linux" },
        { "Linux: by the first way", "mpv", { { hook, "" }, { "mpvnative/pushmpc_hook.so", "" } }, {}, "", "connected native", "linux" },
        { "Linux: by the second way, a line of the record", "mpv", { { "install-state", "file|haruna|/h/a\nmpvconf|/h/.config/mpv/mpv.conf\n" }, { "vsplugin/pushmpc_vs.so", "x" } }, {}, "", "connected mpv-players", "linux" },
        { "Linux: the line of another player", "mpv", { { "install-state", "mpvconf|/h/.config/plex-mpv-shim/mpv.conf\n" }, { "vsplugin/pushmpc_vs.so", "x" } }, {}, "", "found", "linux" },
        { "Linux: the module is gone", "smplayer", { { "install-state", "file|smplayer|/h/.config/smplayer/smplayer.ini\n" } }, {}, "smplayer", "repair+ mpv-players", "linux" },
        { "Linux: a mark in the user's folder of settings", "kodi", { { "../config/pushmpc/kodi-addon.installed", "" } }, {}, "kodi.bin", "connected+ kodi-addon", "linux" },
        { "Linux: the snap's way", "plex", { { "../home/snap/plex-desktop/common/pushmpc/pushmpc_hook.so", "" } }, {}, "", "connected apps", "linux" },
        { "macOS: our block in mpv's settings", "mpv", { { "../config/mpv/mpv.conf", std::string("vo=gpu\n") + block } }, {}, "", "connected brew-setup", "mac" },
        { "macOS: mpv's settings without it", "mpv", { { "../config/mpv/mpv.conf", "vo=gpu\n" } }, {}, "", "found", "mac" },
        { "macOS: an update of the player took the file", "plex", { { "../home/Library/Application Support/PushMPC/plex-native/desktop/proxy.sha256", "x" } }, {}, "plex", "repair+ brew-setup", "mac" },
    };
    const std::string at = [&] { std::string s = stored::Text(root); for (char& c : s) if (c == '\\') c = '/'; return s; }();
    for (const StateRow& s : states) {
        fs::remove_all(scratch, ec);
        for (auto [rel, text] : s.files) { if (const size_t i = text.find('@'); i != text.npos) text.replace(i, 1, at); Put(root / rel, text); }
        FakePc pc; pc.dir = scratch; pc.here = { s.player }; pc.entries = s.entries; if (*s.running) pc.running = { s.running };
        const players::Row* r = players::Find(s.player, s.os);
        const players::Seen got = players::StateOf(pc, root, *r, pc.running);
        report(s.name, std::string(players::kStates[int(got.state)]) + (got.running ? "+" : "") + (*s.os != 'w' && got.by ? std::string(" ") + got.by->id : ""), s.want);
    }

    // ---- the list: who is here, who goes along, what is left out
    {
        fs::remove_all(scratch, ec); Put(root / "mpv-integration.json", mpv); Put(root / "vsplugin/manifest.txt", "x");
        FakePc pc; pc.dir = scratch; pc.here = { "mpv", "plex-mpv-shim", "zoom-player", "jellyfin-mpv-shim" };
        JValue v; std::string err, bad; const std::string text = players::ListJson(pc, root, "win");
        if (!JsonParse(text, v, err) || !v.get("rows")) bad = " not JSON: " + err;
        else for (const JValue& r : v.get("rows")->a) {
            const std::string id = r.str("id"), state = r.str("state");
            if (id == "mpv" && (state != "connected" || r.get("with")->a.size() != 1 || r.get("with")->a[0].s != "Plex MPV Shim" || r.str("version") != "1.2.3")) bad += " mpv";
            if (id == "kodi" && (state != "absent" || !r.get("needs")->a.empty() || !r.boolean("homepage"))) bad += " kodi";
            if (id == "kmplayer") bad += " a player that is not here and has no address is listed";
            if (id == "zoom-player" && state != "found") bad += " zoom-player";
            if (id == "zoom-player") bad += "!";
        }
        report("the list", bad, "!");
        report("the list on another system", players::ListJson(FakePc(), root, "linux").substr(0, 24), R"({"rows":[{"id":"mpv","na)");
    }
    for (const players::Row& a : players::kRows) for (const players::Row& b : players::kRows)   // a record's name means one player
        if (&a != &b && a.step >= 0 && a.step == b.step && !strcmp(a.os, b.os) && players::Called(b, a.name)) report("a name of two players", a.name, "");

    // ---- the operation: fails = the step does nothing
    struct RunRow { const char *name, *op, *player; bool connected, absent, running, fails; const char *way, *answer; };
    const RunRow runs[] = {
        { "connect goes through Setup's step", "connect", "mpc-hc", false, false, false, false, "mpc-hc in", R"("ok": true, "why": "")" },
        { "disconnect goes through Setup's step", "disconnect", "mpc-hc", true, false, false, false, "mpc-hc out", R"("ok": true, "why": "")" },
        { "a player that runs is not touched", "connect", "mpc-hc", false, false, true, false, "", R"("ok": false, "inUse": true, "why": "MPC-HC is running: close it first")" },
        { "a step that did nothing is no success", "connect", "mpc-hc", false, false, false, true, "mpc-hc in", R"("ok": false, "why": "it said so")" },
        { "a player that is not here", "connect", "mpc-hc", false, true, false, false, "", R"("ok": false, "why": "MPC-HC is not on this PC")" },
        { "connected already", "connect", "mpc-hc", true, false, false, false, "", R"("ok": true, "why": "")" },
        { "disconnected already", "disconnect", "mpc-hc", false, false, false, false, "", R"("ok": true, "why": "")" },
        { "repair never connects", "repair", "mpc-hc", false, false, false, false, "", R"("ok": false, "why": "MPC-HC is not connected")" },
        { "a step with a component row goes through it", "connect", "mpv", false, false, false, false, "vsplugin install", R"("ok": true, "why": "")" },
        { "its disconnect too", "disconnect", "mpv", true, false, false, false, "vsplugin uninstall", R"("ok": true, "why": "")" },
        { "its repair too", "repair", "mpv", true, false, false, false, "vsplugin repair", R"("ok": true, "why": "")" },
        { "a disconnect waits for those it takes along", "disconnect", "mpv", true, false, true, false, "", R"("ok": false, "inUse": true, "why": "SMPlayer is running: close it first")" },
        { "a word that is no operation", "remove", "mpc-hc", true, false, false, false, "", "64" },
        { "a word that is no player", "connect", "nope", false, false, false, false, "", "64" },
    };
    if (players::Find("mpc-hc")) for (const RunRow& r : runs) {
        fs::remove_all(scratch, ec);
        FakePc pc; pc.dir = scratch; if (!r.absent) pc.here = { r.player }; if (r.running) { pc.running = { "mpc-hc64", "smplayer" }; pc.here.push_back("smplayer"); }
        const bool part = !strcmp(r.player, "mpv");
        const auto set = [&](bool in) {
            if (!part) { Put(root / ax, ""); pc.entries = in ? std::vector<std::string>{ hc } : std::vector<std::string>{}; }
            else if (in) { Put(root / "mpv-integration.json", r.running ? both : mpv); Put(root / "vsplugin/manifest.txt", "x"); }
            else fs::remove_all(root, ec); };
        if (r.connected) set(true);
        std::string way, answer;
        const int rc = players::Run(pc, root, r.op, r.player, {
            [&](const components::Item& i, const char* op) { way = std::string(i.id) + " " + op; set(std::string_view(op) != "uninstall"); return 0; },
            [&](const players::Step& s, bool in, std::string& why) { way = std::string(s.id) + (in ? " in" : " out"); if (r.fails) why = "it said so"; else set(in); return 0; },
            [&](const std::string& l) { answer = l; } });
        const std::string want = !strcmp(r.answer, "64") ? "" : std::string("{\"op\": \"") + r.op + "\", \"id\": \"player/" + r.player + "\", " + r.answer + "}";
        report(r.name, way + "#" + answer, std::string(r.way) + "#" + want);
        report(r.name, std::to_string(rc), want.empty() ? "64" : want.find("\"ok\": true") != want.npos ? "0" : "1");
    }
    // ---- the operation on Linux, where a player can have several ways: takes = the parts that do something, the others find nothing for them here
    struct WayRow { const char *name, *op, *player, *state, *running, *takes, *way, *answer; };
    const WayRow ways[] = {
        { "Linux: the first way does it", "connect", "mpv", "", "", "native mpv-players", "native install", R"("ok": true, "why": "")" },
        { "Linux: nothing for the first way, then the second", "connect", "mpv", "", "", "mpv-players", "native install,mpv-players install", R"("ok": true, "why": "")" },
        { "Linux: no way does it", "connect", "mpv", "", "", "", "native install,mpv-players install", R"("ok": false, "why": "mpv could not be connected")" },
        { "Linux: the disconnect takes the way that connected it", "disconnect", "mpv", "mpvconf|/h/mpv/mpv.conf\n", "", "", "mpv-players uninstall", R"("ok": true, "why": "")" },
        { "Linux: those of the way that connected it, not of the first", "disconnect", "mpv", "mpvconf|/h/mpv/mpv.conf\nfile|smplayer|/h/b\n", "smplayer", "", "", R"("ok": false, "inUse": true, "why": "SMPlayer is running: close it first")" },
        { "Linux: and waits for those it takes along", "disconnect", "haruna", "file|haruna|/h/a\nfile|smplayer|/h/b\n", "smplayer", "", "", R"("ok": false, "inUse": true, "why": "SMPlayer is running: close it first")" },
    };
    for (const WayRow& r : ways) {
        fs::remove_all(scratch, ec);
        FakePc pc; pc.dir = scratch; pc.here = { "mpv", "smplayer", "haruna" }; if (*r.running) pc.running = { r.running };
        if (*r.state) { Put(root / "install-state", r.state); Put(root / "vsplugin/pushmpc_vs.so", "x"); }
        std::string way, answer;
        players::Run(pc, root, r.op, r.player, {
            [&](const components::Item& i, const char* op) {
                way += (way.empty() ? "" : ",") + std::string(i.id) + " " + op;
                if (std::string_view(op) == "uninstall") fs::remove_all(root, ec);
                else if (std::string_view(r.takes).find(i.id) == std::string_view::npos) return 0;
                else if (!strcmp(i.id, "native")) { Put(root / hook, ""); Put(root / "mpvnative/pushmpc_hook.so", ""); }
                else { Put(root / "install-state", "mpvconf|/h/mpv/mpv.conf\n"); Put(root / "vsplugin/pushmpc_vs.so", "x"); }
                return 0; },
            [&](const players::Step& s, bool, std::string&) { way += std::string("Setup's ") + s.id; return 0; },
            [&](const std::string& l) { answer = l; } }, "linux");
        report(r.name, way + "#" + answer, std::string(r.way) + "#{\"op\": \"" + r.op + "\", \"id\": \"player/" + r.player + "\", " + r.answer + "}");
    }
    {   // the one detection of Linux and macOS, on a folder of this run's own: file by file, then any path that is there; a bundle's version
        struct Here : players::PosixPc { fs::path dir; fs::path Place(std::string_view n) const override { return n == "HOME" || n == "DATA" ? dir : fs::path(); } } pc; pc.dir = scratch;
        fs::remove_all(scratch, ec); Put(scratch / "a" / "two", ""); Put(scratch / "b" / "one", ""); Put(scratch / "X.app/Contents/Info.plist", "<key>CFBundleShortVersionString</key>\n\t<string>1.4.2</string>");
        const char* const path[] = { "%HOME%/a", "%NOWHERE%/a", "%HOME%/b", nullptr }, *const file[] = { "one", "two", nullptr }, *const app[] = { "%HOME%/X.app", "%HOME%/Y.app", nullptr };
        const auto found = [&](const char* const* p, const char* const* f) { players::Row row{}; row.path = p; row.file = f; std::string s; for (const fs::path& x : pc.Files(row)) s += (s.empty() ? "" : " ") + x.lexically_relative(scratch).generic_string(); return s; };
        report("Linux and macOS: file by file", found(path, file), "b/one a/two");
        report("Linux and macOS: any path that is there", found(app, nullptr) + " " + pc.Version(scratch / "X.app"), "X.app 1.4.2");
        int hub = 0, shutHere = 0;   // a player that is there from Flathub alone: the file flatpak starts it by; an id nobody should take is no player
        for (const players::Row& r : players::kRows) for (int i = 0; i < r.sourceCount; i++) {
            if (std::string_view(r.sources[i].kind) != "flatpak-user") continue;
            fs::remove_all(scratch, ec); const std::string rel = std::string("flatpak/exports/bin/") + r.sources[i].id; Put(scratch / rel, "");
            const bool taken = std::string_view(r.sources[i].state) != "rejected"; hub += taken;
            std::string got; for (const fs::path& f : pc.Files(r)) if (const std::string at = f.lexically_relative(scratch).generic_string(); at.starts_with("flatpak/")) got += at;
            report(r.sources[i].id, got, taken ? rel : "");
            // one that takes nothing from outside, here alone and beside the system's own
            players::Row alone = r; const char* const own[] = { "%HOME%/own", nullptr }, *const program[] = { "player", nullptr }; alone.path = own; alone.file = program;
            const bool shut = players::Shut(pc, alone); Put(scratch / "own/player", ""); shutHere += shut;
            CHECK_MSG(shut == r.sources[i].shut && !players::Shut(pc, alone), "%s: alone %d, want %d", r.sources[i].id, shut, r.sources[i].shut);
        }
        report("Flathub's players", (hub > 10 ? "all" : std::to_string(hub)) + ", " + (shutHere > 3 ? "some" : std::to_string(shutHere)) + " shut", "all, some shut");
    }
    // ---- the install: a drawn package manager that writes what it brings into the folder; nothing is fetched. did = what it was asked, in order
    const std::string good = "PackageVersion: 3.0.21\r\nInstallers:\r\n- Architecture: x64\r\n  InstallerUrl: https://download.videolan.org/vlc/vlc.exe\r\n  InstallerSha256: AB12\r\n";
    const auto with = [&](const char* from, const char* to) { std::string s = good; const size_t i = s.find(from); return i == s.npos ? std::string("no such text") : s.replace(i, strlen(from), to); };
    struct BuyRow { const char* name; std::string text; unsigned get, run; const char* signer; bool here, running, sees; const char *did, *why; };
    const BuyRow buys[] = {
        { "installed: address, hash and signer are right", good, 0, 0, "VideoLAN", false, false, true, "get sign run 3.0.21", "" },
        { "installed: a source without a signer", good, 0, 0, nullptr, false, false, true, "get run 3.0.21", "" },
        { "a wrong signature", good, 0, 0, "Someone else", false, false, true, "get sign", "badSigner" },
        { "a wrong hash", with("AB12", "AB13"), 0, 0, nullptr, false, false, true, "get", "badHash" },
        { "a wrong address", with("download.videolan.org", "download.videolan.org.example.org"), 0, 0, nullptr, false, false, true, "get", "badHost" },
        { "an address that leaves its folder", with("/vlc/vlc.exe", "/vlc/../../x.exe"), 0, 0, nullptr, false, false, true, "get", "badHost" },
        { "an address without https", with("https:", "http:"), 0, 0, nullptr, false, false, true, "get", "badHost" },
        { "a version that carries an option", with("3.0.21", "3 --force"), 0, 0, nullptr, false, false, true, "get", "noFile" },
        { "no description", "", 0, 0, nullptr, false, false, true, "get", "noFile" },
        { "no network", good, 0x8A150008u, 0, nullptr, false, false, true, "get", "noNetwork" },
        { "cancelled", good, 0, 0x8A15010Cu, nullptr, false, false, false, "get run 3.0.21", "cancelled" },
        { "an end nobody knows", good, 0, 5, nullptr, false, false, false, "get run 3.0.21", "the installer ended with code 0x00000005" },
        { "it says it is done, and the player is not there", good, 0, 0, nullptr, false, false, false, "get run 3.0.21", "notSeen" },
        { "already there", good, 0, 0, nullptr, true, false, true, "", "present" },
        { "the player runs", good, 0, 0, nullptr, false, true, true, "", "VLC is running: close it first" },
    };
    for (const BuyRow& b : buys) {
        fs::remove_all(scratch, ec);
        const players::Row* r = players::Find("vlc", "windows"); players::Way way = players::WayOf(*r);
        players::Source s = *way.source; s.signer = b.signer; way.source = &s;
        FakePc pc; pc.dir = scratch; if (b.here) pc.here = { "vlc" }; if (b.running) pc.running = { "vlc" };
        std::string did, answer; const fs::path dir = scratch / "get";
        const auto add = [&](const std::string& w) { did += (did.empty() ? "" : " ") + w; };
        players::Install(pc, root, r, way, { dir,
            [&](const players::Tool&, const std::string& args, std::string&) {
                const bool get = args.starts_with("download --id VideoLAN.VLC --download-directory \"" + stored::Text(dir) + "\"");
                if (get) { add("get"); Put(dir / "vlc.exe", "x"); if (!b.text.empty()) Put(dir / "vlc.yaml", b.text); return int(b.get); }
                const size_t v = args.find("--version "); add(args.starts_with("install --id VideoLAN.VLC ") && v != args.npos ? "run " + args.substr(v + 10, args.find(' ', v + 10) - v - 10) : "? " + args);
                if (b.sees) pc.here = { "vlc" };
                return int(b.run); },
            [](const fs::path&) { return std::string("ab12"); },
            [&](const fs::path&, const char* signer, std::string& who) { add("sign"); who = "VideoLAN"; return who == signer; },
            [&](const std::string& l) { answer = l; } });
        JValue v; std::string err; JsonParse(answer, v, err);
        report(b.name, did + "#" + v.str("why") + (v.boolean("ok") ? "#ok" : ""), std::string(b.did) + "#" + b.why + (*b.why ? "" : "#ok"));
        if (fs::exists(dir)) report(b.name, "its folder stays", "");
    }
    // the same module over the other systems' package managers, drawn: what get prints decides; run = the whole command line it was given
    const std::string sha(64, 'a');
    const auto cask = [&](const std::string& url, const std::string& hash) { return R"({"formulae":[],"casks":[{"token":"vlc","url":")" + url + R"(","sha256":")" + hash + R"(","url_specs":{}}]})"; };
    const auto bottle = [&](const char* second) { return R"({"formulae":[{"urls":{"stable":{"url":"https://example.org/s.tgz","checksum":"x"}},"bottle":{"stable":{"files":{"a":{"url":"https://ghcr.io/v2/a","sha256":")" + sha + R"("},"b":{"url":")" + second + R"(","sha256":")" + sha + R"("}}}}}],"casks":[]})"; };
    struct OtherRow { const char *name, *os, *player; std::string said; const char *ran, *why; };
    const OtherRow others[] = {
        { "a cask at its maker's address, with a hash", "macos", "vlc", cask("https://get.videolan.org/vlc/v.dmg", sha), "install --cask vlc", "" },
        { "a cask without a hash", "macos", "vlc", cask("https://get.videolan.org/vlc/v.dmg", "no_check"), "", "badHash" },
        { "a cask from elsewhere", "macos", "vlc", cask("https://example.org/v.dmg", sha), "", "badHost" },
        { "a listing that is none", "macos", "vlc", "Error: no network", "", "noFile" },
        { "a formula's every bottle", "macos", "mpv", bottle("https://ghcr.io/v2/b"), "install --formula mpv", "" },
        { "one bottle from elsewhere", "macos", "mpv", bottle("https://example.org/v2/b"), "", "badHost" },
        { "the allowed repository under the user's own name", "linux", "plex", "mine https://example.org/repo/\nhub https://dl.flathub.org/repo/\n", "install --user --noninteractive hub tv.plex.PlexDesktop", "" },
        { "a repository that only looks like it", "linux", "plex", "flathub https://dl.flathub.org.example.org/repo/\n", "", "badHost" },
        { "no repository", "linux", "plex", "", "", "badHost" },
    };
    for (const OtherRow& o : others) {
        FakePc pc; pc.dir = scratch; std::string ran, answer; bool asked = false;
        const players::Row* r = players::Find(o.player, o.os); const players::Way way = players::WayOf(*r);
        players::Install(pc, root, r, way, { scratch / "get",
            [&](const players::Tool&, const std::string& args, std::string& said) { if (!asked) { asked = true; said = o.said; return 0; } ran = args; pc.here = { o.player }; return 0; },
            nullptr, nullptr, [&](const std::string& l) { answer = l; } });
        JValue v; std::string err; JsonParse(answer, v, err);
        report(o.name, ran + "#" + v.str("why"), std::string(o.ran) + "#" + o.why);
    }
#if defined(_WIN32)
    {   // the programs of the variable-refresh switch, each the row of its player (players::FindPlayer asks that row)
        std::string s; for (const wchar_t* exe : vrr::kNvPlayers) { const players::Row* r = players::RowOfExe(exe); s += std::string(s.empty() ? "" : " ") + (r ? r->player : "-"); }
        report("every program of the variable-refresh switch has its player's row", s + (players::RowOfExe(L"mpv") ? " +" : ""), "mpc-hc mpc-be potplayer mpv mpvnet vlc");
    }
    {   // the one detection, on a folder and a key of this run's own: a registry value (the file, or its folder), then the paths; file by file; never a
        // skipped folder; a row without a file takes any path that is there
        test::OwnRoot own(L"players-find");
        const fs::path dir = fs::path(own.data); Put(dir / "a" / "two.exe", ""); Put(dir / "b" / "one.exe", ""); Put(dir / "c" / "one.exe", "");
        const std::wstring a = (dir / "a").wstring() + L"\\", b = (dir / "b" / "one.exe").wstring();
        RegSetKeyValueW(HKEY_CURRENT_USER, own.root.c_str(), L"Dir", REG_SZ, a.c_str(), DWORD((a.size() + 1) * sizeof(wchar_t)));
        RegSetKeyValueW(HKEY_CURRENT_USER, own.root.c_str(), L"Exe", REG_SZ, b.c_str(), DWORD((b.size() + 1) * sizeof(wchar_t)));
        const std::string key = "HKCU\\" + stored::Bytes(own.root), dirKey = key + "|Dir", exeKey = key + "|Exe", none = key + "|None";
        const char* const reg[] = { dirKey.c_str(), none.c_str(), exeKey.c_str(), nullptr }, *const path[] = { "%PUSHMPC_DATA_DIR%\\c", "%PUSHMPC_NO_SUCH%\\c", nullptr },
            *const file[] = { "one.exe", "two.exe", nullptr }, *const any[] = { "%PUSHMPC_DATA_DIR%\\a", "%PUSHMPC_DATA_DIR%\\d", nullptr };
        const auto found = [&](const char* const* r, const char* const* p, const char* const* f, const char* const* skip) {
            players::Row row{}; row.reg = r; row.path = p; row.file = f; row.skip = skip; std::string s;
            for (const std::wstring& x : players::FindPlayerFiles(row)) s += (s.empty() ? "" : " ") + fs::path(x).lexically_relative(dir).generic_string();
            return s; };
        report("the detection: registry, then paths, file by file", found(reg, path, file, nullptr), "b/one.exe c/one.exe a/two.exe");
        report("the detection: a skipped folder", found(reg, path, file, path), "b/one.exe a/two.exe");
        const players::Row* mpv = players::RowOfExe(L"mpv.exe"); const std::wstring svp = players::ExpandDetectPath("%ProgramFiles%\\SVP 4\\mpv64")[0];
        const std::wstring sm = players::ExpandDetectPath("%ProgramFiles%\\SMPlayer\\mpv")[0] + L"\\mpv.exe";   // a supported player's engine: skipped where we install, but switched
        report("SMPlayer's mpv is SMPlayer", std::string(players::Skipped(*mpv, sm) ? "s" : "-") + (players::NoPlayers(*mpv, sm) ? "n" : "-") + (players::NoPlayers(*mpv, svp + L"\\mpv.exe") ? "n" : "-"), "s-n");
        std::string sk; for (const std::wstring& p : { svp, svp + L"\\mpv.exe", svp + L"x\\mpv.exe", std::wstring(L"C:\\mpv\\mpv.exe") }) sk += players::Skipped(*mpv, p) ? 's' : '-';
        report("another program's own mpv is not the user's player", sk, "ss--");
        report("the detection: any path that is there", found(nullptr, any, nullptr, nullptr), "a");
    }
    {   // the one Windows reader of a filter entry, on a key of this run's own
        test::OwnRoot own(L"players");
        const std::wstring key = own.root + L"\\Filters"; const DWORD on = 1;
        const auto entry = [&](const wchar_t* id) { RegSetKeyValueW(HKEY_CURRENT_USER, (key + L"\\0001").c_str(), L"CLSID", REG_SZ, id, DWORD((wcslen(id) + 1) * sizeof(wchar_t))); };
        RegSetKeyValueW(HKEY_CURRENT_USER, (key + L"\\0001").c_str(), L"Enabled", REG_DWORD, &on, sizeof on);
        entry(L"{00000000-0000-0000-0000-000000000000}"); const bool other = players::FilterEntryOn(key, L"Enabled", 1);
        entry(names::kFilterClsid); const bool ours = players::FilterEntryOn(key, L"Enabled", 1), off = players::FilterEntryOn(key, L"Enabled", 0), none = players::FilterEntryOn(key + L"x", L"Enabled", 1);
        report("a filter entry is ours and switched on", std::to_string(other) + std::to_string(ours) + std::to_string(off) + std::to_string(none), "0100");
    }
#endif
    fs::remove_all(scratch, ec);
}

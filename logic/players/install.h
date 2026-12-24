// logic/players/install.h: one player installed from the one source its table row offers (schema/players.json sources, kinds tool), checked before
// anything runs. Pure apart from what a host injects (Pc, Buy).
//   WayOf    (players.h) the source and the program that brings it (a package manager of this system); none = the player's homepage is all there is.
//   Install  refused when the player is there or runs. The program first brings the file into an empty folder of ours; its description (beside it)
//            must name an address the row allows and the SHA-256 we measure, and the file must be signed by the row's signer where it names one.
//            Only then the program installs that very version. A player's settings are not touched, and nothing is connected.
//            A program that holds a file to its own listing (Homebrew), or takes only signed packages (Flatpak), is asked for that first: every
//            address it would fetch must be an allowed one with a hash, or the repository must be the allowed one (players.json installAbout).
// An end is a word of players.json page ends.
#pragma once
#include "players.h"
#include <fstream>

namespace pm { namespace players {

// an address of the source's own: https, a listed host and path in front, no way out of it
inline bool Allowed(const Source& s, const std::string& url)
{
    for (auto h = s.hosts; h && *h; ++h) if (Lower(url).starts_with("https://" + Lower(*h) + "/") && url.find("..") == url.npos) return true;
    return false;
}
// what a package manager brought: the one file, and what its description says of it ("Key: value" lines; every address with the hash after it)
struct Got { fs::path file; std::string version; std::vector<std::pair<std::string, std::string>> from; };
inline Got ReadGot(const fs::path& dir)
{
    Got g; std::error_code e; int files = 0;
    for (const auto& f : fs::directory_iterator(dir, e)) {
        if (!f.is_regular_file(e)) continue;
        if (f.path().extension() != ".yaml") { g.file = f.path(); ++files; continue; }
        std::ifstream in(f.path(), std::ios::binary);
        for (std::string l; std::getline(in, l);) {
            const size_t a = l.find_first_not_of(" -"), c = a == l.npos ? a : l.find(": ", a);
            if (c == l.npos) continue;
            const std::string k = l.substr(a, c - a); std::string v = l.substr(c + 2);
            while (!v.empty() && (v.back() == '\r' || v.back() == ' ' || v.back() == '"' || v.back() == '\'')) v.pop_back();
            if (!v.empty() && (v[0] == '"' || v[0] == '\'')) v.erase(0, 1);
            if (k == "PackageVersion") g.version = v;
            if (k == "InstallerUrl") g.from.push_back({ v, "" });
            if (k == "InstallerSha256" && !g.from.empty()) g.from.back().second = Lower(v);
        }
    }
    if (files != 1) g.file.clear();
    return g;
}
// every address of a listing (JSON) with its hash: the objects that name both
inline void Listed(const JValue& v, Got& g)
{
    if (v.get("url") && v.get("sha256")) g.from.push_back({ v.str("url"), v.str("sha256") });
    for (const JValue& x : v.a) Listed(x, g);
    for (const auto& [k, x] : v.o) Listed(x, g);
}
struct Buy {
    fs::path dir;                                                                             // an empty folder of ours; gone afterwards
    std::function<int(const Tool&, const std::string& args, std::string& said)> run;          // the program, hidden; its exit code and what it printed
    std::function<std::string(const fs::path&)> hash;                                         // a file's SHA-256, small letters
    std::function<bool(const fs::path&, const char* signer, std::string& who)> signedBy;
    std::function<void(const std::string&)> out;                                              // one JSON line
};
inline bool Plain(const std::string& w)   // a word from outside that may stand on a command line
{
    return !w.empty() && w[0] != '-' && w.find_first_not_of("0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ.+-_") == w.npos;
}
// the checks, each "" or the end it comes to: file = what was brought, listing = what would be fetched, remote = where it would come from
inline std::string CheckFile(const Source& s, const Buy& buy, std::string& version)
{
    const Got g = ReadGot(buy.dir); version = g.version;
    if (g.file.empty() || !Plain(version)) return "noFile";
    const std::string got = buy.hash(g.file); const std::string* url = nullptr;
    for (const auto& [u, sha] : g.from) if (!sha.empty() && sha == got) url = &u;
    if (!url) return "badHash";
    if (!Allowed(s, *url)) return "badHost";
    std::string who;
    if (s.signer && !buy.signedBy(g.file, s.signer, who)) return "badSigner";
    return "";
}
inline std::string CheckListing(const Source& s, const std::string& said)
{
    constexpr size_t kSha256Hex = 64;
    JValue v; std::string err; Got g;
    if (JsonParse(said, v, err)) Listed(v, g);
    for (const auto& [u, sha] : g.from) {
        if (sha.size() != kSha256Hex || sha.find_first_not_of("0123456789abcdefABCDEF") != sha.npos) return "badHash";
        if (!Allowed(s, u)) return "badHost";
    }
    return g.from.empty() ? "noFile" : "";
}
inline std::string CheckRemote(const Source& s, const std::string& said, std::string& remote)
{
    std::istringstream in(said);
    for (std::string name, at; in >> name >> at;) if (Plain(name) && Allowed(s, at)) { remote = name; return ""; }
    return "badHost";
}
inline int Install(const Pc& pc, const fs::path& root, const Row* r, const Way& way, const Buy& buy)
{
    if (!r || !way.tool) return 64;
    const Source& s = *way.source;
    const auto end = [&](const std::string& why, bool inUse = false) {
        buy.out(std::string("{\"op\": \"install\", \"id\": \"") + kRunId + r->player + "\", \"ok\": " + (why.empty() ? "true" : "false") + (inUse ? ", \"inUse\": true" : "") + ", \"why\": " + Quoted(why) + "}");
        return why.empty() ? 0 : 1;
    };
    std::string said;
    const auto run = [&](const char* args, const std::string& version, const std::string& remote = "") {   // "" = it did what it was asked, else how it ended
        std::string a = args; const std::pair<const char*, std::string> put[] = { { "{id}", s.id }, { "{dir}", stored::Text(buy.dir) }, { "{version}", version }, { "{remote}", remote } };
        for (const auto& [k, v] : put) if (const size_t i = a.find(k); i != a.npos) a.replace(i, strlen(k), v);
        const unsigned rc = unsigned(buy.run(*way.tool, a, said));
        for (int i = 0; i < way.tool->endCount; i++) if (way.tool->ends[i].code == rc) return std::string(way.tool->ends[i].say);
        char code[16]; std::snprintf(code, sizeof code, "0x%08X", rc);
        return rc ? std::string("the installer ended with code ") + code : std::string();
    };
    const Seen before = StateOf(pc, root, *r, pc.Running());
    if (before.state != State::Absent) return end("present");
    if (before.running) return end(std::string(r->name) + " is running: close it first", true);
    std::error_code e; fs::remove_all(buy.dir, e); fs::create_directories(buy.dir, e);
    const std::shared_ptr<void> gone(nullptr, [&](void*) { std::error_code x; fs::remove_all(buy.dir, x); });
    if (const std::string why = run(way.tool->get, ""); !why.empty()) return end(why);
    const std::string_view check = way.tool->check; std::string version, remote;
    if (const std::string why = check == "remote" ? CheckRemote(s, said, remote) : check == "listing" ? CheckListing(s, said) : CheckFile(s, buy, version); !why.empty()) return end(why);
    if (const std::string why = run(way.tool->run, version, remote); !why.empty()) return end(why);
    return end(StateOf(pc, root, *r, {}).state == State::Absent ? "notSeen" : "");
}

} }  // namespace pm::players

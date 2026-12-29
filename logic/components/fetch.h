// logic/components/fetch.h: how the bytes of a pinned file come here: what the host injects (Fetch), and the members of a distant zip loaded by
// address range, without the rest of it. Pure apart from the host's calls.
//   Read     what one answer said, from its header lines (the same on every system)
//   Remote   one file on a server. Load brings the bytes [from, from + count), redirects and cuts included. Every answer must be a part (206), start
//            where it was asked to and speak of the same file as the first one (length, entity tag); else Whole: this server gives no parts of it,
//            and the caller takes the whole archive. What came before is never joined to another file's bytes.
//   Ranges   the pinned members of a zip: its length, its directory, then one request per run of neighbours. Each is judged by the caller's
//            judge (its SHA-256) as soon as its run is here; one that is wrong stops the rest.
#pragma once
#include "../update/update.h"
#include "components.h"
#include "release_list.h"
#include "trust.h"
#include "zip.h"
#include <charconv>
#include <chrono>
#include <functional>
#include <set>
#include <thread>

namespace pm { namespace components {
// archive = the SHA-256 of the archive at url that holds the file as from ("" = url is the file itself); load = the bytes it costs from there, as
// far as the pin data says; also = the same file at other addresses; hosts = where a server may send us on to, beside itself;
// copy = the file another row put there, beside which this one belongs (its pin is whatever that file is); text = what the file says (no download)
struct Address { std::string url, from, archive; uint64_t load = 0; bool operator==(const Address& o) const { return url == o.url && archive == o.archive; } };
struct Pinned { std::string rel, url, sha256; uint64_t size = 0; std::string from, archive, signer, copy, text; uint64_t load = 0; std::vector<Address> also; std::vector<std::string> hosts; };
inline uint64_t Cost(const Pinned& p) { return p.load ? p.load : p.size; }
struct Fetch {
    virtual bool Get(const Pinned& p, const fs::path& to) = 0;   // p.url's bytes in the file to
    virtual void Have(const Pinned&, const fs::path&) {}   // the file to, where this PC holds p.url's bytes already
    virtual bool Near(const Pinned&, const fs::path&) { return false; }   // the file to, where another program here may have the same one: its hash is judged as a loaded one's
    // ONE request for the bytes [from, from + count) of url, no redirect followed: head = the answer's header lines, part = its body, only of a 206 and at
    // most count bytes, as far as it came. false = the host does not ask (an address it refuses, the player closed)
    virtual bool Range(const std::string&, uint64_t, uint64_t, const fs::path&, std::string&) { return false; }
    virtual bool Unpack(const fs::path&, const std::vector<std::string>&, const fs::path&) { return false; }   // these members of an archive, with their paths, into a folder
    virtual bool Signed(const fs::path&, const std::string&) { return false; }   // the program file is validly signed by this name
    // for a version no pin of ours knows: one request for a small page, its status (0 = none came); a file's digest of another kind than SHA-256 (trust.h);
    // who signed a program file, and whether that still holds (the certificate's maker is asked)
    virtual int Page(const std::string&, std::string&) { return 0; }
    virtual std::string Digest(const fs::path&, const std::string&) { return ""; }
    virtual discover::Sign Signer(const fs::path&, std::string&) { return discover::Sign::None; }
    bool stopped = false;         // the user, or the player that started this, ended it
    std::set<std::string> shut;   // the servers (discover::Host) that said "too often" in this run: asked nothing more
    // who answers in this run. A server that never did is asked nothing more once its tries are used up; and after the first such one, while nobody has
    // answered at all, no request waits for a second try: there is no network
    std::set<std::string> heard, silent;
    void Answered(const std::string& url, bool did) { const std::string h = discover::Host(url); if (did) { heard.insert(h); silent.erase(h); } else if (!heard.count(h)) silent.insert(h); }
    bool Dead(const std::string& url) const { return silent.count(discover::Host(url)) > 0; }
    bool NoNetwork() const { return !silent.empty() && heard.empty(); }
    struct Held { fs::path at; bool staged = false; };   // staged: it waits for this very exchange, which moves it: no second copy of it
    std::map<std::string, Held> holds;   // files this PC holds already, by SHA-256 in upper case (Bring takes a staged one as it lies and copies the others; what they are is asked again)
    Rsa rsa;   // how this system checks a signature (none = no signed list is read)
    // the bytes loaded so far and the bytes this takes in all; a host calls Coming within a request, done = of that one
    std::function<void(uint64_t, uint64_t)> onBytes; uint64_t loaded = 0, total = 0;
    void Coming(uint64_t done, uint64_t of = 0) { if (onBytes) onBytes(loaded + done, std::max(total, loaded + std::max(done, of))); }
    void Came(uint64_t n) { loaded += n; total = std::max(total, loaded); Coming(0); }
    virtual ~Fetch() = default;
};
inline constexpr int kTries = 6, kWaitMs = 1500, kHops = 10;   // how often a cut download goes on, part or whole (pm_net.cpp), and the wait before the second try, twice that before the third; as many redirects as WinHTTP follows by itself

using update::Below; using update::PlainRel;   // the one path guard

struct Answer { int status = 0; uint64_t from = 0, length = 0; std::string tag, to; };   // length: of the whole file; to: where it sends us
inline uint64_t Number(std::string_view t) { uint64_t n = 0; t.remove_prefix(std::min(t.size(), t.find_first_not_of(' '))); std::from_chars(t.data(), t.data() + t.size(), n); return n; }   // the digits it starts with, or 0
inline Answer Read(const std::string& head) {
    Answer a; std::istringstream in(head);
    for (std::string l; std::getline(in, l);) {
        while (!l.empty() && std::isspace(uint8_t(l.back()))) l.pop_back();
        if (l.rfind("HTTP/", 0) == 0) { a = {}; a.status = int(Number(std::string_view(l).substr(std::min(l.size(), l.find(' '))))); continue; }   // a proxy's lines, a "continue": the last answer counts
        const size_t colon = l.find(':'); if (colon == l.npos) continue;
        const size_t v = l.find_first_not_of(" \t", colon + 1); const std::string value = v == l.npos ? "" : l.substr(v);
        const auto is = [&](std::string_view n) { return update::EqI(std::string_view(l).substr(0, colon), n); };
        if (is("ETag")) a.tag = value;
        if (is("Location")) a.to = value;
        if (is("Content-Range")) {   // bytes <first>-<last>/<length>
            const std::string_view r = value; const size_t slash = std::min(r.size(), r.find('/') + 1);
            a.from = Number(r.substr(std::min(r.size(), r.find(' ')))); a.length = slash ? Number(r.substr(slash)) : 0;
        }
    }
    return a;
}
struct Url { std::string scheme, host, site; };   // site: scheme, host and port
inline Url Split(const std::string& u) {
    const size_t at = u.find("://"), host = at == u.npos ? u.size() : at + std::string_view("://").size(), end = std::min(u.size(), u.find_first_of("/?#", host));
    const std::string h = u.substr(host, end - host);
    return { u.substr(0, std::min(at, u.size())), h.substr(0, h.find(':')), u.substr(0, end) };
}
// where an answer sends us, or "" = not there: another host must be one of hosts, and a safe address never leads to an unsafe one
inline std::string Next(const std::string& url, const std::string& to, const std::vector<std::string>& hosts) {
    const Url a = Split(url); const std::string u = to.rfind('/', 0) == 0 && to.rfind("//", 0) != 0 ? a.site + to : to; const Url b = Split(u);
    const bool known = b.host == a.host || std::find(hosts.begin(), hosts.end(), b.host) != hosts.end();
    return known && !b.host.empty() && b.host.find('@') == b.host.npos && (b.scheme == "https" || b.scheme == a.scheme) ? u : "";
}

enum class Got { Yes, Whole, No };   // Whole: not in parts; No: not from here
struct Remote {
    Fetch& fetch; const Pinned& file; fs::path tmp; uint64_t length = 0; std::string tag;
    Answer Ask(uint64_t from, uint64_t count, const fs::path& part, bool& parts) {
        Answer a; std::string url = file.url; std::error_code e;
        for (int hop = 0; hop < kHops; hop++) {
            std::string head; fs::remove(part, e);
            if (!fetch.Range(url, from, count, part, head)) break;
            a = Read(head);
            if (a.to.empty()) return a;
            if ((url = Next(url, a.to, file.hosts)).empty()) break;
        }
        parts = false; return a;
    }
    Got Load(uint64_t from, uint64_t count, const fs::path& to) {
        constexpr int kPart = 206, kTimeout = 408, kTooMany = 429, kFault = 500, kCannot = 501;   // RFC 9110 15, RFC 6585 4
        const fs::path part = fs::path(to).concat(".part"); std::error_code e; int tries = 0; bool mute = true;
        fs::remove(to, e);
        if (fetch.Dead(file.url)) return Got::No;
        for (uint64_t have = 0; have < count;) {
            bool parts = true; const Answer a = Ask(from + have, count - have, part, parts);
            if (!parts) return Got::Whole;
            if (a.status) { mute = false; fetch.Answered(file.url, true); }
            if (a.status && a.status != kTimeout && a.status != kTooMany && (a.status < kFault || a.status == kCannot)) {   // an answer, no passing fault
                if (a.status != kPart || a.from != from + have || !a.length || (length && (a.length != length || a.tag != tag))) return Got::Whole;
                length = a.length; tag = a.tag;
                const uint64_t n = fs::exists(part, e) ? uint64_t(fs::file_size(part, e)) : 0;
                if (n > count - have) return Got::Whole;
                if (n && !have) fs::rename(part, to, e);
                else if (n) { std::ifstream in(part, std::ios::binary); std::ofstream out(to, std::ios::binary | std::ios::app); if (!(out << in.rdbuf()) || !out.flush()) return Got::No; }
                if (e) return Got::No;
                have += n; if (n) fetch.Came(n);
            }
            if (have == count) break;
            if (++tries >= kTries || (mute && fetch.NoNetwork())) { if (mute) fetch.Answered(file.url, false); return Got::No; }
            std::this_thread::sleep_for(std::chrono::milliseconds(kWaitMs * tries));
        }
        fs::remove(part, e);
        return Got::Yes;
    }
};
// Yes = every file of want came and judge said "" to each (its place in want, where it lies); why: what was wrong; length: the archive's, once known
inline Got Ranges(const fs::path& tmp, const std::vector<const Pinned*>& want, Fetch& fetch, const std::function<std::string(size_t, const fs::path&)>& judge, std::string& why, uint64_t& length) {
    Remote r{ fetch, *want.front(), tmp };
    const fs::path piece = tmp / "piece"; bool there = false; std::error_code e;
    why = "its archive could not be fetched";
    if (const Got g = r.Load(0, 1, piece); g != Got::Yes) return g;   // the length first: not every server answers "the last n bytes"
    length = r.length;
    uint64_t from = r.length - std::min<uint64_t>(r.length, zip::kTail);
    if (const Got g = r.Load(from, r.length - from, piece); g != Got::Yes) return g;
    std::string d = ReadText(piece, there); zip::Place at;
    if (!zip::Find(d, from, at)) return Got::Whole;   // another kind of archive
    if (at.at < from) { if (const Got g = r.Load(at.at, from - at.at, piece); g != Got::Yes) return g; d = ReadText(piece, there) + d; from = at.at; }
    const std::vector<zip::Member> all = zip::List(std::string_view(d).substr(size_t(at.at - from), size_t(at.size)), at.at);
    if (all.empty()) return Got::Whole;
    struct Wanted { const zip::Member* m; size_t i; };
    std::vector<Wanted> w;
    for (size_t i = 0; i < want.size(); i++) {
        const std::string& n = want[i]->from; const std::string end = n.front() == '*' ? "/" + n.substr(1) : "";   // "*<path>": the one member whose path ends so
        const zip::Member* m = nullptr; size_t hits = 0;
        for (const zip::Member& x : all) if (end.empty() ? x.name == n : x.name.size() >= end.size() && update::EqI(std::string_view(x.name).substr(x.name.size() - end.size()), end)) { m = &x; hits++; }
        if (hits != 1 || !PlainRel(m->name)) { why = "its archive lacks a file of it"; return Got::No; }
        if (want[i]->size && m->size != want[i]->size) { why = "not the expected file"; return Got::No; }
        w.push_back({ m, i }); fetch.total += m->end - m->at; fetch.total -= std::min(fetch.total, Cost(*want[i]));
    }
    std::sort(w.begin(), w.end(), [](const Wanted& a, const Wanted& b) { return a.m->at < b.m->at; });
    for (size_t i = 0, run = 0; i < w.size();) {
        const uint64_t start = w[i].m->at; uint64_t end = w[i].m->end; const size_t first = i++;
        while (i < w.size() && w[i].m->at == end) end = w[i++].m->end;   // what lies together is one request
        if (const Got g = r.Load(start, end - start, piece); g != Got::Yes) return g;
        why = "its archive could not be unpacked";
        std::vector<zip::Member> in; std::ifstream f(piece, std::ios::binary);
        for (size_t k = first; k < i; k++) {
            std::string head(zip::kLocal + w[k].m->name.size(), '\0');
            if (!f.seekg(std::streamoff(w[k].m->at - start)) || !f.read(head.data(), std::streamsize(head.size())) || !zip::Same(head, *w[k].m)) return Got::No;
            in.push_back(*w[k].m);
        }
        f.close();
        const std::string close = zip::Close(in, start, end - start); fs::path out; do out = tmp / ("m" + std::to_string(run++)); while (fs::exists(out, e));   // what an earlier one unpacked is still wanted
        if (close.empty() || !(std::ofstream(piece, std::ios::binary | std::ios::app) << close).flush()) return Got::No;
        fs::create_directories(out, e);
        if (!fetch.Unpack(piece, {}, out)) return Got::No;   // all that is in it: hundreds of names are more than a command line holds
        fs::remove(piece, e);
        for (size_t k = first; k < i; k++) if (!(why = judge(w[k].i, out / w[k].m->name)).empty()) return Got::No;
        why = "its archive could not be fetched";
    }
    why.clear();
    return Got::Yes;
}
} }  // namespace pm::components

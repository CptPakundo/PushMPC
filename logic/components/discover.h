// logic/components/discover.h: which version of a row is the newest at its maker's own page, and what the row would be at that version. Pure: text
// in, versions out; the host fetches (Get). scripts/upstream-check.py reads the same entries and pages (tests/data/upstream.json holds both to it).
// The sources are data, the "upstream" entries of the pin files (schema/components.json): no maker is named here.
//   feed      the page that lists the versions ({repoId} = GitHub's number of the repository, which a rename keeps and a new owner of the name lacks)
//   form      what that page is: releases | tags (GitHub's lists), commit (one commit: GitHub's, or a Hugging Face model with its files),
//             links (a package index: one link per file, its hash behind "#"), text (the pattern finds the versions in it)
//   pattern   the version in a name of that page, as group v (Python's spelling); a name it does not fit is no version of this row
//   digests   a second page, {feed, form tree | text, pattern}: hashes the first one lacks; it is asked for the version to be taken only
//   tag       the maker's tag of a version ("v{v}"); templates, carry = whole addresses or pieces of them that hold {v} or {tag}
//             carry may name more than one place below the same first folder of a package: its maker keeps the files in either (Elsewhere)
//   Look      one request per page; a host that says "too often" is asked nothing more in this run, and nobody is asked twice. Nothing is older than
//             what is installed. Takes is the ONE place where a version may be held back (accepts, the block list; until then the entry's own hold).
//   Offer     the row in pins.json's shape at that version, without its SHA-256 (so files.h refuses it until it was fetched, trusted and measured);
//             "digest" = what the source published of that download (none = trust.h decides). An address that says no version, or a
//             piece of one whose file the new version lacks = refused, never guessed.
#pragma once
#include "../../base/base64.h"
#include "../json.h"
#include <algorithm>
#include <functional>
#include <map>
#include <regex>
#include <set>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

namespace pm { namespace discover {

struct Answer { int status = 0; std::string body; };   // 0 = none came
using Get = std::function<Answer(const std::string& address)>;
struct Digest { std::string kind, hex; };   // sha256 | sha512 | gitblob (SHA-1 over "blob <size>", a zero byte and the file)
struct File { std::string name, url; Digest digest; };   // name = its path as the source lists it ("" = the row's one download)
struct Version { std::string v, tag; bool pre = false; std::vector<File> files; };
enum class End { Read, NoPage, Offline, TooOften, Gone, Fault, WrongForm, NoneFits };
inline constexpr const char* kEndSay[] = { "", "has no page to look at", "could not be reached", "was asked too often: the next check tries again", "is gone",
    "has a fault: the next check tries again", "answered with something else than its list of versions", "lists no version of this part" };
using Takes = std::function<std::string(const JValue& entry, const Version&)>;   // "" = may be taken, else why it waits
inline std::string Held(const JValue& entry, const Version&) { return entry.str("hold"); }

struct Ask { const JValue* entry; std::string have; };   // have: the version in place (Have), "" = none
struct Found {
    End end = End::NoPage;
    Version newest, take;        // the newest release; the one to take: newer than what is there and not held ("" = none)
    std::string pre, waits;      // a pre-release newer than it; why a newer one is not taken
};

// ------------------------------------------------------------------ the order of makers' version words
// the words that mean "not yet released", for both readers: upstream-check.py reads this line
inline constexpr const char* kPreWords = "a|b|c|rc|dev|alpha|beta|pre|prerelease|preview|experimental|nightly|canary|snapshot";
// the leading numbers (3 = 3.0.0), then before release < release < release with a word behind it (0.4.3 < 0.4.3-bugfix < 0.4.3-bugfix2), then that
// word and its numbers. update.h's CompareVersions is for our own numbers: there everything behind "-" comes before the release
using Order = std::tuple<std::vector<long long>, int, std::string, std::vector<long long>>;
inline Order OrderOf(const std::string& v)
{
    const auto digit = [](char c) { return c >= '0' && c <= '9'; };
    const auto number = [&](size_t& i) { constexpr long long kTen = 10, kMost = 1ll << 56; long long n = 0; for (; i < v.size() && digit(v[i]); ++i) if (n < kMost) n = n * kTen + (v[i] - '0'); return n; };
    std::vector<long long> lead, rest; std::string words; bool pre = false;
    size_t i = 0;
    while (i < v.size() && !digit(v[i])) ++i;
    while (i < v.size()) { lead.push_back(number(i)); if (i + 1 < v.size() && v[i] == '.' && digit(v[i + 1])) ++i; else break; }
    while (!lead.empty() && lead.back() == 0) lead.pop_back();
    const bool bare = i >= v.size();
    while (i < v.size()) {
        if (digit(v[i])) { rest.push_back(number(i)); continue; }
        std::string word;
        for (; i < v.size() && ((v[i] | 32) >= 'a' && (v[i] | 32) <= 'z'); ++i) word += char(v[i] | 32);
        if (word.empty()) { ++i; continue; }
        pre = pre || ("|" + std::string(kPreWords) + "|").find("|" + word + "|") != std::string::npos;
        words += word + " ";
    }
    return { lead, pre ? 0 : bare ? 1 : 2, words, rest };
}
inline bool Later(const std::string& a, const std::string& b) { return OrderOf(a) > OrderOf(b); }

// ------------------------------------------------------------------ the pages
struct Pattern {   // Python's (?P<name>...) are its only groups, in order
    std::regex re; std::vector<std::string> names;
    explicit Pattern(std::string p) {
        for (size_t i; (i = p.find("(?P<")) != p.npos;) { const size_t from = i + 4, to = p.find('>', from); names.push_back(p.substr(from, to - from)); p.erase(i + 1, to - i); }
        re = std::regex(p);
    }
};
inline std::string Put(std::string t, const std::string& key, const std::string& value) { for (size_t i = 0; (i = t.find(key, i)) != t.npos; i += value.size()) t.replace(i, key.size(), value); return t; }
inline std::string Fill(const JValue& entry, const std::string& t, const std::string& v) { return Put(Put(Put(t, "{tag}", entry.str("tag", "{v}")), "{v}", v), "{repoId}", entry.str("repoId")); }
inline std::string Page(const JValue& entry) { return Fill(entry, entry.str("feed"), ""); }
inline std::string Host(const std::string& url) { const std::string_view mark = "://"; const size_t a = url.find(mark); return a == url.npos ? url : url.substr(0, url.find('/', a + mark.size())); }
inline std::string Leaf(const std::string& path) { return path.substr(path.find_last_of('/') + 1); }
inline Digest Published(const std::string& kind, std::string text)   // hexadecimal, or base64 (NuGet's)
{
    std::vector<uint8_t> raw; constexpr const char* kHex = "0123456789abcdef";
    if (text.find_first_not_of("0123456789abcdefABCDEF") == text.npos) return { text.empty() ? "" : kind, text };
    if (!UnB64(text, raw)) return {};
    text.clear(); for (const uint8_t b : raw) { text += kHex[b >> 4]; text += kHex[b & 0xF]; }
    return { kind, text };
}
inline Digest Prefixed(const std::string& text, char mark) { const size_t i = text.find(mark); return i == text.npos ? Digest{} : Published(text.substr(0, i), text.substr(i + 1)); }
inline End Status(int s)
{
    constexpr int kOk = 200, kForbidden = 403, kMissing = 404, kRemoved = 410, kTooMany = 429, kLegal = 451;
    return s == kOk ? End::Read : s == 0 ? End::Offline : s == kForbidden || s == kTooMany ? End::TooOften : s == kMissing || s == kRemoved || s == kLegal ? End::Gone : End::Fault;
}
// the files of a package index: the links, without those the maker took back
inline std::vector<File> Links(const std::string& body, const std::string& page)
{
    std::vector<File> out;
    for (size_t i = 0; (i = body.find("<a ", i)) != body.npos;) {
        const size_t end = body.find('>', i); if (end == body.npos) break;
        const std::string a = body.substr(i, end - i); i = end;
        const std::string_view key = "href=\""; const size_t h = a.find(key), q = h == a.npos ? h : a.find('"', h + key.size());
        if (q == a.npos || a.find("data-yanked") != a.npos) continue;
        const std::string href = a.substr(h + key.size(), q - h - key.size()); const size_t mark = href.find('#'); std::string url = href.substr(0, mark);
        const std::string name = Leaf(url);
        if (url.find("://") == url.npos) url = url[0] == '/' ? Host(page) + url : page.substr(0, page.find_last_of('/') + 1) + url;
        out.push_back({ name, url, mark == href.npos ? Digest{} : Prefixed(href.substr(mark + 1), '=') });
    }
    return out;
}
inline End Versions(const JValue& entry, const Answer& answer, std::vector<Version>& out)
{
    if (const End e = Status(answer.status); e != End::Read) return e;
    const std::string form = entry.str("form");
    const Pattern pattern(entry.str("pattern")); std::smatch m;
    const auto add = [&](const std::string& v) -> Version& {
        for (Version& x : out) if (x.v == v) return x;
        out.push_back({ v, Fill(entry, "{tag}", v), std::get<1>(OrderOf(v)) == 0, {} }); return out.back();
    };
    if (form == "links") {
        const std::vector<File> links = Links(answer.body, Page(entry));
        if (links.empty()) return End::WrongForm;
        for (const File& f : links) if (std::regex_search(f.name, m, pattern.re)) add(m[1]).files.push_back(f);
    } else if (form == "text") {
        for (std::sregex_iterator i(answer.body.begin(), answer.body.end(), pattern.re), none; i != none; ++i) add((*i)[1]);
        if (out.empty()) return End::WrongForm;
    } else {
        JValue page; std::string err;
        if (!JsonParse(answer.body, page, err)) return End::WrongForm;
        if (form == "commit") {
            if (page.str("sha").empty()) return End::WrongForm;
            Version& c = add(page.str("sha")); c.pre = false;   // no word about a release is in a hash
            if (const JValue* files = page.get("siblings")) for (const JValue& f : files->a) {
                const JValue* big = f.get("lfs");
                c.files.push_back({ f.str("rfilename"), "", big ? Published("sha256", big->str("sha256")) : Published("gitblob", f.str("blobId")) });
            }
            return End::Read;
        }
        const char* key = form == "releases" ? "tag_name" : form == "tags" ? "ref" : "";
        if (!*key || page.type != JValue::Array) return End::WrongForm;
        const std::string_view front = "refs/tags/";
        for (const JValue& r : page.a) {
            std::string tag = r.str(key);
            if (tag.empty()) return End::WrongForm;
            if (tag.rfind(front, 0) == 0) tag.erase(0, front.size());
            if (r.boolean("draft") || !std::regex_match(tag, m, pattern.re)) continue;
            Version& v = add(m[1]); v.tag = tag; v.pre = v.pre || r.boolean("prerelease");
            if (const JValue* assets = r.get("assets")) for (const JValue& a : assets->a) v.files.push_back({ a.str("name"), a.str("browser_download_url"), Prefixed(a.str("digest"), ':') });
        }
    }
    return out.empty() ? End::NoneFits : End::Read;
}
// the second page's hashes into the version
inline End Digests(const JValue& spec, const Answer& answer, Version& to)
{
    if (const End e = Status(answer.status); e != End::Read) return e;
    if (spec.str("form") == "tree") {
        JValue page; std::string err;
        const JValue* tree = JsonParse(answer.body, page, err) ? page.get("tree") : nullptr;
        if (!tree) return End::WrongForm;
        for (const JValue& f : tree->a) if (f.str("type") == "blob") to.files.push_back({ f.str("path"), "", Published("gitblob", f.str("sha")) });
        return End::Read;
    }
    const Pattern pattern(spec.str("pattern")); std::smatch m;
    if (!std::regex_search(answer.body, m, pattern.re) || pattern.names.empty()) return End::WrongForm;
    to.files.push_back({ "", "", Published(pattern.names[0], m[1]) });
    return End::Read;
}
inline std::vector<Found> Look(const std::vector<Ask>& asks, const Get& get, const Takes& takes = Held)
{
    std::map<std::string, Answer> pages; std::set<std::string> shut;
    const auto read = [&](const std::string& url) {
        if (const auto i = pages.find(url); i != pages.end()) return i->second;
        constexpr int kTooMany = 429;
        const Answer a = shut.count(Host(url)) ? Answer{ kTooMany, "" } : get(url);
        if (Status(a.status) == End::TooOften) shut.insert(Host(url));
        return pages[url] = a;
    };
    std::vector<Found> out;
    for (const Ask& ask : asks) {
        const JValue& e = *ask.entry; Found f; std::vector<Version> all;
        const auto safe = [](auto&& reads) { try { return reads(); } catch (const std::regex_error&) { return End::WrongForm; } };   // a page too odd for the pattern
        if (e.get("feed")) f.end = safe([&] { return Versions(e, read(Page(e)), all); });
        const bool ordered = e.str("form") != "commit";
        const auto newer = [&](const Version& v) { return ask.have.empty() || (ordered ? Later(v.v, ask.have) : v.v != ask.have); };
        std::stable_sort(all.begin(), all.end(), [](const Version& a, const Version& b) { return Later(a.v, b.v); });
        for (const Version& v : all) {
            if (v.pre) { if (f.newest.v.empty() && f.pre.empty()) f.pre = v.v; continue; }
            if (f.newest.v.empty()) f.newest = v;
            if (!newer(v)) break;
            const std::string why = takes(e, v);
            if (why.empty()) { f.take = v; break; }
            if (f.waits.empty()) f.waits = why;
        }
        if (const JValue* second = e.get("digests"); second && !f.take.v.empty())
            if (f.end = safe([&] { return Digests(*second, read(Fill(e, second->str("feed"), f.take.v)), f.take); }); f.end != End::Read) f.take = {};   // without its hashes it is not taken: next time
        out.push_back(std::move(f));
    }
    return out;
}

// ------------------------------------------------------------------ the row at another version
// a piece of an address with {v}, {tag}: where it stands in text, and which version stands there
struct Place { bool whole = false, part = false; size_t at = 0, size = 0; std::string v, piece; };
inline Place Find(const JValue& entry, const std::string& text)
{
    std::vector<std::string> whole, part;
    if (const JValue* t = entry.get("templates")) for (const auto& [k, x] : t->o) whole.push_back(x.s);
    if (const JValue* c = entry.get("carry")) for (const JValue& x : c->a) { whole.push_back(x.s); part.push_back(x.s); }
    const auto pattern = [&](const std::string& piece) {
        const std::string_view v = "{v}", tag = "{tag}", any = "[^/\"]+?"; std::string re; bool first = true;
        const std::string p = piece.find(v) == piece.npos ? Put(piece, std::string(tag), entry.str("tag", std::string(v))) : piece;   // the tag says the version only where nothing else does
        for (size_t i = 0; i < p.size(); ++i) {
            if (p.compare(i, tag.size(), tag) == 0) { re += any; i += tag.size() - 1; continue; }
            if (p.compare(i, v.size(), v) == 0) { re += first ? "(" + std::string(any) + ")" : "\\1"; first = false; i += v.size() - 1; continue; }
            if (std::string_view("\\^$.|?*+()[]{}").find(p[i]) != std::string_view::npos) re += '\\';
            re += p[i];
        }
        return std::regex(re);
    };
    std::smatch m;
    for (const std::string& p : whole) if (std::regex_match(text, m, pattern(p))) return { true, false, 0, text.size(), m[1], p };
    for (const std::string& p : part) if (std::regex_search(text, m, pattern(p))) return { false, true, size_t(m.position(0)), size_t(m.length(0)), m[1], p };
    return {};
}
// where else this maker's packages keep the file that is at `from`: at each other piece of carry below the same first folder
inline std::vector<std::string> Elsewhere(const JValue& entry, const std::string& from)
{
    std::vector<std::string> r; const Place p = Find(entry, from); const auto top = [](const std::string& s) { return s.substr(0, s.find('/')); };
    if (const JValue* c = entry.get("carry"); c && p.part) for (const JValue& x : c->a) if (x.s != p.piece && top(x.s) == top(p.piece)) { std::string t = from; r.push_back(t.replace(p.at, p.size, Fill(entry, x.s, p.v))); }
    return r;
}
// the row as its maker has it: where its files lie in someone else's package and also (the pin data's other addresses) at this maker's own, those
inline JValue AtMaker(const JValue& entry, JValue row)
{
    if (!Find(entry, row.str("url")).v.empty()) return row;
    bool all = true; const auto drop = [](JValue& o, std::initializer_list<std::string_view> keys) { std::erase_if(o.o, [&](const auto& kv) { return std::count(keys.begin(), keys.end(), kv.first) > 0; }); };
    for (auto& [key, files] : row.o) if (key == "files") for (JValue& f : files.a) {
        const JValue also = f.get("also") ? *f.get("also") : JValue{};
        if (f.str("url").empty()) for (const JValue& a : also.a) if (a.str("from").empty() && !Find(entry, a.str("url")).v.empty()) { drop(f, { "from", "load" }); f.o.push_back({ "url", *a.get("url") }); break; }
        all = all && !f.str("url").empty();
    }
    if (all) drop(row, { "url", "sha256", "size" });
    return row;
}
// the version a row stands at: what its own addresses say ("" = they say none)
inline std::string Have(const JValue& entry, const JValue& pinned)
{
    const JValue row = AtMaker(entry, pinned);
    if (const Place p = Find(entry, row.str("url")); !p.v.empty()) return p.v;
    if (const JValue* files = row.get("files")) for (const JValue& f : files->a) if (const Place p = Find(entry, f.str("url")); !p.v.empty()) return p.v;
    return "";
}
// the number the row has at this version of its package. A part of a larger package has one of its own: it stands while the package does, then nobody has
// said it ("" = not known)
inline std::string Named(const JValue& entry, const JValue& row, const Version& to)
{
    constexpr size_t kShortCommit = 8;   // as schema/gen.js shows one
    const std::string is = row.str("version"), have = Have(entry, row);
    return row.boolean("commit") ? to.v.substr(0, kShortCommit) : is == Fill(entry, "{tag}", have) ? to.tag : is == have ? to.v : to.v == have ? is : "";
}
inline std::string Offer(const JValue& entry, const JValue& row, const Version& to, JValue& out)
{
    std::string why; const std::string have = Have(entry, row);
    if (have.empty()) return "its addresses say no version";
    const auto move = [&](JValue& o) {
        std::string digest;
        for (auto& [key, value] : o.o) {
            if (key != "url" && key != "from" && key != "text") continue;
            const Place p = Find(entry, value.s);
            const bool url = key == "url";
            if (url && p.v.empty()) { why = "this address says no version: " + value.s; return; }
            if (p.v.empty()) continue;
            if (p.v != have) { why = "its addresses say two versions: " + have + " and " + p.v; return; }
            value.s.replace(p.at, p.size, Fill(entry, Put(p.piece, "{tag}", to.tag), to.v));
            if (!url) continue;
            const File* file = nullptr;   // as the source lists it: the longest path that ends the address
            for (const File& f : to.files) if ((f.name.empty() || value.s.ends_with("/" + f.name)) && (!file || f.name.size() > file->name.size())) file = &f;
            if (!file && !p.whole) { why = "version " + to.v + " has no file " + Leaf(value.s); return; }
            if (file && !file->url.empty()) value.s = file->url;
            if (file && !file->digest.kind.empty()) digest = file->digest.kind + ":" + file->digest.hex;
        }
        std::erase_if(o.o, [](const auto& kv) { return kv.first == "sha256" || kv.first == "size" || kv.first == "load" || kv.first == "also"; });   // what was said of the old bytes, and where else those lie
        if (!digest.empty()) { JValue d; d.type = JValue::String; d.s = digest; o.o.push_back({ "digest", d }); }
    };
    JValue next = AtMaker(entry, row); move(next);
    for (auto& [key, value] : next.o) {
        if (key == "version") value.s = Named(entry, row, to);
        if (key == "files") for (JValue& f : value.a) if (why.empty()) move(f);
    }
    if (why.empty()) out = std::move(next);
    return why;
}

} }  // namespace pm::discover

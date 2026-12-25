// logic/components/release_list.h: the ONE reader of the signed release list (release.json and release.json.sig), for the updater and Setup on
// Windows and for app/components on Linux and macOS. Pure: what fetches the files and what checks an RSA signature is the host's.
//   ParseRelease    the list's entries: components (the Windows units, schema/components.json "entry") and downloads (the tarballs of Linux and
//                   macOS: name, version, url, sha256; an older updater does not read them). What it does not know is skipped: a field, and alone an
//                   entry that is incomplete (skipped names it). A newer list is read while its "oldest" is a number we understand, else kSayTooNew
//   PartOf          what a part says about itself, from its entry or its manifest's contract= line: one JSON form (schema/gen.js partFacts)
//   Offered         the list as this PC can use it: the rows we know and those the list brings, and their entries for Plan
//   CheckSignature  "" = release.json.sig is the release key's signature over exactly these bytes, else why not. The key is release-key.xml: up to two
//                   public keys (RSAKeyValue, one after the other), either of them will do, so that a lost key can be followed by the second; the host's Rsa answers for RSA-SHA256, PKCS#1 v1.5. No checker on this system = refused.
//   InstalledRelease  the number a user sees: the release of the signed list kept at the install root (its parts are from it); "" = none kept
//   Releases        the releases that are out, from GitHub's list of them (names kRepoApiReleases): none = there is no release yet
//   ResolveUrl      the address of an entry's file: as it stands, else in the release the list names, else beside the list
#pragma once
#include "catalogue.h"
#include "../../base/base64.h"
#include "../json.h"
#include "../install_root.h"
#include "../update/update.h"
#include <algorithm>
#include <cctype>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace pm {

inline const std::string kSayNoRelease = std::string("There is no release of ") + names::kProductNameA + " yet.";   // what a check says then: it is no fault
// newest first, without the drafts; early: the early versions too. Nothing: the text is no such list (err)
inline std::optional<std::vector<JValue>> Releases(const std::string& text, bool early, std::string& err) {
    JValue all; if (!JsonParse(text, all, err)) return {};
    if (all.type != JValue::Array) { err = "it is no list"; return {}; }
    std::erase_if(all.a, [&](const JValue& r) { return r.boolean("draft") || (!early && r.boolean("prerelease")); });
    return std::move(all.a);
}

struct ReleaseComponent {
    std::string name, version, url, sha256;
    std::string manifestSha256;   // SHA-256 of the component's manifest.txt (since 0.6.0): a same-version rebuild differs
    std::string kind, folder, check; std::vector<std::string> os, arch, cards; bool optional = false;   // the row's fixed facts
    update::Part part;
};
struct Release {
    int schema = 0;
    std::string release, tag, repository, channel, minApp;   // minApp: the oldest app whose rules are enough for this list
    std::vector<ReleaseComponent> components, downloads;
    std::vector<std::string> skipped;
    // the entries this system and processor take: their own and those for any; on Windows on Arm an x64 one too (Prism runs it) where the part has no own one
    void For(std::string_view pc, std::string_view os) {   // pc "" = whatever the processor
        std::erase_if(components, [&](const ReleaseComponent& c) { return !update::ForCard(c.os, os); });
        if (pc.empty()) return;
        const auto takes = [](const ReleaseComponent& c, std::string_view a) { return c.arch.empty() || std::find(c.arch.begin(), c.arch.end(), a) != c.arch.end(); };
        std::vector<ReleaseComponent> mine;
        for (const auto& c : components)
            if (takes(c, pc) || (pc == "arm64" && os == "windows" && std::none_of(components.begin(), components.end(), [&](const auto& o) { return o.name == c.name && takes(o, pc); }))) mine.push_back(c);
        components = std::move(mine);
    }
    const ReleaseComponent* find(std::string_view name) const { for (const auto& c : components) if (c.name == name) return &c; return nullptr; }
};
inline std::vector<std::string> Words(const JValue* v) { std::vector<std::string> r; if (v) for (const JValue& x : v->a) if (x.type == JValue::String) r.push_back(x.s); return r; }
inline update::Part PartOf(const JValue& v, const std::string& folder) {
    update::Part p; p.id = v.str("name"); p.version = v.str("version"); p.gives = Words(v.get("gives"));
    const auto each = [&](const char* key, const auto& f) { if (const JValue* l = v.get(key)) for (const JValue& x : l->a) f(x); };
    const auto rels = [](std::vector<std::string> l) { for (std::string& x : l) x = update::Rel(x); return l; };
    if (const JValue* s = v.get("speaks")) for (const auto& [id, r] : s->o) p.speaks[id] = r.a.size() == 2 ? update::Range{ int(r.a[0].n), int(r.a[1].n) } : update::Range{};
    each("knows", [&](const JValue& k) { p.knows.push_back({ k.str("feature"), update::Rel(k.str("file")), k.str("sha256"), Words(k.get("cards")), Words(k.get("also")) }); });
    each("together", [&](const JValue& g) { p.together.push_back(rels(Words(&g))); });
    each("files", [&](const JValue& f) { p.files[update::Rel(folder + "/" + f.str("path"))] = f.str("sha256"); });
    for (const std::string& n : Words(v.get("requires"))) p.needs += (p.needs.empty() ? "" : "|") + n;
    return p;
}
inline bool ParseRelease(const std::string& json, Release& out, std::string& err) {
    constexpr size_t kHex = 64;   // a SHA-256
    JValue root;
    if (!JsonParse(json, root, err)) return false;
    if (root.type != JValue::Object) { err = "not an object"; return false; }
    out = Release();
    out.schema = atoi(root.str("schema", "0").c_str());
    out.release = root.str("release");
    out.tag = root.str("tag");
    out.repository = root.str("repository");
    out.channel = root.str("channel");
    out.minApp = root.str("minApp");
    if (out.schema < 2) { err = "unsupported schema " + std::to_string(out.schema); return false; }
    if (out.schema > components::kFeedSchema && atoi(root.str("oldest", root.str("schema")).c_str()) > components::kFeedSchema) { err = components::kSayTooNew; return false; }
    if (out.release.empty()) { err = "no release version"; return false; }
    const auto entries = [&](const JValue& list, std::vector<ReleaseComponent>& to) {
        for (const JValue& c : list.a) {
            ReleaseComponent rc;
            rc.name = c.str("name"); rc.version = c.str("version"); rc.url = c.str("url"); rc.sha256 = c.str("sha256");
            rc.manifestSha256 = c.str("manifestSha256");
            rc.kind = c.str("kind"); rc.folder = c.str("folder"); rc.check = c.str("check"); rc.os = Words(c.get("os")); rc.arch = Words(c.get("arch")); rc.cards = Words(c.get("cards")); rc.optional = c.boolean("optional");
            rc.part = PartOf(c, rc.folder);
            const bool whole = !rc.name.empty() && !rc.version.empty() && !rc.url.empty() && rc.sha256.size() == kHex && (rc.manifestSha256.empty() || rc.manifestSha256.size() == kHex);
            if (whole) to.push_back(std::move(rc)); else out.skipped.push_back(rc.name);
        }
    };
    const JValue* comps = root.get("components"), * downloads = root.get("downloads");
    if (!comps || comps->type != JValue::Array) { err = "no components"; return false; }
    entries(*comps, out.components);
    if (downloads) entries(*downloads, out.downloads);
    return true;
}

// what one PC can use of a list. rows: those known, then those the list brings (its entry says kind, folder, requires, check; systems, processors and
// cards it is for), what a row requires before it; a row of an unknown kind, with a folder that is not its own, or that requires a part nobody knows
// is refused, with the reason. An app older than minApp gets the part that carries the app, and nothing else. Never copied: the brought rows' text is here
struct Offer {
    std::vector<update::Row> rows; std::vector<update::Entry> entries; std::vector<std::string> refused;
    std::deque<std::string> text;
    Offer() = default; Offer(Offer&&) = default;
};
struct Pc { std::string os, arch, card, app, carrier = components::kAppPart; };   // app: the installed version of the part that brings this program (carrier)
inline constexpr const char* kWorkFolders[] = { "staging", "download" };   // the install root's own, beside the rows' folders and slots
using IdentityOf = std::function<std::string(const ReleaseComponent&)>;
inline Offer Offered(const Release& rel, update::Rows known, const Pc& pc, const IdentityOf& identity) {
    namespace cl = components; Offer o; o.rows.assign(known.begin(), known.end());
    const auto mine = [](const std::vector<std::string>& l, const std::string& x) { return update::ForCard(l, x); };
    const bool late = !rel.minApp.empty() && update::CompareVersions(pc.app, rel.minApp) < 0;
    const auto keep = [&](const std::string& s) { return o.text.emplace_back(s).c_str(); };
    const auto place = [](const auto& words, const std::string& w) { for (size_t i = 0; i < std::size(words); i++) if (w == words[i]) return int(i); return -1; };
    const auto own = [&](const std::string& id, const std::string& folder) {
        const std::string f = update::Rel(folder), top = f.substr(0, f.find('/'));
        if (!update::PlainRel(id) || id.find('/') != id.npos || !update::PlainRel(folder)) return false;
        for (const cl::Row& r : o.rows) { const std::string x = update::Rel(r.folder), slot = update::Rel(r.rollback); if (f == x || update::Below(x, f) || top == slot.substr(0, slot.find('/'))) return false; }
        for (const cl::Item& i : cl::kCatalogue) if (const std::string x = update::Rel(i.folder); !x.empty() && (f == x || update::Below(x, f))) return false;   // swapped whole, it would take a known part along
        return place(kWorkFolders, top) < 0;
    };
    std::vector<const ReleaseComponent*> wait;
    for (const ReleaseComponent& c : rel.components) if (mine(c.os, pc.os) && mine(c.arch, pc.arch) && mine(c.cards, pc.card) && (!late || c.name == pc.carrier) && update::IndexOf(known, c.name) < 0) wait.push_back(&c);
    const auto why = [&](const ReleaseComponent& c) -> std::string {   // "" = it can stand in the table now
        if (place(cl::kKindWords, c.kind) < 0 || place(cl::kCheckWords, c.check) < 0) return update::Say(cl::kSayUnknownKind, { { "part", c.name } });
        if (!own(c.name, c.folder)) return update::Say(cl::kSayOutside, { { "part", c.name } });
        std::string_view n = c.part.needs;
        while (!n.empty()) { const size_t e = (std::min)(n.find('|'), n.size()); if (update::IndexOf(o.rows, n.substr(0, e)) < 0) return update::Say(cl::kSayMissing, { { "part", c.name }, { "other", std::string(n.substr(0, e)) } }); n.remove_prefix((std::min)(e + 1, n.size())); }
        return "";
    };
    for (bool more = true; more;) {
        more = false;
        for (auto i = wait.begin(); i != wait.end();) {
            const ReleaseComponent& c = **i; const bool there = update::IndexOf(o.rows, c.name) >= 0;   // another processor's entry
            if (!there && !why(c).empty()) { ++i; continue; }
            if (!there) o.rows.push_back({ keep(c.name), cl::Kind(place(cl::kKindWords, c.kind)), keep(c.folder), keep("previous/" + c.name), keep(c.part.needs), c.optional ? cl::Install::IfPresent : cl::Install::Required, cl::Check(place(cl::kCheckWords, c.check)), cl::Signature::Release, false });
            i = wait.erase(i); more = true;
        }
    }
    for (const ReleaseComponent* c : wait) o.refused.push_back(why(*c));
    for (const ReleaseComponent& c : rel.components) if (const int i = update::IndexOf(o.rows, c.name); i >= 0 && mine(c.os, pc.os) && (!late || c.name == pc.carrier)) o.entries.push_back({ c.name, c.version, identity(c), -1, c.part });
    return o;
}

inline std::string InstalledRelease(const std::filesystem::path& root) {
    std::ifstream in(root / install_root::kReleaseJsonA, std::ios::binary);
    Release kept; std::string err;
    const std::string text{ std::istreambuf_iterator<char>(in), {} };
    return !text.empty() && ParseRelease(text, kept, err) ? kept.release : "";
}

// "" = valid; modulus and exponent big-endian
using Rsa = std::function<std::string(const std::vector<uint8_t>& modulus, const std::vector<uint8_t>& exponent, const std::string& data, const std::vector<uint8_t>& signature)>;
inline constexpr const char* kNotSigned = "the signature does not match the release key";
inline std::string CheckSignature(const std::string& data, const std::string& sigBase64, const std::string& keyXml, const Rsa& rsa) {
    const auto bytes = [](std::string text, std::vector<uint8_t>& out) { std::erase_if(text, [](char c) { return std::isspace(uint8_t(c)) != 0; }); return UnB64(text, out) && !out.empty(); };
    constexpr int kKeys = 2; const std::string end = "</Exponent>";   // a key's last part
    std::string why = "the release key is not an RSAKeyValue"; size_t from = 0;
    for (int k = 0; k < kKeys; k++) {
        const size_t to = keyXml.find(end, from); if (to == std::string::npos) break;
        const std::string one = keyXml.substr(from, to + end.size() - from); from = to + end.size();
        const auto tag = [&](const std::string& name) {
            const std::string open = "<" + name + ">"; const size_t a = one.find(open), b = one.find("</" + name + ">");
            return a == std::string::npos || b == std::string::npos || b < a ? std::string() : one.substr(a + open.size(), b - a - open.size());
        };
        std::vector<uint8_t> modulus, exponent, signature;
        if (!bytes(tag("Modulus"), modulus) || !bytes(tag("Exponent"), exponent)) continue;
        if (!bytes(sigBase64, signature)) return "the signature is not base64";
        if ((why = rsa(modulus, exponent, data, signature)).empty()) break;
    }
    return why;
}

inline std::string ResolveUrl(const std::string& list, const Release& rel, const std::string& url) {
    const bool drive = url.size() > 1 && url[1] == ':', share = url.rfind("\\\\", 0) == 0;
    if (url.find("://") != std::string::npos || url.rfind("file:", 0) == 0 || drive || share) return url;
    const size_t last = list.find_last_of("/\\");
    std::string repo = rel.repository;
    while (!repo.empty() && repo.back() == '/') repo.pop_back();
    if (list.rfind("http", 0) == 0 && !rel.tag.empty() && !repo.empty()) return repo + "/releases/download/" + rel.tag + "/" + url;
    return list.substr(0, last == std::string::npos ? 0 : last + 1) + url;
}
}  // namespace pm

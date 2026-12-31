// logic/components/bundle.h: what the installed release itself consists of, as the source of files: the package a part came from.
// The list that names them is of the release this copy is from: a copy on Linux or macOS keeps two files of its
// download (app/components/bundle.sh): bundle.json {tag, name, version, folder, list: the address of that release's signed list, owner: who else keeps it
// up to date} and the release key. On Windows the updater keeps the signed list itself at the install root, and the app part has the key.
// Pure: what fetches, unpacks and checks a signature is the host's. Each gives "" or a sentence why not (then nothing changed); tmp is the caller's to remove.
//   SignedList   the list of the installed release, never the newest, and its address: the kept one, else the one bundle.json names, which must be for
//                the same tag, so an older list, validly signed, is refused too
//   BringUnit    stage/<its folder> = the installed release's own package of a release row: what Setup's step for it installs from
#pragma once
#include "files.h"
#include "release_list.h"

namespace pm { namespace components {
inline constexpr const char* kBundleFile = "bundle.json", * kKeyFile = "release-key.xml";

inline std::string SignedList(const fs::path& root, const fs::path& copy, const fs::path& tmp, Fetch& fetch, JValue& b, std::string& list, Release& rel) {
    bool known = false, key = false, kept = false, sealed = false;
    std::string err; std::error_code e;
    const std::string text = ReadText(copy / kBundleFile, known), keyXml = ReadText(copy / kKeyFile, key);
    const std::string own = ReadText(root / install_root::kReleaseJsonA, kept), seal = ReadText(root / install_root::kReleaseJsonSigA, sealed);
    if (kept && key) {
        if (const std::string why = CheckSignature(own, seal, keyXml, fetch.rsa); !why.empty()) return "the kept list of the installed release is refused: " + why;
        if (!ParseRelease(own, rel, err)) return "the kept list of the installed release is not valid: " + err;
        list = rel.repository + "/releases/download/" + rel.tag + "/" + install_root::kReleaseJsonA;
        return "";
    }
    if (!known || !key || !JsonParse(text, b, err)) return "this copy does not say which release it came from; set it up again from a download";
    const std::string tag = b.str("tag"); list = b.str("list");
    fs::create_directories(tmp, e);
    const auto get = [&](const std::string& url, const char* to, std::string& bytes) { Pinned p; p.url = url; bool there = false; if (fetch.Get(p, tmp / to)) bytes = ReadText(tmp / to, there); return there; };
    std::string json, sig;
    if (!get(list, "list", json) || !get(list + ".sig", "list.sig", sig)) return "the list of release " + tag + " could not be fetched";
    if (const std::string why = CheckSignature(json, sig, keyXml, fetch.rsa); !why.empty()) return "the list of release " + tag + " is refused: " + why;
    if (!ParseRelease(json, rel, err)) return "the list of release " + tag + " is not valid: " + err;
    return rel.tag == tag ? "" : "the list is for release " + rel.tag + ", this copy is " + tag;
}
inline fs::path CopyAt(const fs::path& root, std::span<const Item> cat) {   // the folder that keeps the release key: a tarball's copy itself, or the release row's that has it
    if (!fs::exists(root / kBundleFile)) for (const Item& o : cat) if (*o.folder && fs::exists(root / o.folder / kKeyFile)) return root / o.folder;
    return root;
}
inline std::string BringUnit(const fs::path& root, std::span<const Item> cat, const Item& it, const fs::path& tmp, update::Fs& fsys, Fetch& fetch, fs::path& stage, std::string_view arch = "", std::string_view os = kThisOs) {
    JValue b; Release rel; fs::path at; std::string list; std::error_code e;
    if (const std::string why = SignedList(root, CopyAt(root, cat), tmp, fetch, b, list, rel); !why.empty()) return why;
    rel.For(arch, os);
    const ReleaseComponent* c = rel.find(it.id);
    if (!c) return "release " + rel.tag + " has no such package";
    if (const std::string why = Open(tmp, ResolveUrl(list, rel, c->url), c->sha256, {}, fsys, fetch, at); !why.empty()) return why;
    stage = tmp / "unit"; fs::remove_all(stage / it.folder, e); fs::create_directories((stage / it.folder).parent_path(), e); fs::rename(at, stage / it.folder, e);
    return e ? "its package could not be put in its place" : "";
}
} }  // namespace pm::components

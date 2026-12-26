// logic/components/manifest.h: the manifest.txt of a release row's folder after a part inside it changed (design notes-dr-cm2 read.md D6).
// Setup's Write-Manifest makes a new one for a folder it built; this is the one writer for a change in place. Format: key=value lines, then
// "file <SHA-256> <size> <path, \ between parts>". optional= lists the DLLs that parts brought: a later runtime may lack them.
#pragma once
#include "files.h"

namespace pm { namespace components {
struct FileLine {   // "file <SHA-256> <size> <path>"; empty rel = another line
    std::string sha256, rel; uint64_t size = 0;
    explicit FileLine(const std::string& l) {
        constexpr std::string_view kFile = "file ";
        const size_t sha = l.rfind(kFile, 0) ? l.npos : l.find(' ', kFile.size()), end = sha == l.npos ? sha : l.find(' ', sha + 1);
        if (end != l.npos) { sha256 = l.substr(kFile.size(), sha - kFile.size()); size = Number(std::string_view(l).substr(sha + 1, end - sha - 1)); rel = l.substr(end + 1); }
    }
};
// what the folder's manifest names, install-root relative, and its version; nothing = no manifest
inline std::vector<File> Listed(const fs::path& root, const std::string& folder, std::string& version) {
    constexpr std::string_view kVersion = "version=";
    bool there = false; std::istringstream in(ReadText(root / folder / kManifestFile, there)); std::vector<File> r;
    for (std::string l; std::getline(in, l);) {
        if (!l.empty() && l.back() == '\r') l.pop_back();
        if (l.rfind(kVersion, 0) == 0) version = l.substr(kVersion.size());
        else if (const FileLine f(l); !f.rel.empty()) r.push_back({ folder + "/" + Slashes(f.rel), f.size, f.sha256, {} });
    }
    return r;
}
// files: the part's, install-root relative, below folder; here = they are in their places now (else taken out). to: the new list is written there
// (an exchange puts it in its place with the files), after what an earlier part of the same exchange wrote there, and not at all where nothing changes. false = not written
inline bool Relist(const fs::path& root, const std::string& folder, const std::vector<Pinned>& files, bool here, const fs::path& to = {}) {
    constexpr std::string_view kFile = "file ", kOptional = "optional=", kEnd = "\r\n";
    const fs::path at = root / folder / kManifestFile;
    bool there = false;
    std::error_code e; const std::string text = ReadText(!to.empty() && fs::exists(to, e) ? to : at, there);
    if (!there) return false;
    std::vector<std::string> rels; std::vector<bool> listed(files.size());
    for (const Pinned& p : files) { std::string r = p.rel.substr(folder.size() + 1); std::replace(r.begin(), r.end(), '/', '\\'); rels.push_back(r); }
    const auto line = [&](size_t i) { return std::string(kFile) + files[i].sha256 + " " + std::to_string(files[i].size) + " " + rels[i] + std::string(kEnd); };
    const auto mine = [&](std::string_view r) { for (size_t i = 0; i < rels.size(); i++) if (SameText(r, rels[i])) return int(i); return -1; };
    std::string head, lines; std::vector<std::string> optional;
    std::istringstream in(text);
    for (std::string l; std::getline(in, l);) {
        if (!l.empty() && l.back() == '\r') l.pop_back();
        if (l.rfind(kOptional, 0) == 0) { const std::string v = l.substr(kOptional.size()); for (std::string_view o : ListArg(v, '|')) optional.emplace_back(o); continue; }
        if (l.rfind(kFile, 0) != 0) { if (!l.empty()) head += l + std::string(kEnd); continue; }
        if (const int i = mine(FileLine(l).rel); i < 0) lines += l + std::string(kEnd); else { listed[i] = true; if (here) lines += line(size_t(i)); }   // its line keeps its place
    }
    for (size_t i = 0; i < rels.size(); i++) {
        const auto o = std::find_if(optional.begin(), optional.end(), [&](const std::string& x) { return SameText(x, rels[i]); });
        if (here && !listed[i]) lines += line(i);
        if (here && !listed[i] && o == optional.end() && fs::path(files[i].rel).extension() == ".dll") optional.push_back(rels[i]);
        if (!here && o != optional.end()) optional.erase(o);
    }
    std::string list; for (const auto& o : optional) list += (list.empty() ? "" : "|") + o;
    const std::string now = head + std::string(kOptional) + list + std::string(kEnd) + lines;
    if (now == text) return true;
    const fs::path n = to.empty() ? fs::path(at).concat(".new") : to;
    { std::ofstream o(n, std::ios::binary | std::ios::trunc); o << now; if (!o.flush()) return false; }
    if (to.empty()) fs::rename(n, at, e);
    return !e;
}
} }  // namespace pm::components

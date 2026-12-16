// logic/components/manifest.h: the manifest.txt of a release row's folder after a part inside it changed (design notes-dr-cm2 read.md D6).
// Setup's Write-Manifest makes a new one for a folder it built; this is the one writer for a change in place. Format: key=value lines, then
// "file <SHA-256> <size> <path, \ between parts>". optional= lists the DLLs that parts brought: a later runtime may lack them.
#pragma once
#include "files.h"

namespace pm { namespace components {
// files: the part's, install-root relative, below folder; here = they are in their places now (else taken out). false = not written
inline bool Relist(const fs::path& root, const std::string& folder, const std::vector<Pinned>& files, bool here) {
    constexpr std::string_view kFile = "file ", kOptional = "optional=", kEnd = "\r\n";
    const auto same = [](std::string_view a, std::string_view b) { return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) { return std::tolower(uint8_t(x)) == std::tolower(uint8_t(y)); }); };
    const fs::path at = root / folder / kManifestFile;
    bool there = false;
    const std::string text = ReadText(at, there);
    if (!there) return false;
    std::vector<std::string> rels; std::vector<bool> listed(files.size());
    for (const Pinned& p : files) { std::string r = p.rel.substr(folder.size() + 1); std::replace(r.begin(), r.end(), '/', '\\'); rels.push_back(r); }
    const auto line = [&](size_t i) { return std::string(kFile) + files[i].sha256 + " " + std::to_string(files[i].size) + " " + rels[i] + std::string(kEnd); };
    const auto mine = [&](std::string_view r) { for (size_t i = 0; i < rels.size(); i++) if (same(r, rels[i])) return int(i); return -1; };
    std::string head, lines; std::vector<std::string> optional;
    std::istringstream in(text);
    for (std::string l; std::getline(in, l);) {
        if (!l.empty() && l.back() == '\r') l.pop_back();
        if (l.rfind(kOptional, 0) == 0) { const std::string v = l.substr(kOptional.size()); for (std::string_view o : ListArg(v, '|')) optional.emplace_back(o); continue; }
        if (l.rfind(kFile, 0) != 0) { if (!l.empty()) head += l + std::string(kEnd); continue; }
        const size_t sha = l.find(' ', kFile.size()), size = sha == l.npos ? sha : l.find(' ', sha + 1);
        if (const int i = size == l.npos ? -1 : mine(std::string_view(l).substr(size + 1)); i < 0) lines += l + std::string(kEnd); else { listed[i] = true; if (here) lines += line(size_t(i)); }   // its line keeps its place
    }
    for (size_t i = 0; i < rels.size(); i++) {
        const auto o = std::find_if(optional.begin(), optional.end(), [&](const std::string& x) { return same(x, rels[i]); });
        if (here && !listed[i]) lines += line(i);
        if (here && !listed[i] && o == optional.end() && fs::path(files[i].rel).extension() == ".dll") optional.push_back(rels[i]);
        if (!here && o != optional.end()) optional.erase(o);
    }
    std::string list; for (const auto& o : optional) list += (list.empty() ? "" : "|") + o;
    const std::string now = head + std::string(kOptional) + list + std::string(kEnd) + lines;
    if (now == text) return true;
    const fs::path n = fs::path(at).concat(".new"); std::error_code e;
    { std::ofstream o(n, std::ios::binary | std::ios::trunc); o << now; if (!o.flush()) return false; }
    fs::rename(n, at, e);
    return !e;
}
} }  // namespace pm::components

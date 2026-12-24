// logic/components/trust.h: may these bytes, which no pin of ours knows, be used? Pure: the host measures (hashes, signatures), this decides.
// The rule is the row's upstream entry (schema/components.json): trust and signer.
//   vendor            every program file is validly signed by exactly the signer the row names, and there is at least one; what is no program comes
//                     along with them. A program of another system (no signature of this kind exists there) needs the published digest
//   community, hash   the source published a digest of every download, and it is these bytes'
//   anything else     refused, an empty signer too
// A published digest must fit in every class. "" = may be used, else why not.
#pragma once
#include "discover.h"

namespace pm { namespace discover {

enum class Sign { None, Valid, Unknown };   // Unknown: valid, but whether it was called back could not be asked: not for a new version
struct Download { std::string name; Digest published; std::string measured; };   // measured: these bytes' digest of the published kind
struct Member { std::string name; Sign sign = Sign::None; std::string signer; size_t download = 0; };   // a file the row takes, and the download it came in

inline bool Fits(const Digest& d, const std::string& measured)
{
    static const std::map<std::string, size_t> kLength = { { "sha256", 64 }, { "sha512", 128 }, { "gitblob", 40 } };   // hexadecimal places
    const auto k = kLength.find(d.kind);
    return k != kLength.end() && d.hex.size() == k->second && std::equal(d.hex.begin(), d.hex.end(), measured.begin(), measured.end(), [](char a, char b) { return (a | 32) == (b | 32); });
}
inline bool EndsAs(const std::string& name, std::initializer_list<std::string_view> ends)
{
    std::string n = name; for (char& c : n) if (c >= 'A' && c <= 'Z') c = char(c | 32);
    return std::any_of(ends.begin(), ends.end(), [&](std::string_view e) { return n.ends_with(e); });
}
inline std::string Trust(const std::string& rule, const std::string& signer, const std::vector<Download>& downloads, const std::vector<Member>& members)
{
    if (downloads.empty() || members.empty()) return "nothing was downloaded";
    for (const Download& d : downloads) if (!d.published.kind.empty() && !Fits(d.published, d.measured)) return d.name + " is not what its source published";
    if (rule == "community" || rule == "hash") {
        for (const Download& d : downloads) if (d.published.kind.empty()) return "its source publishes no digest of " + d.name;
        return "";
    }
    if (rule != "vendor" || signer.find_first_not_of(" \t") == signer.npos) return "no rule says whom to trust for it";
    bool any = false;
    for (const Member& m : members) {
        if (EndsAs(m.name, { ".so", ".dylib" })) { if (m.download >= downloads.size() || downloads[m.download].published.kind.empty()) return "its source publishes no digest of " + m.name; any = true; }
        if (!EndsAs(m.name, { ".dll", ".exe", ".pyd" })) continue;
        if (m.sign == Sign::Unknown) return "whether the signature of " + m.name + " still holds could not be asked";
        if (m.sign != Sign::Valid || m.signer != signer) return m.name + " is not validly signed by " + signer;
        any = true;
    }
    return any ? "" : "nothing in it is signed by " + signer;
}

} }  // namespace pm::discover

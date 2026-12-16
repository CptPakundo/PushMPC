// logic/components/release_list.h: the ONE reader of the signed release list (release.json and release.json.sig), for the updater and Setup on
// Windows and for app/components on Linux and macOS. Pure: what fetches the files and what checks an RSA signature is the host's.
//   ParseRelease    the list's entries: components (the Windows units, schema/components.json "entry") and downloads (the tarballs of Linux and
//                   macOS: name, version, url, sha256; an older updater does not read them)
//   CheckSignature  "" = release.json.sig is the release key's signature over exactly these bytes, else why not. The key is release-key.xml, the one
//                   public key (RSAKeyValue); the host's Rsa answers for RSA-SHA256, PKCS#1 v1.5. No checker on this system = refused.
//   ResolveUrl      the address of an entry's file: as it stands, else in the release the list names, else beside the list
#pragma once
#include "../../base/base64.h"
#include "../json.h"
#include "../update/update.h"
#include <cctype>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace pm {

struct ReleaseComponent {
    std::string name, version, url, sha256, vendor, format, asset, subset, overlay, repository, tag, pushfps;   // overlay: the runtime's upstream overlay pins (installer Get-OverlayPins)
    std::string manifestSha256;   // SHA-256 of the component's manifest.txt (since 0.6.0): a same-version rebuild differs
};
struct Release {
    int schema = 0;
    std::string release, tag, repository, channel;
    std::vector<ReleaseComponent> components, downloads;
    const ReleaseComponent* find(std::string_view name, std::string_view vendor = "") const {
        const ReleaseComponent* any = nullptr;
        for (const auto& c : components) {
            if (c.name != name) continue;
            if (vendor.empty() || c.vendor.empty()) { if (!any) any = &c; if (vendor.empty()) return &c; continue; }
            if (update::EqI(c.vendor, vendor)) return &c;
        }
        return any;   // schema 2: one runtime entry without a vendor
    }
};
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
    if (out.schema < 2) { err = "unsupported schema " + std::to_string(out.schema); return false; }
    if (out.release.empty()) { err = "no release version"; return false; }
    const auto entries = [&](const JValue& list, std::vector<ReleaseComponent>& to) {
        for (const JValue& c : list.a) {
            ReleaseComponent rc;
            rc.name = c.str("name"); rc.version = c.str("version"); rc.url = c.str("url"); rc.sha256 = c.str("sha256");
            rc.vendor = c.str("vendor"); rc.format = c.str("format"); rc.asset = c.str("asset"); rc.subset = c.str("subset"); rc.overlay = c.str("overlay");
            rc.repository = c.str("repository"); rc.tag = c.str("tag"); rc.pushfps = c.str("pushfps");
            rc.manifestSha256 = c.str("manifestSha256");
            if (!rc.manifestSha256.empty() && rc.manifestSha256.size() != kHex) { err = "bad manifestSha256 of " + rc.name; return false; }
            if (rc.name.empty() || rc.version.empty() || rc.url.empty() || rc.sha256.size() != kHex) { err = "incomplete component " + rc.name; return false; }
            to.push_back(std::move(rc));
        }
        return true;
    };
    const JValue* comps = root.get("components"), * downloads = root.get("downloads");
    if (!comps || comps->type != JValue::Array) { err = "no components"; return false; }
    return entries(*comps, out.components) && (!downloads || entries(*downloads, out.downloads));
}

// "" = valid; modulus and exponent big-endian
using Rsa = std::function<std::string(const std::vector<uint8_t>& modulus, const std::vector<uint8_t>& exponent, const std::string& data, const std::vector<uint8_t>& signature)>;
inline constexpr const char* kNotSigned = "the signature does not match the release key";
inline std::string CheckSignature(const std::string& data, const std::string& sigBase64, const std::string& keyXml, const Rsa& rsa) {
    const auto bytes = [](std::string text, std::vector<uint8_t>& out) { std::erase_if(text, [](char c) { return std::isspace(uint8_t(c)) != 0; }); return UnB64(text, out) && !out.empty(); };
    const auto tag = [&](const std::string& name) {
        const std::string open = "<" + name + ">"; const size_t a = keyXml.find(open), b = keyXml.find("</" + name + ">");
        return a == std::string::npos || b == std::string::npos || b < a ? std::string() : keyXml.substr(a + open.size(), b - a - open.size());
    };
    std::vector<uint8_t> modulus, exponent, signature;
    if (!bytes(tag("Modulus"), modulus) || !bytes(tag("Exponent"), exponent)) return "the release key is not an RSAKeyValue";
    if (!bytes(sigBase64, signature)) return "the signature is not base64";
    return rsa(modulus, exponent, data, signature);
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

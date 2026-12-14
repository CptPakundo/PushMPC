// PushMPC installer and updater: JSON, release manifests, the manifest signature.
#include "pm_common.h"

#include <bcrypt.h>
#include <wincrypt.h>
#include <cstring>

#pragma comment(lib, "crypt32.lib")
#pragma comment(lib, "bcrypt.lib")

namespace pm {

// ================================================================== release.json
const ReleaseComponent* Release::find(const std::string& name, const std::string& vendor) const {
    const ReleaseComponent* any = nullptr;
    for (auto& c : components) {
        if (c.name != name) continue;
        if (vendor.empty() || c.vendor.empty()) { if (!any) any = &c; if (vendor.empty()) return &c; continue; }
        if (_stricmp(c.vendor.c_str(), vendor.c_str()) == 0) return &c;
    }
    return any;   // schema 2: one runtime entry without a vendor
}
bool ParseRelease(const std::string& json, Release& out, std::string& err) {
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
    const JValue* comps = root.get("components");
    if (!comps || comps->type != JValue::Array) { err = "no components"; return false; }
    for (auto& c : comps->a) {
        ReleaseComponent rc;
        rc.name = c.str("name"); rc.version = c.str("version"); rc.url = c.str("url"); rc.sha256 = c.str("sha256");
        rc.vendor = c.str("vendor"); rc.format = c.str("format"); rc.asset = c.str("asset"); rc.subset = c.str("subset"); rc.overlay = c.str("overlay");
        rc.repository = c.str("repository"); rc.tag = c.str("tag"); rc.pushfps = c.str("pushfps");
        rc.manifestSha256 = c.str("manifestSha256");
        if (!rc.manifestSha256.empty() && rc.manifestSha256.size() != 64) { err = "bad manifestSha256 of " + rc.name; return false; }
        if (rc.name.empty() || rc.version.empty() || rc.url.empty() || rc.sha256.size() != 64) { err = "incomplete component " + rc.name; return false; }
        out.components.push_back(rc);
    }
    return true;
}

// ================================================================== signature
namespace {
bool B64(const std::string& in, std::vector<unsigned char>& out) {
    std::string s; for (char c : in) if (!isspace((unsigned char)c)) s += c;
    DWORD n = 0;
    if (!CryptStringToBinaryA(s.c_str(), DWORD(s.size()), CRYPT_STRING_BASE64, nullptr, &n, nullptr, nullptr)) return false;
    out.resize(n);
    return CryptStringToBinaryA(s.c_str(), DWORD(s.size()), CRYPT_STRING_BASE64, out.data(), &n, nullptr, nullptr) != 0;
}
std::string Tag(const std::string& xml, const char* name) {
    std::string open = std::string("<") + name + ">", close = std::string("</") + name + ">";
    size_t a = xml.find(open); if (a == std::string::npos) return {};
    a += open.size();
    size_t b = xml.find(close, a); if (b == std::string::npos) return {};
    return xml.substr(a, b - a);
}
}
bool VerifySignature(const std::string& data, const std::string& sigBase64, const std::string& keyXml, std::wstring& err) {
    std::vector<unsigned char> mod, exp, sig;
    if (!B64(Tag(keyXml, "Modulus"), mod) || !B64(Tag(keyXml, "Exponent"), exp) || mod.empty() || exp.empty()) { err = L"the release key is not an RSAKeyValue"; return false; }
    if (!B64(sigBase64, sig) || sig.empty()) { err = L"the signature is not base64"; return false; }
    // BCRYPT_RSAKEY_BLOB + exponent + modulus, both big-endian (as in the XML)
    std::vector<unsigned char> blob(sizeof(BCRYPT_RSAKEY_BLOB) + exp.size() + mod.size());
    auto* h = reinterpret_cast<BCRYPT_RSAKEY_BLOB*>(blob.data());
    h->Magic = BCRYPT_RSAPUBLIC_MAGIC; h->BitLength = ULONG(mod.size() * 8); h->cbPublicExp = ULONG(exp.size()); h->cbModulus = ULONG(mod.size());
    h->cbPrime1 = h->cbPrime2 = 0;
    memcpy(blob.data() + sizeof(*h), exp.data(), exp.size());
    memcpy(blob.data() + sizeof(*h) + exp.size(), mod.data(), mod.size());
    BCRYPT_ALG_HANDLE alg = nullptr; BCRYPT_KEY_HANDLE key = nullptr;
    bool ok = false;
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_RSA_ALGORITHM, nullptr, 0) == 0 &&
        BCryptImportKeyPair(alg, nullptr, BCRYPT_RSAPUBLIC_BLOB, &key, blob.data(), ULONG(blob.size()), 0) == 0) {
        unsigned char digest[32];
        BCRYPT_ALG_HANDLE sha = nullptr;
        if (BCryptOpenAlgorithmProvider(&sha, BCRYPT_SHA256_ALGORITHM, nullptr, 0) == 0) {
            BCryptHash(sha, nullptr, 0, (PUCHAR)data.data(), ULONG(data.size()), digest, 32);
            BCryptCloseAlgorithmProvider(sha, 0);
            BCRYPT_PKCS1_PADDING_INFO pad{ BCRYPT_SHA256_ALGORITHM };
            ok = BCryptVerifySignature(key, &pad, digest, 32, sig.data(), ULONG(sig.size()), BCRYPT_PAD_PKCS1) == 0;
            if (!ok) err = L"the signature does not match the release key";
        }
    } else err = L"the release key could not be imported";
    if (key) BCryptDestroyKey(key);
    if (alg) BCryptCloseAlgorithmProvider(alg, 0);
    return ok;
}

} // namespace pm

// PushMPC installer and updater: the release list's signature, checked by Windows (BCrypt); the list itself: logic/components/release_list.h.
#include "pm_common.h"

#include <bcrypt.h>
#include <cstring>

#pragma comment(lib, "bcrypt.lib")

namespace pm {

std::string WindowsRsa(const std::vector<uint8_t>& mod, const std::vector<uint8_t>& exp, const std::string& data, const std::vector<uint8_t>& sig) {
    // BCRYPT_RSAKEY_BLOB + exponent + modulus, both big-endian (as in the XML)
    std::vector<unsigned char> blob(sizeof(BCRYPT_RSAKEY_BLOB) + exp.size() + mod.size());
    auto* h = reinterpret_cast<BCRYPT_RSAKEY_BLOB*>(blob.data());
    h->Magic = BCRYPT_RSAPUBLIC_MAGIC; h->BitLength = ULONG(mod.size() * 8); h->cbPublicExp = ULONG(exp.size()); h->cbModulus = ULONG(mod.size());
    h->cbPrime1 = h->cbPrime2 = 0;
    memcpy(blob.data() + sizeof(*h), exp.data(), exp.size());
    memcpy(blob.data() + sizeof(*h) + exp.size(), mod.data(), mod.size());
    BCRYPT_ALG_HANDLE alg = nullptr; BCRYPT_KEY_HANDLE key = nullptr;
    std::string err;
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_RSA_ALGORITHM, nullptr, 0) == 0 &&
        BCryptImportKeyPair(alg, nullptr, BCRYPT_RSAPUBLIC_BLOB, &key, blob.data(), ULONG(blob.size()), 0) == 0) {
        unsigned char digest[32];
        BCRYPT_ALG_HANDLE sha = nullptr;
        if (BCryptOpenAlgorithmProvider(&sha, BCRYPT_SHA256_ALGORITHM, nullptr, 0) == 0) {
            BCryptHash(sha, nullptr, 0, (PUCHAR)data.data(), ULONG(data.size()), digest, 32);
            BCryptCloseAlgorithmProvider(sha, 0);
            BCRYPT_PKCS1_PADDING_INFO pad{ BCRYPT_SHA256_ALGORITHM };
            if (BCryptVerifySignature(key, &pad, digest, 32, const_cast<uint8_t*>(sig.data()), ULONG(sig.size()), BCRYPT_PAD_PKCS1) != 0) err = kNotSigned;
        } else err = "Windows has no SHA-256 here";
    } else err = "the release key could not be imported";
    if (key) BCryptDestroyKey(key);
    if (alg) BCryptCloseAlgorithmProvider(alg, 0);
    return err;
}

} // namespace pm

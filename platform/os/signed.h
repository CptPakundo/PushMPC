// Who signed a program file (Windows, Authenticode): the one check of a downloaded vendor DLL, read by the updater before it installs one and by
// the core before it loads one.
#pragma once
#ifdef _WIN32
#include "win.h"   // windows.h lean, without min / max
#include <softpub.h>
#include <wincrypt.h>
#include <wintrust.h>
#include <cstdio>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>
#pragma comment(lib, "wintrust.lib")
#pragma comment(lib, "crypt32.lib")

namespace pm {
// Authenticode: a valid signature (no network: revocation off, cached URLs only) by the signer called name; who: that signer, or why there is none
inline bool SignedBy(const std::filesystem::path& path, std::string_view name, std::string& who) {
    WINTRUST_FILE_INFO fi{}; fi.cbStruct = sizeof(fi); fi.pcwszFilePath = path.c_str();
    WINTRUST_DATA wd{}; wd.cbStruct = sizeof(wd); wd.dwUIChoice = WTD_UI_NONE; wd.fdwRevocationChecks = WTD_REVOKE_NONE; wd.dwUnionChoice = WTD_CHOICE_FILE;
    wd.pFile = &fi; wd.dwStateAction = WTD_STATEACTION_VERIFY; wd.dwProvFlags = WTD_CACHE_ONLY_URL_RETRIEVAL | WTD_REVOCATION_CHECK_NONE;
    GUID action = WINTRUST_ACTION_GENERIC_VERIFY_V2;
    const LONG trust = WinVerifyTrust(static_cast<HWND>(INVALID_HANDLE_VALUE), &action, &wd);
    wd.dwStateAction = WTD_STATEACTION_CLOSE;
    WinVerifyTrust(static_cast<HWND>(INVALID_HANDLE_VALUE), &action, &wd);
    if (trust != ERROR_SUCCESS) {
        char t[40]; std::snprintf(t, sizeof t, "signature not valid (0x%08lX)", static_cast<unsigned long>(trust));
        who = t; return false;
    }
    HCERTSTORE store = nullptr; HCRYPTMSG msg = nullptr;
    if (!CryptQueryObject(CERT_QUERY_OBJECT_FILE, path.c_str(), CERT_QUERY_CONTENT_FLAG_PKCS7_SIGNED_EMBED, CERT_QUERY_FORMAT_FLAG_BINARY, 0, nullptr, nullptr, nullptr,
                          &store, &msg, nullptr)) { who = "no signer"; return false; }
    DWORD n = 0;
    CryptMsgGetParam(msg, CMSG_SIGNER_INFO_PARAM, 0, nullptr, &n);
    std::vector<uint8_t> buf(n);
    bool ok = false;
    if (n && CryptMsgGetParam(msg, CMSG_SIGNER_INFO_PARAM, 0, buf.data(), &n)) {
        auto* si = reinterpret_cast<CMSG_SIGNER_INFO*>(buf.data());
        CERT_INFO ci{}; ci.Issuer = si->Issuer; ci.SerialNumber = si->SerialNumber;
        if (PCCERT_CONTEXT cert = CertFindCertificateInStore(store, X509_ASN_ENCODING | PKCS_7_ASN_ENCODING, 0, CERT_FIND_SUBJECT_CERT, &ci, nullptr)) {
            wchar_t cn[256]{};
            CertGetNameStringW(cert, CERT_NAME_SIMPLE_DISPLAY_TYPE, 0, nullptr, cn, 256);
            const int len = WideCharToMultiByte(CP_UTF8, 0, cn, -1, nullptr, 0, nullptr, nullptr);
            who.assign(size_t(len > 1 ? len - 1 : 0), '\0');
            if (len > 1) WideCharToMultiByte(CP_UTF8, 0, cn, -1, who.data(), len, nullptr, nullptr);
            ok = who == name;
            CertFreeCertificateContext(cert);
        }
    }
    CryptMsgClose(msg); CertCloseStore(store, 0);
    return ok;
}
}  // namespace pm
#endif

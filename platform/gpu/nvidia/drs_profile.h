// NVIDIA driver-profile (DRS) adapter: NVAPI behind pm::vrr::NvDrsIo (NvApiIo), the HKCU backup behind
// pm::vrr::NvBackupStore (NvRegStore). No decision lives here: the
// policy is logic/vrr/policy.h. Moved from routes/dshow/src/PushMpcExtras.h (notes-arc1 architecture.md, platform/gpu/nvidia).
#pragma once
#include <windows.h>
#include <shellapi.h>
#include <algorithm>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>
#include "nvapi.h"
#include "../../../logic/vrr/policy.h"
#include "../../../engine/include/pushmpc/pm_root.h"
namespace pm {
inline std::wstring NvBackupKey() { return RegKey(names::kRegSubNvBackup); }
namespace nvp {
#pragma pack(push, 4)
struct DrsProfile { uint32_t version; wchar_t name[2048]; uint32_t gpuSupport, predefined, apps, settings; };
#pragma pack(pop)
static_assert(sizeof(DrsProfile) == 4116, "NVAPI DRS profile layout");
using Fn0 = int(__cdecl*)(void**);
using Fn1 = int(__cdecl*)(void*);
using FnFind = int(__cdecl*)(void*, wchar_t*, void**, detail::DrsApplication*);
using FnGet = int(__cdecl*)(void*, void*, uint32_t, detail::DrsSetting*);
using FnSet = int(__cdecl*)(void*, void*, detail::DrsSetting*);
using FnDelSetting = int(__cdecl*)(void*, void*, uint32_t);
using FnCreateProfile = int(__cdecl*)(void*, DrsProfile*, void**);
using FnCreateApp = int(__cdecl*)(void*, void*, detail::DrsApplication*);
using FnDelProfile = int(__cdecl*)(void*, void*);
using FnInfo = int(__cdecl*)(void*, void*, DrsProfile*);
using FnEnumApps = int(__cdecl*)(void*, void*, uint32_t, uint32_t*, detail::DrsApplication*);
using FnGlobal = int(__cdecl*)(void*, void**);
struct Api {
    Fn0 create = nullptr; Fn1 load = nullptr, save = nullptr, destroy = nullptr; FnFind find = nullptr; FnGet get = nullptr; FnSet set = nullptr;
    FnDelSetting delSetting = nullptr; FnCreateProfile createProfile = nullptr; FnCreateApp createApp = nullptr; FnDelProfile delProfile = nullptr;
    FnInfo info = nullptr; FnEnumApps enumApps = nullptr; FnGlobal global = nullptr, base = nullptr;
    // optional, NOT in ok(): NvAPI_DRS_RestoreProfileDefaultSetting, id 0x53F0381E as in NVIDIA's NVAPI SDK nvapi_interface.h
    // (when missing, restore sets NVIDIA's recorded value instead)
    FnDelSetting restoreDefault = nullptr;
    bool ok() const { return create && load && save && destroy && find && get && set && delSetting && createProfile && createApp && delProfile && info && enumApps && global; }
};
inline Api Load()
{
    Api a; auto q = detail::NvApi();
    if (!q) return a;
    a.create = reinterpret_cast<Fn0>(q(0x0694D52E)); a.load = reinterpret_cast<Fn1>(q(0x375DBD6B)); a.save = reinterpret_cast<Fn1>(q(0xFCBC7E14));
    a.destroy = reinterpret_cast<Fn1>(q(0xDAD9CFF8)); a.find = reinterpret_cast<FnFind>(q(0xEEE566B2)); a.get = reinterpret_cast<FnGet>(q(0x73BF8338));
    a.set = reinterpret_cast<FnSet>(q(0x577DD202)); a.delSetting = reinterpret_cast<FnDelSetting>(q(0xE4A26362));
    a.createProfile = reinterpret_cast<FnCreateProfile>(q(0xCC176068)); a.createApp = reinterpret_cast<FnCreateApp>(q(0x4347A9DE));
    a.delProfile = reinterpret_cast<FnDelProfile>(q(0x17093206));
    // NvAPI_DRS_GetProfileInfo, NvAPI_DRS_EnumApplications, NvAPI_DRS_GetCurrentGlobalProfile (as PushMpcAuto.h DrsRead)
    a.info = reinterpret_cast<FnInfo>(q(0x61CD6FD6)); a.enumApps = reinterpret_cast<FnEnumApps>(q(0x7FA2173A));
    a.global = reinterpret_cast<FnGlobal>(q(0x617BFF9F)); a.base = reinterpret_cast<FnGlobal>(q(0xDA8466A0));   // + GetBaseProfile
    a.restoreDefault = reinterpret_cast<FnDelSetting>(q(0x53F0381E));
    return a;
}
// what the profile is: its name, NVIDIA's own (predefined), how many settings of its own, the programs it lists (up to
// 16 read; more than that is shared anyway). false: the driver did not say
struct ProfileFacts { bool predefined = false; uint32_t settings = 0, apps = 0; std::vector<std::wstring> names; std::wstring name; };
inline bool Facts(const Api& a, void* s, void* prof, ProfileFacts& f)
{
    auto* p = new DrsProfile{}; p->version = uint32_t(sizeof(DrsProfile)) | (1u << 16);
    const bool ok = a.info(s, prof, p) == 0;
    if (ok) { f.predefined = p->predefined != 0; f.settings = p->settings; f.apps = p->apps; p->name[2047] = 0; f.name = p->name; }
    delete p;
    if (!ok) return false;
    uint32_t n = std::min<uint32_t>(f.apps, 16);
    if (!n) return true;
    std::vector<detail::DrsApplication> apps(n);
    for (auto& x : apps) x.version = uint32_t(sizeof(detail::DrsApplication)) | (1u << 16);
    if (a.enumApps(s, prof, 0, &n, apps.data()) != 0) return false;
    for (uint32_t i = 0; i < n && i < apps.size(); ++i) f.names.emplace_back(apps[i].name);
    if (f.apps > f.names.size()) f.names.resize(f.apps);   // the rest unread: still counts as shared
    return true;
}
// the player's own profile (nullptr: none), its value of `id` there (-1: none of its own)
inline void* FindProfile(const Api& a, void* s, const wchar_t* exe)
{
    auto* app = new detail::DrsApplication{}; app->version = uint32_t(sizeof(detail::DrsApplication)) | (1u << 16);
    std::vector<wchar_t> name(exe, exe + wcslen(exe) + 1);
    void* prof = nullptr;
    if (a.find(s, name.data(), &prof, app) != 0) prof = nullptr;
    delete app;
    return prof;
}
inline int OwnValue(const Api& a, void* s, void* prof, uint32_t id)
{
    auto* st = new detail::DrsSetting{}; st->version = uint32_t(sizeof(detail::DrsSetting)) | (1u << 16);
    const int r = a.get(s, prof, id, st) == 0 && st->type == 0 && st->location == 0 ? int(st->current.dword) : -1;   // location 0: this profile
    delete st;
    return r;
}
inline bool SetValue(const Api& a, void* s, void* prof, uint32_t id, uint32_t v)
{
    auto* st = new detail::DrsSetting{}; st->version = uint32_t(sizeof(detail::DrsSetting)) | (1u << 16);
    st->id = id; st->type = 0; st->current.dword = v;
    const bool ok = a.set(s, prof, st) == 0;
    delete st;
    return ok;
}
}  // namespace nvp
// the global profile's value of `id` (-1: none / unreadable); read only
inline int NvGlobalValue(const nvp::Api& a, void* s, uint32_t id)
{
    void* g = nullptr;
    if (a.global(s, &g) != 0 || !g) return -1;
    auto* st = new detail::DrsSetting{}; st->version = uint32_t(sizeof(detail::DrsSetting)) | (1u << 16);
    const int r = a.get(s, g, id, st) == 0 && st->type == 0 ? int(st->current.dword) : -1;
    delete st;
    return r;
}
// NVAPI behind the engine's driver interface, for one open (loaded) session
struct NvApiIo : vrr::NvDrsIo {
    const nvp::Api& a; void* s;
    NvApiIo(const nvp::Api& api, void* session) : a(api), s(session) {}
    void* Find(const std::wstring& exe) override { return nvp::FindProfile(a, s, exe.c_str()); }
    bool Facts(void* prof, vrr::NvProfileFacts& f, uint32_t& settings) override
    {
        nvp::ProfileFacts p;
        if (!nvp::Facts(a, s, prof, p)) return false;
        f.predefined = p.predefined; f.profileName = p.name; f.apps = p.names; settings = p.settings;
        void* g = nullptr; void* b = nullptr;   // the global or base profile itself: never written (as PushFPS)
        f.isGlobalOrBase = (a.global(s, &g) == 0 && prof == g) || (a.base && a.base(s, &b) == 0 && prof == b);
        return true;
    }
    bool Read(void* prof, uint32_t id, vrr::NvRead& r) override
    {
        r = {};
        auto* st = new detail::DrsSetting{}; st->version = uint32_t(sizeof(detail::DrsSetting)) | (1u << 16);
        const bool ok = a.get(s, prof, id, st) == 0;
        // location 0: a value of this profile's own; isCurrentPredefined: it is NVIDIA's predefined value
        if (ok && st->type == 0 && st->location == 0) { r.own = true; r.isNvidiaDefault = st->predefined == 1; r.value = st->current.dword; }
        delete st;
        return ok;
    }
    bool Set(void* prof, uint32_t id, uint32_t v) override { return nvp::SetValue(a, s, prof, id, v); }
    bool Delete(void* prof, uint32_t id) override { return a.delSetting(s, prof, id) == 0; }
    bool RestoreDefault(void* prof, uint32_t id) override { return a.restoreDefault && a.restoreDefault(s, prof, id) == 0; }
    void* Create(const std::wstring& name, const std::wstring& exe) override
    {
        nvp::DrsProfile p{}; p.version = uint32_t(sizeof(p)) | (1u << 16);
        wcsncpy_s(p.name, name.c_str(), _TRUNCATE);
        void* prof = nullptr;
        auto* app = new detail::DrsApplication{}; app->version = uint32_t(sizeof(detail::DrsApplication)) | (1u << 16);
        wcsncpy_s(app->name, exe.c_str(), _TRUNCATE);
        const bool made = a.createProfile(s, &p, &prof) == 0 && prof && a.createApp(s, prof, app) == 0;
        delete app;
        if (!made && prof) a.delProfile(s, prof);
        return made ? prof : nullptr;
    }
    bool DeleteProfile(void* prof) override { return a.delProfile(s, prof) == 0; }
    bool Save() override { return a.save(s) == 0; }
    void* Global() override { void* g = nullptr; return a.global(s, &g) == 0 ? g : nullptr; }
};
// the backup records in HKCU\Software\PushMPC\NvBackup\<key>, values as vrr::EncodeRecord / DecodeRecord
struct NvRegStore : vrr::NvBackupStore {
    std::vector<std::wstring> Keys() override
    {
        std::vector<std::wstring> keys; HKEY root = nullptr;
        if (RegOpenKeyExW(HKEY_CURRENT_USER, NvBackupKey().c_str(), 0, KEY_READ, &root) != ERROR_SUCCESS) return keys;
        wchar_t sub[256];
        for (DWORD i = 0; ; ++i) { DWORD n = 256; if (RegEnumKeyExW(root, i, sub, &n, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS) break; keys.emplace_back(sub); }
        RegCloseKey(root);
        return keys;
    }
    bool Load(const std::wstring& key, vrr::NvRestoreRecord& r) override
    {
        HKEY k = nullptr;
        if (RegOpenKeyExW(HKEY_CURRENT_USER, (NvBackupKey() + L"\\" + key).c_str(), 0, KEY_READ, &k) != ERROR_SUCCESS) return false;
        vrr::NvRegVals vals;
        std::vector<std::wstring> names = { L"Exe", L"Profile", L"Created" };
        for (const uint32_t id : vrr::kNvIds) names.push_back(vrr::Hex8(id));
        for (const std::wstring& n : names) {
            vrr::NvRegVal v; BYTE b[1024] = {}; DWORD sz = sizeof(b) - sizeof(wchar_t), t = 0;
            if (RegQueryValueExW(k, n.c_str(), nullptr, &t, b, &sz) == ERROR_SUCCESS) {
                if (t == REG_DWORD && sz == sizeof(DWORD)) { v.present = v.isDword = true; v.dword = *reinterpret_cast<DWORD*>(b); }
                else if (t == REG_SZ) { v.present = true; v.str = reinterpret_cast<const wchar_t*>(b); }
            }
            vals.push_back({ n, v });
        }
        RegCloseKey(k);
        r = vrr::DecodeRecord(key, vals);
        return true;
    }
    bool Save(const std::wstring& key, const vrr::NvRestoreRecord& r) override
    {
        if (key.empty() || key.find(L'\\') != std::wstring::npos || key.size() > 200) return false;   // one key level only
        HKEY k = nullptr;
        if (RegCreateKeyExW(HKEY_CURRENT_USER, (NvBackupKey() + L"\\" + key).c_str(), 0, nullptr, 0, KEY_WRITE, nullptr, &k, nullptr) != ERROR_SUCCESS) return false;
        bool ok = true;
        for (const auto& [n, v] : vrr::EncodeRecord(r)) {
            if (v.isDword) { const DWORD d = v.dword; ok = RegSetValueExW(k, n.c_str(), 0, REG_DWORD, (const BYTE*)&d, sizeof(d)) == ERROR_SUCCESS && ok; }
            else ok = RegSetValueExW(k, n.c_str(), 0, REG_SZ, (const BYTE*)v.str.c_str(), DWORD((v.str.size() + 1) * sizeof(wchar_t))) == ERROR_SUCCESS && ok;
        }
        RegCloseKey(k);
        return ok;
    }
    // one record; the NvBackup key goes too once empty (RegDeleteKeyW refuses a key with subkeys)
    bool Remove(const std::wstring& key) override
    {
        if (key.empty() || key.find(L'\\') != std::wstring::npos) return false;   // one record, never the whole tree
        const LSTATUS e = RegDeleteTreeW(HKEY_CURRENT_USER, (NvBackupKey() + L"\\" + key).c_str());
        RegDeleteKeyW(HKEY_CURRENT_USER, NvBackupKey().c_str());
        return e == ERROR_SUCCESS || e == ERROR_FILE_NOT_FOUND;
    }
};
// one loaded driver session behind the engine's interface, closed when it goes (Open: nullptr = no driver / no session)
struct NvSession : NvApiIo {
    NvSession(const nvp::Api& api, void* session) : NvApiIo(api, session) {}
    ~NvSession() { a.destroy(s); }
    static std::unique_ptr<NvSession> Open(const nvp::Api& api)
    {
        void* s = nullptr;
        if (!api.ok() || api.create(&s) != 0 || !s) return nullptr;
        if (api.load(s) != 0) { api.destroy(s); return nullptr; }
        return std::make_unique<NvSession>(api, s);
    }
};
}  // namespace pm

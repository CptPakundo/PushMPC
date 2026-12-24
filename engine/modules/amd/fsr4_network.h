// fsr4_network.h: one network of AMD's signed FSR 4 file, named by whoever opens it, on a card AMD's own choice leaves out. AMD's file holds every network behind a
// table of its own (a C++ class each) and asks each one "do you run on this device?"; while OnlyNetwork lives, the named one says yes and the others no, so AMD's own
// loader lists and creates that one or none. Nothing but this answer is changed, only in this process, and it is put back at the end.
// The idea is OptiScaler's (fsr4/FSR4Models.cpp). Checked on FidelityFX 2's upscaler 4.1.2: the base class and FSR 3.1 answer this question with a plain "yes"
// (mov al,1; ret), each FSR 4 network with a look at the device.
#pragma once
#include <windows.h>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace pushmpc::amd {

struct Fsr4Network { const char* name; const char* table; };
inline constexpr Fsr4Network kFsr4Networks[] = {   // PmOpen.quality 1, 2, 3 of amd.fsr4; FP8 is closed to all of them
    {"INT8", "ffxProvider_FSR4_Int8"}, {"INT8-2", "ffxProvider_FSR4_Int8_Navi2"}, {"INT8 Lite", "ffxProvider_FSR4Lite_Int8"}};

class OnlyNetwork {
public:
    OnlyNetwork(HMODULE file, const char* table) {   // a table that none has: every network is closed
        const Entry want[] = {{"ffxProvider_FSR4"}, {kFsr4Networks[0].table}, {kFsr4Networks[1].table}, {kFsr4Networks[2].table}};
        if (!file) return;
        for (size_t i = 0; i < std::size(want); ++i) {
            Entry& e = entries_[i] = want[i];
            void** const t = tableOf(file, e.table);
            if (!t || !inCode(file, t[kRunsHere])) return;   // not the file this was written for: untouched
            e.at = t + kRunsHere; e.was = *e.at;
        }
        for (Entry& e : entries_) put(e, std::string_view(e.table) == table ? reinterpret_cast<void*>(&yes) : reinterpret_cast<void*>(&no));
        ready_ = true;
    }
    ~OnlyNetwork() { if (ready_) for (Entry& e : entries_) put(e, e.was); }
    OnlyNetwork(const OnlyNetwork&) = delete;
    OnlyNetwork& operator=(const OnlyNetwork&) = delete;
    bool ready() const { return ready_; }

private:
    static constexpr size_t kRunsHere = 2;   // the third entry: destructor, "is this kind yours", "do you run on this device"
    struct Entry { const char* table = nullptr; void** at = nullptr; void* was = nullptr; };
    std::array<Entry, 4> entries_{};
    bool ready_ = false;

    static bool yes(void*, void*) { return true; }
    static bool no(void*, void*) { return false; }
    static void put(Entry& e, void* to) {
        DWORD before = 0;
        if (VirtualProtect(e.at, sizeof *e.at, PAGE_READWRITE, &before)) { *e.at = to; VirtualProtect(e.at, sizeof *e.at, before, &before); }
    }
    static std::span<const IMAGE_SECTION_HEADER> sections(HMODULE file) {
        const auto base = reinterpret_cast<const uint8_t*>(file);
        const auto nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + reinterpret_cast<const IMAGE_DOS_HEADER*>(base)->e_lfanew);
        return {IMAGE_FIRST_SECTION(nt), nt->FileHeader.NumberOfSections};
    }
    static std::string_view bytes(HMODULE file, const IMAGE_SECTION_HEADER& s) { return {reinterpret_cast<const char*>(file) + s.VirtualAddress, s.Misc.VirtualSize}; }
    static bool inCode(HMODULE file, const void* p) {
        for (const auto& s : sections(file)) {
            const std::string_view b = bytes(file, s);
            if ((s.Characteristics & IMAGE_SCN_MEM_EXECUTE) && p >= b.data() && p < b.data() + b.size()) return true;
        }
        return false;
    }
    // a class's table by the name the compiler left beside it: name -> type -> "complete object locator" -> the entry before the table
    template <class T> static std::optional<size_t> find(std::string_view in, const T& value, size_t from = 0) {
        const size_t at = in.find(std::string_view(reinterpret_cast<const char*>(&value), sizeof value), from);
        return at == in.npos ? std::nullopt : std::optional(at);
    }
    static void** tableOf(HMODULE file, std::string_view name) {
        struct Locator { uint32_t signature, offset, cdOffset, type, classes, self; };
        constexpr size_t kNameInType = 2 * sizeof(void*);
        const auto base = reinterpret_cast<const char*>(file);
        const std::string mangled = ".?AV" + std::string(name) + std::string("@@\0", 3);
        uint32_t type = 0;
        for (const auto& s : sections(file)) if (const size_t at = bytes(file, s).find(mangled); !type && at != std::string_view::npos) type = s.VirtualAddress + uint32_t(at - kNameInType);
        for (const auto& s : sections(file)) {
            const std::string_view b = bytes(file, s);
            if (!type || (s.Characteristics & (IMAGE_SCN_MEM_EXECUTE | IMAGE_SCN_MEM_WRITE))) continue;
            for (auto at = find(b, type); at; at = find(b, type, *at + 1)) {
                if (*at < offsetof(Locator, type)) continue;
                Locator l; std::memcpy(&l, b.data() + *at - offsetof(Locator, type), sizeof l);
                const auto self = b.data() + *at - offsetof(Locator, type);
                if (l.signature != 1 || l.offset || l.self != uint32_t(self - base)) continue;
                if (const auto before = find(b, reinterpret_cast<uintptr_t>(self))) return reinterpret_cast<void**>(const_cast<char*>(b.data() + *before + sizeof(void*)));
            }
        }
        return nullptr;
    }
};

}  // namespace pushmpc::amd

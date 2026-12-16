// Variable refresh switched on for one player alone, by whichever driver or system can do it: the one interface (Writer), the one
// way a value that belongs to a program is changed and put back (ValueWriter), and the one decision who may write what (Follow).
// Pure: the back ends are platform/display/vrr_writers.h (a fake in the contract), the rows schema/vrr.json, the user's choice the
// setting VrrSwitch. NVIDIA's profile walk is policy.h's, behind the same interface (nv_writer.h).
#pragma once
#include <functional>
#include <optional>
#include <string>
#include <vector>
#include "backends.h"
#include "policy.h"

namespace pm::vrr {

enum class SwitchMode { Off, On, Experimental };   // the words of VrrSwitch, in their order

// a player's program here; own = PushMPC's own build of it (its bare name is other programs' too)
struct Program { std::wstring exe, path; bool own = false, asks = false; };   // asks: the player that asks
using Programs = std::vector<Program>;

struct Did { bool ok = true; std::wstring say, log; std::vector<std::wstring> gated; };   // gated: players whose change needs the user's OK first (Allow)
struct Writer {
    virtual ~Writer() = default;
    virtual int State(const Programs&) = 0;        // 1: on for every program it may write, 0: not, -1: it cannot say (no driver, none of its programs)
    virtual Did On(const Programs&, bool mayAsk) = 0;   // mayAsk = false: nothing that makes Windows ask (a player's start)
    virtual Did Allow(const Programs&) { return {}; }   // after the user's OK
    virtual Did Off() = 0;                         // every record goes back, whatever player it is for
    virtual bool Holds() = 0;                      // a record is left
};

// ------------------------------------------------------------------------------------------------ a value per program
using Value = std::optional<std::wstring>;   // none = the program has no entry
struct ValueIo {
    virtual ~ValueIo() = default;
    virtual std::wstring Slot(const Program&) = 0;               // where this program's value lives; empty: it may not be written
    virtual bool Read(const std::wstring& slot, Value&) = 0;     // false: unreadable
    virtual bool Write(const std::wstring& slot, const Value&) = 0;
    virtual std::wstring On(const Value& now) = 0;               // the value with variable refresh switched on
    virtual Value Undo(const Value& now, const Value& old) { (void)old; return now; }   // our part taken out of a value another program changed since
};
// one record per slot, each ONE stored value, so a stop in the middle leaves a whole record or none
struct RecordStore {
    virtual ~RecordStore() = default;
    virtual std::vector<std::wstring> Keys() = 0;
    virtual bool Load(const std::wstring& key, std::wstring& record) = 0;
    virtual bool Save(const std::wstring& key, const std::wstring& record) = 0;
    virtual bool Remove(const std::wstring& key) = 0;
};
struct ValueRecord { Value old; std::wstring ours; };
inline std::wstring Encode(const ValueRecord& r) { return r.old ? std::to_wstring(r.old->size()) + L":" + *r.old + r.ours : L"none:" + r.ours; }
inline bool Decode(const std::wstring& s, ValueRecord& r)
{
    const size_t c = s.find(L':');
    if (c == std::wstring::npos) return false;
    if (s.compare(0, c, L"none") == 0) { r = { std::nullopt, s.substr(c + 1) }; return true; }
    size_t n = 0;
    for (size_t i = 0; i < c; ++i) { if (s[i] < L'0' || s[i] > L'9' || n > s.size()) return false; n = n * 10 + size_t(s[i] - L'0'); }
    if (!c || n > s.size() - c - 1) return false;
    r = { s.substr(c + 1, n), s.substr(c + 1 + n) };
    return true;
}

class ValueWriter : public Writer {
public:
    ValueWriter(const SwitchRow& row, ValueIo& io, RecordStore& records) : m_row(row), m_io(io), m_records(records) {}
    int State(const Programs& ps) override
    {
        int state = -1; Value now;
        for (const Program& p : ps) {
            const std::wstring slot = m_io.Slot(p);
            if (slot.empty() || !m_io.Read(slot, now)) continue;
            const bool on = now && *now == m_io.On(now);
            state = on && state != 0 ? 1 : 0;
        }
        return state;
    }
    Did On(const Programs& ps, bool) override
    {
        Did d; std::wstring done;
        for (const Program& p : ps) {
            const std::wstring slot = m_io.Slot(p);
            if (slot.empty()) continue;
            const std::wstring why = One(slot);
            if (why.empty()) done += (done.empty() ? L"" : L", ") + p.exe; else { d.ok = false; d.say += p.exe + L": " + why + L"; "; }
        }
        if (!done.empty()) d.say += m_row.name + (L": on for " + done) + L"; restart the player to use it" + (m_row.experimental ? L" (Experimental: not tried on a real card yet)" : L"");
        else if (d.ok) d.say = std::wstring(m_row.name) + L": none of the players here can be switched";
        return d;
    }
    Did Off() override
    {
        Did d; std::wstring kept;
        for (const std::wstring& slot : m_records.Keys()) if (!Back(slot, kept)) d.ok = false;
        d.say = d.ok ? m_row.name + std::wstring(L": put back as it was") : m_row.name + std::wstring(L": not everything could be put back; what is left is kept for the next try");
        if (!kept.empty()) d.say += L"; left as they are now, changed since: " + kept;
        return d;
    }
    bool Holds() override { return !m_records.Keys().empty(); }

private:
    std::wstring One(const std::wstring& slot)   // empty: on
    {
        Value now, back;
        if (!m_io.Read(slot, now)) return L"its setting could not be read; left alone";
        const std::wstring want = m_io.On(now);
        if (now && *now == want) return {};   // on already: ours (its record stands) or the user's own (none is made)
        if (!m_records.Save(slot, Encode({ now, want }))) return L"the old value could not be kept; nothing was changed";
        if (m_io.Write(slot, want) && m_io.Read(slot, back) && back == Value(want)) return {};
        if (!(m_io.Read(slot, back) && back == now)) m_io.Write(slot, now);
        if (!(m_io.Read(slot, back) && back == now)) return L"the change was not kept, and the old value is not back yet; turning this off tries again";
        m_records.Remove(slot);
        return L"the change was refused; it is as it was";
    }
    bool Back(const std::wstring& slot, std::wstring& kept)
    {
        std::wstring text; ValueRecord r; Value now, back;
        if (!m_records.Load(slot, text) || !Decode(text, r) || !m_io.Read(slot, now)) return false;
        if (now != r.old) {
            const Value to = now == Value(r.ours) ? r.old : m_io.Undo(now, r.old);
            if (to == now) kept += (kept.empty() ? L"" : L", ") + slot;
            else if (!m_io.Write(slot, to) || !m_io.Read(slot, back) || back != to) return false;
        }
        return m_records.Remove(slot);
    }
    const SwitchRow& m_row; ValueIo& m_io; RecordStore& m_records;
};

// ------------------------------------------------------------------------------------------------ Windows' entry of a program
// "Optimizations for windowed games" (System > Display > Graphics): a windowed DirectX 10 / 11 program that copies its picture to the
// screen (blt model) shows it the newer way (flip model), which can refresh variably. mpv, VLC 3 and MPC Video Renderer show it that way
// by themselves in their default setting (their sources): for them it changes nothing. One text per program, its full path the name, "Token=N;Token=N;" (read on a PC); Windows reads the program's own token
// before the system-wide one (Microsoft, "Navigating the redesigned Graphics settings page"). The tokens' names are in Windows'
// directxdatabasehelper.dll. Only our token is touched: the same text holds the user's GPU choice and Auto HDR.
inline constexpr wchar_t kUpgradeToken[] = L"SwapEffectUpgradeEnable", kUpgradeOn[] = L"1";
struct TokenAt { size_t at = std::wstring::npos, end = 0; std::wstring value; };   // [at, end) with its ';'
inline TokenAt FindToken(const std::wstring& s, const std::wstring& name)
{
    for (size_t at = 0; at < s.size();) {
        const size_t semi = s.find(L';', at), stop = semi == std::wstring::npos ? s.size() : semi, eq = s.find(L'=', at);
        const size_t first = s.find_first_not_of(L' ', at);
        if (eq < stop && IEq(s.substr(first, eq - first), name)) return { first, semi == std::wstring::npos ? stop : stop + 1, s.substr(eq + 1, stop - eq - 1) };
        at = stop + 1;
    }
    return {};
}
inline std::wstring WithToken(const std::wstring& s, const std::wstring& name, const std::optional<std::wstring>& value)   // none: the token goes
{
    const TokenAt t = FindToken(s, name);
    const std::wstring put = value ? name + L"=" + *value + L";" : L"";
    if (t.at != std::wstring::npos) return s.substr(0, t.at) + put + s.substr(t.end);
    if (put.empty()) return s;
    const size_t last = s.find_last_not_of(L' ');
    return s + (last != std::wstring::npos && s[last] != L';' ? L";" : L"") + put;
}
struct WindowsEntry : ValueIo {   // Read / Write: the registry, or a fake
    std::wstring Slot(const Program& p) override { return FindByExe(p.exe) && p.path.find(L":\\") == 1 ? p.path : L""; }
    std::wstring On(const Value& now) override { return now && FindToken(*now, kUpgradeToken).value == kUpgradeOn ? *now : WithToken(now.value_or(L""), kUpgradeToken, kUpgradeOn); }
    Value Undo(const Value& now, const Value& old) override
    {
        if (!now || FindToken(*now, kUpgradeToken).value != kUpgradeOn) return now;   // the user's own choice since
        const TokenAt was = FindToken(old.value_or(L""), kUpgradeToken);
        const std::wstring s = WithToken(*now, kUpgradeToken, was.at == std::wstring::npos ? std::optional<std::wstring>() : was.value);
        return s.empty() && !old ? Value() : Value(s);
    }
};

// ------------------------------------------------------------------------------------------------ who may write
// this PC, or a stand-in: the vendor of the card that drives the player's screen, the back ends that answer here (null: not here)
struct SwitchPc {
    std::function<uint16_t()> vendor;
    std::function<Writer*(const std::string& id)> writer;
    std::function<Programs()> programs;   // the players on this PC, the one that asks marked
};
inline unsigned CardBit(uint16_t vendor) { return vendor == kVenNvidia ? kCardNvidia : vendor == kVenAmd ? kCardAmd : vendor == kVenIntel ? kCardIntel : kCardOther; }
struct Offer { const SwitchRow* row = nullptr; int state = -1; bool holds = false; };   // the first back end that can switch a player here
inline Offer Ask(const SwitchPc& pc)
{
    const unsigned card = CardBit(pc.vendor()); const Programs ps = pc.programs(); Offer o;
    for (const SwitchRow& r : kSwitchRows) {
        Writer* w = pc.writer(r.id);
        if (!w) continue;
        o.holds |= w->Holds();
        if (!o.row && (r.cards & card)) if (const int s = w->State(ps); s >= 0) { o.row = &r; o.state = s; }
    }
    return o;
}
inline void Join(Did& all, Did&& one)
{
    all.ok &= one.ok;
    for (auto& g : one.gated) all.gated.push_back(std::move(g));
    if (!one.say.empty()) all.say += (all.say.empty() ? L"" : L". ") + one.say;
    all.log += one.log;
}
// The one switch: the user's choice -> every back end. On: the ones tried on a real card; Experimental: the others too. A back end the
// choice leaves out puts back what it holds, so Off (and Setup's removal) is one call for all of them.
inline Did Follow(const SwitchPc& pc, SwitchMode mode)
{
    const unsigned card = mode == SwitchMode::Off ? 0 : CardBit(pc.vendor());
    const Programs ps = card ? pc.programs() : Programs{};
    Did all; bool untried = false, any = false;
    for (const SwitchRow& r : kSwitchRows) {
        const bool fits = (r.cards & card) != 0, wanted = fits && (!r.experimental || mode == SwitchMode::Experimental);
        Writer* w = pc.writer(r.id);
        if (!w) continue;
        untried |= fits && !wanted;
        if (wanted) Join(all, w->On(ps, true)); else if (w->Holds()) Join(all, w->Off()); else continue;
        any = true;
    }
    if (!any) all.say = mode == SwitchMode::Off ? L"Nothing to put back." : untried ? L"On this card the switch is Experimental: choose Experimental to use it." : L"Nothing on this PC can switch variable refresh on for a player.";
    return all;
}
inline Did Allow(const SwitchPc& pc) { Did all; const unsigned card = CardBit(pc.vendor()); const Programs ps = pc.programs(); for (const SwitchRow& r : kSwitchRows) if (r.cards & card) if (Writer* w = pc.writer(r.id)) Join(all, w->Allow(ps)); return all; }
// a player's start: the player itself, where the choice is made and it is not switched yet (a player the page does not know was installed later)
inline Did AtStart(const SwitchPc& pc, SwitchMode mode, const Program& self)
{
    Did all;
    if (mode == SwitchMode::Off) return all;
    const unsigned card = CardBit(pc.vendor());
    for (const SwitchRow& r : kSwitchRows)
        if ((r.cards & card) && (!r.experimental || mode == SwitchMode::Experimental))
            if (Writer* w = pc.writer(r.id); w && w->State({ self }) == 0) Join(all, w->On({ self }, false));
    return all;
}

}  // namespace pm::vrr

// The one switch where its change is a whole screen's (schema/vrr.json film): on for every program on that screen while a player with
// PushMPC plays a film there, then back as it was. FilmWriter: switch.h's writer, one value per screen, with the players that hold it: the last
// one gives it back, a player that is gone holds nothing. FilmSwitch: what plays, its screen and the setting, one per player, told by its
// screen host once they have settled (platform/display/hdr_host.h). A film that follows within a few seconds finds the screen as it was. A player that is killed: its helper gives back (platform/os/keeper.h), else the next
// player's start or the screen's return; the setting's Off and Setup's removal give all of it back.
// Pure: the driver, the records, the clock and the other players come in (tests/contract/vrr.cpp).
#pragma once
#include <algorithm>
#include <memory>
#include <mutex>
#include <utility>
#include "../display/settle.h"
#include "film_word.h"
#include "switch.h"

namespace pm::vrr {

// The records of a change that the driver forgets when the PC starts again (AMD's: it is told to keep none): one of an earlier start is of nobody any
// more, and what the screen has now is the user's. boot: this start of the PC (platform/os/process.h BootId)
class OfThisBoot : public RecordStore {
public:
    OfThisBoot(RecordStore& all, std::wstring boot) : m_all(all), m_boot(std::move(boot) + L"|") {}
    std::vector<std::wstring> Keys() override
    {
        std::vector<std::wstring> now; std::wstring text;
        for (const std::wstring& k : m_all.Keys()) if (Load(k, text)) now.push_back(k); else if (m_all.Load(k, text)) m_all.Remove(k);
        return now;
    }
    bool Load(const std::wstring& key, std::wstring& record) override
    {
        if (!m_all.Load(key, record) || record.compare(0, m_boot.size(), m_boot) != 0) return false;
        record.erase(0, m_boot.size()); return true;
    }
    bool Save(const std::wstring& key, const std::wstring& record) override { return m_all.Save(key, m_boot + record); }
    bool Remove(const std::wstring& key) override { return m_all.Remove(key); }
private:
    RecordStore& m_all; std::wstring m_boot;
};
// the players of this PC that hold a screen: one value each in the store, the player -> its screen
struct FilmPlayers {
    RecordStore& holds;
    std::wstring me;
    std::function<bool(const std::wstring& player)> alive;
    std::function<std::shared_ptr<void>(bool patient)> turn;   // one at a time over all players and helpers; null: another has it too long (patient: waits as long as that takes)
    std::function<bool()> keep;                                // a helper that outlives this player waits
};

class FilmWriter : public ValueWriter {
public:
    FilmWriter(const SwitchRow& row, ValueIo& io, RecordStore& records, FilmPlayers players) : ValueWriter(row, io, records), m_players(std::move(players)) {}
    const SwitchRow& Row() const { return m_row; }
    int State(const Programs& ps) override { return ps.empty() || !m_io.Cannot().empty() ? -1 : ValueWriter::State({ ps.front() }); }   // one screen, whoever asks
    // The setting is chosen, or a player starts: nothing is switched before a film plays (Take); one that plays has its screen again, where Off took it a moment ago
    Did On(const Programs& ps, bool chosen) override
    {
        if (const std::wstring no = m_io.Cannot(); !no.empty()) return { false, m_row.name + (L": " + no) };
        if (const auto turn = chosen && Holds() ? m_players.turn(false) : nullptr) {
            std::wstring slot; Held({});
            for (const std::wstring& p : m_players.holds.Keys()) if (m_players.holds.Load(p, slot) && !Recorded(slot)) One(slot);
        }
        return { true, m_row.name + Reach() + (State(ps) < 0 ? L". The screen this was asked on can't, or its driver does not answer" : L"") };
    }
    Did Off() override { const auto turn = m_players.turn(false); if (turn) Held({}); return turn ? ValueWriter::Off() : Did{ false, m_row.name + std::wstring(L": a player is switching it right now; try again") }; }

    bool Holds() override { return ValueWriter::Holds() || !m_players.holds.Keys().empty(); }   // a player that is gone too: Off forgets it

    // This player's film is on the screen. none: another has the turn, ask again
    std::optional<Did> Take(const std::wstring& slot)
    {
        const auto turn = m_players.turn(false);
        if (!turn) return std::nullopt;
        std::wstring mine; const bool looks = m_players.holds.Load(m_players.me, mine) && mine == slot && Recorded(slot);   // the last time the driver took it and could not be read
        const bool shared = !looks && Held(slot);   // a film plays there already: it is on, or as the user has set it since
        if (!shared && !looks) if (Did left = Left(slot); !left.ok) return left;   // of a player that is gone
        if (!m_players.holds.Save(m_players.me, slot)) return Did{ false, m_row.name + std::wstring(L": the player could not be noted; nothing was changed") };
        // the helper waits before the driver is told anything: it may be this very call that the player does not outlive
        Value now; const bool ours = Recorded(slot) || (m_io.Read(slot, now) && !(now && *now == m_io.On(now)));
        const std::wstring helper = !ours ? L"" : m_players.keep() ? L"a helper waits for this player's end" : L"no helper runs: after a kill the next player's start gives it back";
        if (const std::wstring why = shared ? L"" : looks ? Look(slot) : One(slot, true); !why.empty()) {
            const bool left = Recorded(slot);   // the driver may still have it on: this player holds it on, and gives it back
            if (!left) m_players.holds.Remove(m_players.me);
            Did d{ false, m_row.name + (L": " + why), left ? helper : L"" }; d.again = left; return d;
        }
        if (!Recorded(slot)) return Did{ true, m_row.name + std::wstring(L": on already for this screen; left as it is") };
        return Did{ true, m_row.name + Reach(), helper };
    }
    // The film ended or went to another screen. none: ask again
    std::optional<Did> Give(const std::wstring& slot)
    {
        const auto turn = m_players.turn(false);
        if (!turn) return std::nullopt;
        m_players.holds.Remove(m_players.me);
        return Held(slot) ? Did{} : Left(slot);
    }
    // What players that are gone left behind
    Did GiveLeft(bool patient = false)
    {
        if (!Holds()) return {};
        const auto turn = m_players.turn(patient);
        if (!turn) return {};
        Held({});   // forgets the players that are gone
        return Left();
    }

private:
    std::wstring Reach() const { return L": on the screen that shows the film, for every program on it, while the film plays" + Untried(m_row); }
    std::wstring Look(const std::wstring& slot)   // the driver took it a moment ago and could not be read: is it on? (empty)
    {
        std::wstring text; ValueRecord r; Value now;
        if (!m_io.Read(slot, now)) return L"the driver does not say whether it is on";
        if (!m_records.Load(slot, text) || !Decode(text, r)) return L"its record can't be read";
        if (now && *now == m_io.On(now)) { if (*now != r.ours) m_records.Save(slot, Encode({ r.old, *now })); return {}; }
        if (now != r.old) return L"the change was not kept";
        m_records.Remove(slot);   // it did not come
        return One(slot, true);
    }
    bool Recorded(const std::wstring& slot) const { const auto all = m_records.Keys(); return std::find(all.begin(), all.end(), slot) != all.end(); }
    bool Held(const std::wstring& slot)   // by a player that runs
    {
        bool held = false; std::wstring its;
        for (const std::wstring& p : m_players.holds.Keys()) {
            if (!m_players.alive(p)) m_players.holds.Remove(p);
            else held |= m_players.holds.Load(p, its) && its == slot;
        }
        return held;
    }
    Did Left(const std::wstring& only = {})   // back: the recorded screens (or this one) nobody holds; no word where there is none
    {
        std::vector<std::wstring> slots;
        for (const std::wstring& s : m_records.Keys()) if ((only.empty() || s == only) && !Held(s)) slots.push_back(s);
        return slots.empty() ? Did{} : PutBack(slots);
    }
    FilmPlayers m_players;
};
using FilmWriters = std::function<FilmWriter*(const std::string& id)>;   // by the row's id; null: not here
inline Did GiveBackFilms(const FilmWriters& writer, bool patient = false)
{
    Did all;
    for (const SwitchRow& r : kSwitchRows) if (r.film) if (FilmWriter* w = writer(r.id)) Join(all, w->GiveLeft(patient));
    return all;
}

class FilmSwitch {
public:
    struct Os {
        FilmWriters writer;
        std::function<uint16_t(const std::wstring& slot)> vendor;   // of the card that drives this screen
        std::function<SwitchMode()> mode;                           // the setting, read at every decision
    };
    using Log = std::function<void(const std::wstring&)>;
    FilmSwitch(Os os, Log log) : m_os(std::move(os)), m_log(std::move(log)) {}

    static constexpr int64_t kGapMs = 4000;   // no film for so long: none follows (the next file of a playlist; MPC-HC builds its graph anew for each)
    static constexpr int kLooks = 4;          // a driver that can't be read right behind a switch (the screen is dark) is asked so often again

    // ---- all on one thread (the screen watcher's) ----
    void Screens() { Say(GiveBackFilms(m_os.writer)); }   // a player's start; a screen came back
    // a film plays or not, and the screen its window is on, as both have settled. true = ask again a little later
    bool Now(bool film, const display::Where& on, int64_t ms)
    {
        if (film) m_ended.reset(); else m_refused.clear();
        if (!film && m_writer && Wanted(m_writer->Row(), m_os.mode()) && ms - (m_ended ? *m_ended : *(m_ended = ms)) < kGapMs) { Tell({}); return true; }
        const std::wstring want = on.cloned ? std::wstring() : std::wstring(on.attachment.begin(), on.attachment.end());   // a cloned screen is another's too: never switched
        FilmWriter* w = film && !want.empty() ? Fit(want) : nullptr;
        const auto refused = [&] { return std::find(m_refused.begin(), m_refused.end(), want) != m_refused.end(); };
        if (m_writer && (m_writer != w || m_held != want) && !GiveBack()) return true;   // one screen at a time: the old one first
        bool again = false;
        if (w && (!m_writer || m_looks) && !refused()) {
            const auto d = w->Take(want);
            if (!d) return true;
            if (d->ok || d->again) { m_writer = w; m_held = want; } else m_writer = nullptr;
            again = d->again && ++m_looks < kLooks;
            if (!again) { Say(*d); m_looks = 0; if (!d->ok) m_refused.push_back(want); }   // said once, not tried again in this film
        }
        Tell(!w || again ? FilmWord{} : refused() ? FilmWord{ &w->Row(), true } : m_writer ? FilmWord{ &w->Row() } : FilmWord{});
        return again;
    }
    bool Close()   // given back now; false: another has the turn
    {
        if (!m_writer) return true;
        const auto d = m_writer->Give(m_held);
        if (d) { Say(*d); Gone(); }
        return d.has_value();
    }
    bool Holds() const { const std::lock_guard<std::mutex> lk(m_lock); return m_holds; }   // any thread: a screen is this player's to give back
    // ---- any thread ----
    FilmWord Word() const { const std::lock_guard<std::mutex> lk(m_lock); return m_word; }   // of this player's film and its screen now

private:
    FilmWriter* Fit(const std::wstring& slot)
    {
        const SwitchMode mode = m_os.mode(); unsigned card = 0;
        for (const SwitchRow& r : kSwitchRows)
            if (r.film && Wanted(r, mode) && (r.cards & (card ? card : card = CardBit(m_os.vendor(slot))))) if (FilmWriter* w = m_os.writer(r.id)) return w;
        return nullptr;
    }
    bool GiveBack()   // while the player goes on: a driver that can't be read right now is asked again. false: not yet
    {
        const auto d = m_writer->Give(m_held);
        if (!d || (d->again && ++m_looks < kLooks)) return false;
        Say(*d); Gone();
        return true;
    }
    void Gone() { m_writer = nullptr; m_looks = 0; m_ended.reset(); Tell({}); }
    void Tell(const FilmWord& w) { const std::lock_guard<std::mutex> lk(m_lock); m_word = w; m_holds = m_writer != nullptr; }
    void Say(const Did& d) { if (!d.say.empty()) m_log(d.say + (d.log.empty() ? L"" : L" [" + d.log + L"]")); }

    Os m_os; Log m_log;
    FilmWriter* m_writer = nullptr; std::wstring m_held;   // what this player holds
    int m_looks = 0; std::optional<int64_t> m_ended;   // how often the driver was asked again; since when no film plays while the screen is still held
    std::vector<std::wstring> m_refused;
    mutable std::mutex m_lock; FilmWord m_word; bool m_holds = false;
};

}  // namespace pm::vrr

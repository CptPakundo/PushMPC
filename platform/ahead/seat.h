// platform/ahead/seat.h: what a route holds to have its film read ahead. One program reads for a whole process, however many graphs or filters a player makes (mpv makes one at each seek): a route
// takes the seat when it needs it, the newest has it, and the same film goes on as it is. Keep is for a thread that may wait a moment, about once a second; the rest is for the one that shows the
// pictures, and never waits.
#pragma once
#ifdef _WIN32
#include <filesystem>
#include <optional>
#include "client.h"

namespace pm::ahead {

class Seat {
public:
    Seat() = default;
    Seat(const Seat&) = delete;
    ~Seat() { Keep({}); Shared& s = S(); std::lock_guard lock(s.m); if (!s.has) s.client.Close(); }   // nothing of it runs on when a player's module goes

    // The film a player names, as a source: a file on this PC or another one may be opened twice; an address, a device or a name that is no whole path may not
    static Client::Source SourceOf(std::wstring file)
    {
        const bool twice = file.find(L"://") == file.npos && !file.starts_with(L"\\\\.\\") && std::filesystem::path(file).is_absolute();
        return { std::move(file), twice };
    }
    // What the route has now. saving: on battery, and the person wants it to last
    struct Wish { Client::Source source; uint64_t card = 0; bool saving = false; std::wstring program = Client::Program(); };
    void Keep(const std::optional<Wish>& wish)   // none: it needs no word now, and nothing runs for it
    {
        Shared& s = S();
        std::lock_guard lock(s.m);
        if (!wish) {
            if (s.has == this) { s.has = nullptr; s.film.clear(); s.client.End(); }
            return;
        }
        if (s.has != this || s.film != wish->source.file) {
            s.has = nullptr;   // the one before has no say from here on
            if (s.film != wish->source.file) { std::error_code ec; s.film = wish->source.file; s.client.End(); if (std::filesystem::exists(wish->program, ec)) s.client.Open(wish->source, wish->card, wish->program); }
            s.has = this;
        }
        s.client.Saving(wish->saving);
    }

    // The picture that goes to the engine now, by the film's time; follows: the one before it went there too; late: the pictures the player showed late or not at all so far. What is
    // known of the two
    Word Shows(int64_t at, double rate, bool playing, bool follows, int late)
    {
        const int64_t before = at_.exchange(at); rate_ = rate;
        Client* const c = Mine();
        if (!c) return Word::Unknown;
        c->Plays(at, rate, playing); c->Late(late);
        return follows ? c->WordOf(before, at) : Word::Unknown;
    }
    void Stands(bool playing) { if (Client* const c = Mine(); c && at_ != kNowhere) c->Plays(at_, rate_, playing); }   // the player paused, or goes on
    bool Asks() const { return Mine() != nullptr; }   // somebody wants what the guard measures (Saw)
    void Saw(const Seen& pair) { if (Client* const c = Mine()) c->Saw(pair); }
    std::optional<Client::Status> Now() const { if (const Client* const c = S().has == this ? &S().client : nullptr) return c->Now(); return {}; }

private:
    struct Shared { std::mutex m; Client client; std::atomic<const Seat*> has{ nullptr }; std::wstring film; };
    static Shared& S() { static Shared* s = new Shared(); return *s; }   // never destroyed: at a process's end its thread is gone already
    Client* Mine() const { Shared& s = S(); return s.has == this && s.client.Lives() ? &s.client : nullptr; }
    std::atomic<int64_t> at_{ kNowhere }; std::atomic<double> rate_{ 1 };
};

}  // namespace pm::ahead
#endif

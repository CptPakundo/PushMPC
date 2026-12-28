// The status text for a player that lays a picture over its film through a script (mpv, Kodi): the finished box as files of the player's process
// (side_file.h). The script asks first, in one line, <temp>/pushmpc-status-<pid>.ask: "<width> <height> <srgb|pq> <bgra|dds> <step> end". While the text is
// on there is then a list, pushmpc-status-<pid>.txt: a line "<serial> <x> <y> <w> <h> <file>" for each part (none: nothing shows now), then "end"; the parts
// lie beside it under names of their own and are taken away once neither the list nor the one before it names them. Every file is written whole under
// another name first. No script = no question = nothing is painted or written; Off, the end of the film and the end of the script take it all away: what
// cannot be removed then says nothing any more and is owed (Owed), and what a killed player left goes with the next one that shows a text.
#pragma once
#include <algorithm>
#include <atomic>
#include <charconv>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>
#include "../../logic/status/osd_dds.h"
#include "live_show.h"
#include "side_file.h"
#ifndef _WIN32
#include <fcntl.h>
#endif

namespace pm { namespace live {

// What must go and cannot: Windows removes and replaces no file that somebody reads. The process owes it, not the showing that wrote it, which may have ended
// by then: whoever hands pictures over next tries again. Nobody waits for it: the list is emptied where it stands, which a reader does not hinder, and
// an empty one takes the text off the film (pushmpc-status.lua, service.py).
class Owed {
public:
    static void Drop(const std::string& p) { if (Gone(p)) return; Owed& o = One(); const std::lock_guard<std::mutex> l(o.m_lock); o.m_files.insert(p); o.m_any = true; }
    static void Keep(const std::string& p) { Owed& o = One(); const std::lock_guard<std::mutex> l(o.m_lock); o.m_files.erase(p); o.m_any = !o.m_files.empty(); }   // it is written anew
    static void Again() { Owed& o = One(); if (!o.m_any) return; const std::lock_guard<std::mutex> l(o.m_lock); std::erase_if(o.m_files, Gone); o.m_any = !o.m_files.empty(); }
    static bool Gone(const std::string& p) { std::error_code e; std::filesystem::remove(p, e); if (e && p.ends_with(".txt")) Empty(p); return !e; }
    static bool Empty(const std::string& p)   // a list that stands: from now on it says that nothing shows
    {
#ifdef _WIN32
        std::error_code e; std::filesystem::resize_file(p, 0, e);
        return !e && bool(std::ofstream(p, std::ios::binary | std::ios::app) << "end\n" << std::flush);
#else
        (void)p; return false;   // there a reader hinders neither removing nor replacing
#endif
    }
private:
    static Owed& One() { static Owed* const o = new Owed(); return *o; }   // never destroyed, as Held's
    std::mutex m_lock; std::set<std::string> m_files; std::atomic<bool> m_any{ false };
};

class FileShowing : public Showing {
public:
    FileShowing() { box.Given([this](const StatusBox::Picture& p) { return Lay(p); }); }
    ~FileShowing() { Stop(); }
    // the player's number of the film that opens (player_file.h), -1 = it says none. The same one: its engine was made again, a seek
    void Film(long long n) { if (n < 0 || n != m_film) New(); m_film = n; }
    // a picture goes to the player (the deliverer's one thread): when, in Mono100ns, the time aimed for between two, a made one or the film's
    void Handed(int64_t at, double targetMs, bool made)
    {
        const bool look = !m_looked || at - m_looked >= kAskEvery;
        if (look) { m_looked = at; Owed::Again(); }
        if (!box.On()) return Off();
        if (look) {
            const Ask ask = Asked(m_ask);
            if (!ask.of.w) return Off();
            if (!m_open || !m_listed || !(ask == m_ask)) {   // rare: else the player's thread never waits for the files
                const std::lock_guard<std::mutex> l(m_files);
                m_ask = ask;
                if (!m_open) { m_open = true; m_listed = false; }
                if (!m_listed && m_named.empty()) List({});   // with pictures ready the painter comes again by itself
            }
        }
        if (!m_open) return;
        box.Fed(at, targetMs, made);
        box.Get(m_ask.of.w, m_ask.of.h, m_ask.of.ink);
    }
    void Seek() { box.Seek(); }
    void Stop() { Showing::Stop(); Off(); m_looked = 0; }

private:
    static constexpr int64_t kAskEvery = 5000000;   // 100 ns: the question is read twice a second
    struct Ask { StatusAsk of; bool dds = false; int step = 1; bool operator==(const Ask&) const = default; };
    static Ask Asked(const Ask& before)   // before: what it was, which stays while the script writes a new one
    {
        Ask a; unsigned w = 0, h = 0; int step = 1; std::string ink, form, end; std::error_code e;
        const std::string p = SideFile("status", ".ask");
        std::ifstream f(p);
        if (!(f >> w >> h >> ink >> form >> step >> end) || end != "end") return std::filesystem::exists(p, e) ? before : a;
        if (!w || !h || w > kMost || h > kMost || step < 1 || step > 64) return a;
        if ((ink != "srgb" && ink != "pq") || (form != "bgra" && form != "dds")) return a;   // a newer script's word
        a.of = { w, h, ink == "pq" ? OsdInk::Pq : OsdInk::Srgb }; a.dds = form == "dds"; a.step = step;
        return a;
    }
    static constexpr unsigned kMost = 16384;
    void Off()
    {
        if (!m_open) return;
        box.Stop();   // its thread first: it writes no more
        const std::lock_guard<std::mutex> l(m_files);
        m_open = false;
        Owed::Drop(SideFile("status"));
        for (const auto* v : { &m_before, &m_named }) for (const std::string& n : *v) Owed::Drop(SideFolder() + n);
        m_before.clear(); m_named.clear();
    }
    bool Lay(const StatusBox::Picture& p)   // the box's own thread; false = a file could not be written: the box comes again
    {
        const std::lock_guard<std::mutex> l(m_files);
        if (!m_open) return true;
        if (!std::exchange(m_swept, true)) Sweep();
        std::vector<Named> now; bool all = true;
        for (const StatusPart* part : { p ? p->text.get() : nullptr, p ? p->graphs.get() : nullptr }) {
            if (!part || part->canvas.w <= 0 || part->canvas.h <= 0) continue;
            const OsdCanvas grid = m_ask.dds && m_ask.step > 1 ? OsdOnGrid(part->canvas, m_ask.step) : OsdCanvas();
            const OsdCanvas& c = grid.w ? grid : part->canvas;
            std::string name = "pushmpc-status-" + std::to_string(SideSelf()) + "-" + std::to_string(part->serial) + (m_ask.dds ? ".dds" : ".bgra");
            if (std::find(m_named.begin(), m_named.end(), name) == m_named.end() && !Whole(SideFolder() + name, m_ask.dds ? OsdDds(c) : c.bgra)) { all = false; continue; }
            now.push_back({ std::to_string(part->serial) + " " + std::to_string(c.x) + " " + std::to_string(c.y) + " " + std::to_string(c.w) + " " + std::to_string(c.h), std::move(name) });
        }
        return List(now) && all;
    }
    struct Named { std::string place, name; };
    bool List(const std::vector<Named>& now)   // m_files held
    {
        std::string t; std::vector<std::string> names;
        for (const Named& n : now) { t += n.place + " " + n.name + "\n"; names.push_back(n.name); }
        t += "end\n"; Owed::Keep(SideFile("status"));   // the one list of this process: from here on it is this showing's
        if (!Whole(SideFile("status"), std::vector<uint8_t>(t.begin(), t.end())) && !(now.empty() && Owed::Empty(SideFile("status")))) {   // the old list stands: its pictures stay, the new ones are ready
            for (const std::string& n : names) if (std::find(m_named.begin(), m_named.end(), n) == m_named.end()) m_named.push_back(n);
            return false;
        }
        for (const std::string& n : m_before) if (std::find(m_named.begin(), m_named.end(), n) == m_named.end() && std::find(names.begin(), names.end(), n) == names.end()) Owed::Drop(SideFolder() + n);
        m_before = std::exchange(m_named, std::move(names)); m_listed = true;
        return true;
    }
    static bool Whole(const std::string& p, const std::vector<uint8_t>& bytes)   // one try, no wait: m_files is held, and the box comes again
    {
        const std::string part = p + ".part"; std::error_code e, left;
        std::filesystem::remove(part, e);
#ifdef _WIN32
        FILE* const f = std::fopen(part.c_str(), "wbx");
#else
        const int fd = ::open(part.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);   // a shared /tmp: this user's alone, never through another's link
        FILE* const f = fd < 0 ? nullptr : ::fdopen(fd, "wb");
#endif
        if (!f) return false;
        const bool wrote = std::fwrite(bytes.data(), 1, bytes.size(), f) == bytes.size();
        if (std::fclose(f) == 0 && wrote && (std::filesystem::rename(part, p, e), !e)) return true;
        std::filesystem::remove(part, left);
        return false;
    }
    static void Sweep()
    {
        static constexpr std::string_view kOurs = "pushmpc-status-";
        std::error_code e;
        for (std::filesystem::directory_iterator i(SideFolder(), e), end; !e && i != end; i.increment(e)) {
            const std::filesystem::path::string_type raw = i->path().filename().native();
            std::string name;
            for (const auto c : raw) if (c > 0 && c < 0x7F) name += char(c);   // ours is plain letters throughout
            uint32_t pid = 0;
            if (name.size() == raw.size() && name.starts_with(kOurs) && std::from_chars(name.data() + kOurs.size(), name.data() + name.size(), pid).ec == std::errc() && pid && !SideRuns(pid)) Owed::Gone(i->path().string());   // not ours to owe: else the next sweep
        }
    }
    std::mutex m_files;   // the box's thread writes, the deliverer's opens and ends
    Ask m_ask; std::atomic<bool> m_open{ false }, m_listed{ false }; bool m_swept = false;   // m_listed: the list is this opening's
    std::vector<std::string> m_named, m_before;   // the parts the list names, and the one before it
    int64_t m_looked = 0; long long m_film = -1;
};

// What an engine holds that the player makes again at every seek: this module's one showing, which ends with the last that holds it. So the box goes on as
// it stood, and Brief does not begin again
class Held {
public:
    Held() { ++Count(); }
    ~Held() { if (--Count() == 0) One().Stop(); }
    Held(const Held&) = delete; Held& operator=(const Held&) = delete;
    FileShowing* operator->() const { return &One(); }
    static FileShowing& One() { static FileShowing* const s = new FileShowing(); return *s; }   // never destroyed: the last film may end after the statics
private:
    static std::atomic<int>& Count() { static std::atomic<int> n{ 0 }; return n; }
};

} }  // namespace pm::live

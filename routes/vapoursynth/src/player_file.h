// The player's file number through a side file per process: <temp>/pushmpc-file-<pid>.txt (temp: TMP, else TEMP on
// Windows; TMPDIR, else /tmp elsewhere: the same rule as the scripts that write it).
//
// mpv re-creates its filters on every seek and a warm core goes on to the next playlist file, so a filter cannot tell
// a seek from a new file by itself. PushMPC's mpv scripts (routes/mpv/mpv/pushmpc-native.lua, integrations/mpv/pushmpc.lua)
// count the files in mpv's on_preloaded hook (mpv waits for it: the file is open, its decoder and filters are not
// started yet) and write the count here; the native engine (mpvnative pmeng_module.cpp: the file option) and the
// VapourSynth plugin (pushmpc.Enhance: its file argument) read it at every open when no file= was given. A new number:
// the held-frame route's gate starts from zero on a reused core; the same number (a seek, a re-add in the same file)
// keeps it. The filter's options and user-data never carry the number, so a playlist never adds a filter again (a
// re-add after playback started drops mpv's read-ahead).
// Version mixing fails open: an older engine or plugin does not read the file, an older script does not write it (no
// number: as before), and a file a dead process with the same pid left behind is a constant (never a reset; the
// scripts write 0 when they load).
// Not covered: VLC (vlcplugin has no file number), players without PushMPC's mpv scripts (a user's own --vf=pushmpc
// gets the number only in an mpv that runs one of them), and the gate itself is pushcore's (Windows): the Linux hook
// and the other engines read and log the number, nothing there resets. mpv's loop-playlist starts every pass as a new
// file (a reset each pass; loop-file is a seek: kept). A script loaded while a file already plays gives that file one
// reset at its next open (no number, then a number: the hosts take it as a new file).
#pragma once
#include "../../../base/env.h"   // the one environment reader
#include <cstdio>
#include <cstdlib>
#include <string>
#if defined(_WIN32)
#include <process.h>
#else
#include <unistd.h>
#endif

namespace pmvs {

// the side file of this process ("" when no temp folder is known: then there is no number)
inline std::string PlayerFilePath()
{
#if defined(_WIN32)
    const char* t = pm_env("TMP");
    if (!t || !*t) t = pm_env("TEMP");
    if (!t || !*t) return std::string();
    const int pid = _getpid();
#else
    const char* t = pm_env("TMPDIR");
    if (!t || !*t) t = "/tmp";
    const int pid = int(getpid());
#endif
    std::string d(t);
#if defined(_WIN32)
    if (d.back() != '/' && d.back() != '\\') d += '\\';
#else
    if (d.back() != '/') d += '/';
#endif
    return d + "pushmpc-file-" + std::to_string(pid) + ".txt";
}

// "N" (digits, then only white space) -> N; anything else -> -1 (not given)
inline long long ParsePlayerFile(const char* s)
{
    if (!s) return -1;
    long long n = 0;
    int digits = 0;
    for (; *s >= '0' && *s <= '9'; ++s) {
        if (++digits > 15) return -1;
        n = n * 10 + (*s - '0');
    }
    for (; *s == ' ' || *s == '\t' || *s == '\r' || *s == '\n'; ++s) {}
    return digits > 0 && *s == '\0' ? n : -1;
}

// the number in this process's side file, -1 when there is none
inline long long PlayerFileNumber()
{
    const std::string p = PlayerFilePath();
    if (p.empty()) return -1;
    FILE* f = std::fopen(p.c_str(), "rb");
    if (!f) return -1;
    char b[40] = {};
    const size_t n = std::fread(b, 1, sizeof(b) - 1, f);
    std::fclose(f);
    b[n] = '\0';
    return ParsePlayerFile(b);
}

}  // namespace pmvs

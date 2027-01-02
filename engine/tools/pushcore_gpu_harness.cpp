// pushcore_gpu_harness: the GPU path of pushcore.dll, end to end, with no window.
//  - loads pushcore.dll by full path (LOAD_WITH_ALTERED_SEARCH_PATH), as the MPC-VR fork will;
//  - creates its own D3D11 device on the NVIDIA adapter and decodes the clip with FFmpeg D3D11VA
//    into decoder texture arrays (what LAV Video hands MPC-VR);
//  - submits each decoded slice, polls outputs, and "presents" each one by waiting on its fence and
//    copying it into a D3D11 backbuffer-sized texture, then returns it (pushcore_presented);
//  - reads pixels back only for the frames picked with --save (PNG via WIC), never otherwise;
//  - checks counts, kinds and timestamps, logs per-stage GPU times and throughput.
//
// usage: pushcore_gpu_harness <video> <outdir> [--pushfps DIR] [--frames N] [--start S] [--paced 0|1]
//            [--copy 0|1]
// --root DIR: the app root pushcore resolves runtimes and user data from (default: the --pushfps folder).
// --pushfps DIR: the folder whose pushcore.dll (and FFmpeg DLLs) the run loads. Default: the harness exe's own folder
// (the build puts pushcore.dll next to it). The first output line names the dll loaded, with its file time and size. [--save 0,1,2,60] [--data DIR] [--sr 0|1] [--fg 0|1] [--multiplier N] [--warmup N]
//            [--shaders DIR] [--subtitles 0|1] [--held 0|1] [--gray W]
// --held 1: held-frame re-timing (PushCoreSettings.heldFrames; implies the PushMPC settings route). The per-source count
// check then becomes: real outputs at their source time, generated ones strictly between the real output before them
// and their batch's real frame, all in order; the output steps are reported on the 1/k grid (EVENNESS line).
// --gray W: every output's luma, box-downscaled to W pixels wide, appended to <outdir>\gray.raw (header: width,
// height as uint32; then one byte per pixel per output, in output order; outputs.csv gives the times) for a motion
// and judder analysis.
// --deband off|low|medium|high|anime, --srfamily standard|highbitrate|streaming, --srtarget WxH (the target class by
// its height: 1440 / 2160 / 2880; the source's shape is kept): test switches of the settings route
// --anime N: the anime upscaler (srMethod PMML) with model PUSHCORE_ANIME_SR_* N (settings route; the pmml runtime
// comes from PMML_RUNTIME, the registry or the install, PMML_ANIME_SR_BACKEND picks the backend)
// --subtitles 1: PushFPS's Subtitle Hold (PushCoreSettings.subtitleHold; implies the PushMPC settings route)
// --shaders: the compiled shaders pushcore uses. Default: the build tree's own (<harness folder>\..\shaders, the
// shaders built from the patched PushFPS source) when that folder exists, else <pushfps>\shaders. A copy of an
// installed PushFPS carries its upstream shaders, without PushMPC's (PushMpcHudCount, the patched
// VfgShotChange and YuvToLinearRgb), so the cut guard and the DV P5 path would not be what the filter runs.
// --start defaults to 1752 s (clip A's motion scene): a shorter clip needs --start 0, else "no first frame".
// Live HUD Lock's and Subtitle Hold's fidelity tests (synthetic, or a file with --keep: the dropped frames are the truth):
// --grain N[,AT:M ...]: PushCoreSettings.grainRemoval (settings route), changed live to M after source AT
// --hudlock 0|1|2: PushCoreSettings.hudLock (settings route); the HUD LOCK line reports its state and what it found
// --hdrcurve ID[:PEAK] | settings: Veyra's HDR curve preset through the hosts' one fill (core_fill.h HdrCurveFillCore; PEAK as
//   the user's Display peak); settings = HdrCurve + DisplayPeak read from the registry as the hosts read them; HDR output only
// --vision KIND[:PERCENT]: Colour vision assist over every picture handed out: 1 red-weak, 2 green-weak, 3 blue-weak (PUSHCORE_EXT_COLOUR_VISION)
// --sdrcurve TIMES[:PEAK]: PushMPC's SDR to HDR curve, highlights TIMES paper white (HDR boost), PEAK the screen's (PUSHCORE_EXT_SDR_CURVE); SDR output only
// --setting Key=Word (repeatable): a wired row of schema/settings.json (core column) pinned to one of its words or an in-range
// number, sent through wire::Fill as every host sends it (the core alone drops what its run does not use); --holdflags N: holdFlags
// --scene logo|ticker|translucent|noise|null|slowpan|startmove|subtitle: with synthetic:WxH, a textured background that pans under
//   static overlays composited before the NV12 conversion, as broadcast video has them (HudScene below); mask.raw = the
//   overlay's pixels (uint32 width, height, then one byte per pixel, 1 = overlay). On a file (8-bit NV12 only) the same
//   overlay, still, onto every decoded frame (HudScene::nv12Over). Either way SUBZONE = Subtitle Hold's band at that size
// --scene grain:N[,ACROSS,DOWN] with synthetic:WxH, --grain 1 --sr 0 --fg 0 --multiplier 1: grain removal (with --grain-back 1: and putting it back) on the drawn truth set (tests/support/grain_scene.h) under grain of N codes, as coarse as those taps,
//   8 bit, or 10 bit with --synth-hdr 1 --hdr-display 1. The levels are given, no gap counts as a pause; every picture is read back as luma codes and judged (TRUTH
//   lines). A chart of every code goes first: what the core shows for it says which code a shown value is
// --keep N: file input, every Nth decoded frame from --start on is submitted (the stream rate / N, the decoder's times): a
//   --keep 1 --backend none run of the same file and --start is the full-rate truth of a --keep N frame generation run
// --fine K: the synthetic source at K times the rate (frame i shows time i/K, 30*K fps): the ground truth run, with
//   --backend none, for a K-times frame generation run of the same scene
// --dump N: every output of source frame >= N appended to dump.raw (uint32 width, height; then per output uint32
//   source, subframe, kind (0 real, 1 generated) and the RGBA8 pixels); scored by tests/hud-lock-score.py
// --synth-hdr 1[,PEAK,CLL,FALL]: (optional: the stream's static metadata; OUTPUT META prints the core's output metadata) with synthetic:WxH, a static P010 PQ BT.2020 frame instead: top half a grey ramp (PQ 0.05..10000 nits,
//   linear in PQ code across x), bottom half BT.2020 R, G, B at 10000 nits and R at 1000 nits (HDR curve proof, HDRC-2d2b2)
// --disc 0: no submit carries the discontinuity flag, not the first one and not the one after a --step-at seek: the resets inside the core
//   alone must start the stream over
// --step-out S: a --step-mode 1 seek flushes as soon as source frame S is out, whatever waits behind it; with S the last frame whose
//   look-ahead is complete at --step-at, every run shows and drops the same frames
// --prepared 1: every synthetic picture is made before the first submit, and the end of the stream is told with pushcore_drain. With
//   PUSHMPC_TEST_OFF=idle no gap between two submits counts as a pause, so this PC's load cannot change which frames are planned together
// --drawn K[,AT:M ...]: the synthetic source (a --scene too) holds each picture for K frames (drawings on twos, threes), from source AT for M. With --check 1, --cut N (a multiple
//   of K) and PUSHMPC_TEST_OFF=vetoes,budget the source repair lays its span streams' pictures over the held frames right before the
//   cut: the REPAIR line says whether each is the one whole picture before the cut (PUSHMPC_SPAN_STREAM=flow | fsr | frc picks the stream)
// --flash N: from frame N on the synthetic picture is 60 codes brighter, the same shot (the jump into a flash, with Flash protection on)
// --flash-len L: the flash of --flash lasts L frames (1: the flash frame Flash protection holds whole); without it, to the end
// --redraw K: a patch of the synthetic picture is drawn anew every K frames while the square goes on moving (drawings on twos over a moving
//   layer: the drawn evidence of the hold compose needs about 50 such frames, then line art and the patch itself are held)
// --counts 1: one COUNTS line per source frame and one for the end: what the process put on the card (engine/tools/gpu_counts.h)
// --player 0: without the stand-in player (engine/tools/player_stand.h): the core gets no lock, and nobody changes the context's state between its holds
// --runtime DIR: PushCoreConfig.runtimeDir (PushFlow's files in DIR\pushflow)
#include "../../base/env.h"   // the one environment reader
#include "../../base/utf8.h"
#include "platform/core/loader.h"
#include "platform/core/change_over.h"   // --step-mode 4, the video memory of a graph
#include "platform/gpu/adapter.h"
#include "logic/picture/areas.h"   // --areas
#include "pushmpc/hud_scene.h"
#include "engine/tools/span_look.h"   // --spans: the span block and the account, held against their rules
#include "routes/vapoursynth/third_party/pushfps-portable/include/veyra/pipeline/PushOverlay.h"   // subtitleZoneFor (SUBZONE)
#include "engine/tools/warp_adapter.h"   // --adapter warp: the one WARP pick
#include "engine/tools/gpu_counts.h"   // --counts
#include "engine/tools/player_stand.h"   // --player
#include "engine/tools/d3d12_debug.h"   // PUSHMPC_TEST_D3D12_DEBUG
#include "tests/support/grain_look.h"   // --scene grain

#define NOMINMAX
#include <windows.h>
#include <d3d11_4.h>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <wincodec.h>
#include <wrl/client.h>
#include "../../logic/settings/core_fill.h"   // HdrCurveFillCore, pm::Settings: the hosts' settings fill
#include "../../logic/hdr/sdr_curve.h"
#include "../../logic/picture/colour_vision.h"
#include "../../logic/settings/stored.h"   // PlainNumber
#include "../../routes/dshow/src/PushMpcSettings.h"   // LoadSettings (--hdrcurve settings)
#include "../../platform/core/core_account.h"
#include "../../platform/os/thread_stack.h"   // pm::ThreadFrames: the stacks of the watchdog
#include <tlhelp32.h>
#include <dbghelp.h>
#pragma comment(lib, "dbghelp.lib")

#include <algorithm>
#include <atomic>
#include <chrono>
#include <climits>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <format>
#include <functional>
#include <fstream>
#include <iostream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/hwcontext.h>
#include <libavutil/hwcontext_d3d11va.h>
#include <libavutil/pixdesc.h>
}

using Microsoft::WRL::ComPtr;
using Clock = std::chrono::steady_clock;

namespace {

// P312 --two-graph-mode 5 watchdog: armed from the handover to the last close; when nothing was presented / closed for 2 s it
// samples every thread's stack twice (pm::ThreadFrames), writes a
// minidump and pushcore_debugPhase of the open graphs to watchdog.txt; after 20 s without progress it ends the process
// (exit code 0xDEAD0005)
std::atomic<int64_t> g_wdLast{0};
std::atomic<bool> g_wdArmed{false};
std::atomic<DWORD> g_wdMainTid{0}, g_wdCloseTid{0};
std::atomic<PushCore*> g_wdGraphs[3]{};   // quick (while its close has not returned), donor, main
int64_t wdNow() { return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now().time_since_epoch()).count(); }
void wdTick() { g_wdLast = wdNow(); }
void wdSample(FILE* f, int which) {
    const DWORD self = GetCurrentThreadId(), pid = GetCurrentProcessId();
    std::vector<DWORD> tids;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    THREADENTRY32 te{}; te.dwSize = sizeof(te);
    if (snap != INVALID_HANDLE_VALUE && Thread32First(snap, &te)) do { if (te.th32OwnerProcessID == pid && te.th32ThreadID != self) tids.push_back(te.th32ThreadID); } while (Thread32Next(snap, &te));
    if (snap != INVALID_HANDLE_VALUE) CloseHandle(snap);
    fprintf(f, "=== sample %d: %zu threads (main %lu, quick-close %lu)\n", which, tids.size(), g_wdMainTid.load(), g_wdCloseTid.load());
    std::vector<std::vector<DWORD64>> pcs;
    for (const DWORD t : tids) pcs.push_back(pm::ThreadFrames(t, 48));   // all of them first, then their names
    alignas(SYMBOL_INFO) char symBuf[sizeof(SYMBOL_INFO) + 512];
    for (size_t i = 0; i < tids.size(); ++i) {
        const DWORD t = tids[i];
        fprintf(f, "--- thread %lu%s%s\n", t, t == g_wdMainTid ? " [MAIN: submit/poll/present]" : "", t == g_wdCloseTid ? " [QUICK CLOSE]" : "");
        for (int k = 0; k < int(pcs[i].size()); ++k) {
            HMODULE m = nullptr; char mod[MAX_PATH] = "?";
            if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<LPCSTR>(pcs[i][k]), &m) && m) {
                GetModuleFileNameA(m, mod, MAX_PATH);
                if (const char* s = strrchr(mod, '\\')) memmove(mod, s + 1, strlen(s));
            }
            auto* si = reinterpret_cast<SYMBOL_INFO*>(symBuf); memset(si, 0, sizeof(SYMBOL_INFO)); si->SizeOfStruct = sizeof(SYMBOL_INFO); si->MaxNameLen = 511;
            DWORD64 disp = 0; IMAGEHLP_LINE64 ln{}; ln.SizeOfStruct = sizeof(ln); DWORD ld = 0;
            const bool sym = SymFromAddr(GetCurrentProcess(), pcs[i][k], &disp, si) != FALSE;
            const bool line = SymGetLineFromAddr64(GetCurrentProcess(), pcs[i][k], &ld, &ln) != FALSE;
            fprintf(f, "  %2d %s+0x%llX %s%s+0x%llX %s:%lu\n", k, mod, m ? pcs[i][k] - reinterpret_cast<DWORD64>(m) : pcs[i][k], sym ? "" : "",
                    sym ? si->Name : "?", sym ? disp : 0ull, line ? ln.FileName : "", line ? ln.LineNumber : 0ul);
        }
    }
    fflush(f);
}
void wdStart(const std::filesystem::path& outDir, decltype(PushCoreApi::debugPhase) phaseFn) {
    std::thread([outDir, phaseFn] {
        FILE* f = _wfopen((outDir / L"watchdog.txt").wstring().c_str(), L"w");
        if (!f) return;
        SymSetOptions(SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS | SYMOPT_LOAD_LINES);
        SymInitialize(GetCurrentProcess(), nullptr, TRUE);
        int samples = 0;
        for (;;) {
            Sleep(100);
            if (!g_wdArmed) { samples = 0; continue; }
            const int64_t idle = wdNow() - g_wdLast;
            if (idle > 2000 && samples < 2 && idle > 2000 + 500 * samples) {
                if (samples == 0) {
                    fprintf(f, "HANG: no output / close for %lld ms\n", idle);
                    std::printf("HANG: no output / close for %lld ms (stacks in watchdog.txt)\n", idle); std::fflush(stdout);
                    HANDLE df = CreateFileW((outDir / L"hang.dmp").wstring().c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
                    if (df != INVALID_HANDLE_VALUE) {
                        MiniDumpWriteDump(GetCurrentProcess(), GetCurrentProcessId(), df, MINIDUMP_TYPE(MiniDumpWithThreadInfo | MiniDumpWithUnloadedModules | MiniDumpWithHandleData), nullptr, nullptr, nullptr);
                        CloseHandle(df);
                    }
                }
                const char* names[3] = {"quick", "donor", "main"};
                for (int g = 0; g < 3; ++g) if (PushCore* p = g_wdGraphs[g].load(); p && phaseFn) { char b[512]{}; phaseFn(p, b, sizeof(b)); fprintf(f, "phase %s: %s\n", names[g], b); }
                wdSample(f, ++samples);
            }
            if (idle > 20000) {
                fprintf(f, "HARD TIMEOUT: %lld ms without progress, ending the process\n", idle); fclose(f);
                std::printf("HANG HARD TIMEOUT (%lld ms)\n", idle); std::fflush(stdout);
                TerminateProcess(GetCurrentProcess(), 0xDEAD0005);
            }
        }
    }).detach();
}

std::string utf8(const std::wstring& s) { return pm::stored::Bytes(s); }
double msBetween(Clock::time_point a, Clock::time_point b) { return std::chrono::duration<double, std::milli>(b - a).count(); }

struct Agg { double mean = -1, median = -1, p95 = -1; size_t n = 0; };
Agg aggregate(std::vector<double> v) {
    Agg a;
    v.erase(std::remove_if(v.begin(), v.end(), [](double x) { return x < 0; }), v.end());
    if (v.empty()) return a;
    std::sort(v.begin(), v.end());
    a.n = v.size();
    double s = 0; for (double x : v) s += x;
    a.mean = s / double(v.size());
    a.median = v.size() % 2 ? v[v.size() / 2] : 0.5 * (v[v.size() / 2 - 1] + v[v.size() / 2]);
    a.p95 = v[std::min(v.size() - 1, size_t(std::ceil(0.95 * double(v.size()))) - 1)];
    return a;
}

AVPixelFormat pickD3D11(AVCodecContext*, const AVPixelFormat* formats) {
    for (const AVPixelFormat* p = formats; *p != AV_PIX_FMT_NONE; ++p)
        if (*p == AV_PIX_FMT_D3D11) return *p;
    std::cout << "decoder offers no D3D11 format\n";
    return AV_PIX_FMT_NONE;
}

bool savePng(const std::wstring& path, const uint8_t* rgba, uint32_t w, uint32_t h, uint32_t pitch) {
    ComPtr<IWICImagingFactory> f;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&f)))) return false;
    ComPtr<IWICStream> stream; ComPtr<IWICBitmapEncoder> enc; ComPtr<IWICBitmapFrameEncode> fr;
    if (FAILED(f->CreateStream(&stream)) || FAILED(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE))) return false;
    if (FAILED(f->CreateEncoder(GUID_ContainerFormatPng, nullptr, &enc)) || FAILED(enc->Initialize(stream.Get(), WICBitmapEncoderNoCache))) return false;
    if (FAILED(enc->CreateNewFrame(&fr, nullptr)) || FAILED(fr->Initialize(nullptr)) || FAILED(fr->SetSize(w, h))) return false;
    WICPixelFormatGUID fmt = GUID_WICPixelFormat24bppBGR;
    if (FAILED(fr->SetPixelFormat(&fmt)) || fmt != GUID_WICPixelFormat24bppBGR) return false;
    std::vector<uint8_t> bgr(size_t(w) * h * 3);
    for (uint32_t y = 0; y < h; ++y) {
        const uint8_t* s = rgba + size_t(y) * pitch;
        uint8_t* d = bgr.data() + size_t(y) * w * 3;
        for (uint32_t x = 0; x < w; ++x) { d[3 * x] = s[4 * x + 2]; d[3 * x + 1] = s[4 * x + 1]; d[3 * x + 2] = s[4 * x]; }
    }
    if (FAILED(fr->WritePixels(h, w * 3, UINT(bgr.size()), bgr.data())) || FAILED(fr->Commit()) || FAILED(enc->Commit())) return false;
    return true;
}
using pushmpc::hud::scene::HudScene;   // Live HUD Lock's synthetic scenes (--scene), pushmpc/hud_scene.h
}  // namespace

// the test options this run hands the core (PushCoreApi.testOptions) from the harness's own words: PUSHMPC_TEST_OFF = a comma-separated list of budget,
// idle, vetoes, layin; PUSHMPC_TEST_GRAIN_MERGE_SD = the grain merge's 6 deviations (the levels times the default strength); the scene is --scene grain's, which counts no gap as a pause; each: --grain-each 1. false: a word the core cannot take (the run would show something else)
static bool handTestOptions(const PushCoreApi& api, const GrainLook& scene, bool each, const std::string& score) {
    PushCoreTestOptions o{sizeof o}; if (each) o.flags |= PUSHCORE_TEST_GRAIN_EACH;
    const std::string off = pm_env_str("PUSHMPC_TEST_OFF"), sd = pm_env_str("PUSHMPC_TEST_GRAIN_MERGE_SD");
    if (off.empty() && sd.empty() && !scene && !each && score.empty()) return true;
    static const std::map<std::string, uint32_t> parts{{"budget", PUSHCORE_TEST_NO_BUDGET}, {"idle", PUSHCORE_TEST_NO_IDLE}, {"vetoes", PUSHCORE_TEST_NO_VETOES}, {"layin", PUSHCORE_TEST_NO_LAY_IN}};
    std::stringstream list(off); bool ok = true;
    for (std::string w; std::getline(list, w, ',');) { const auto it = parts.find(w); if (it == parts.end()) ok = false; else o.flags |= it->second; }
    if (!sd.empty()) { std::istringstream in(sd); for (double& v : o.grainLevels) { ok = ok && bool(in >> v); v /= pm::grain::kStrengthDefault; } o.flags |= PUSHCORE_TEST_GRAIN_LEVELS; }
    if (scene) { const auto likes = scene.taps.likes(); std::fill_n(o.grainLevels, pm::grain::kBands, scene.grain); o.grainLikeness[0] = likes.across1; o.grainLikeness[1] = likes.down1; o.flags |= PUSHCORE_TEST_GRAIN_LEVELS | PUSHCORE_TEST_NO_IDLE; }
    ok = ok && score.copy(o.score, sizeof o.score - 1) == score.size() && api.testOptions && api.testOptions(&o) == PUSHCORE_OK;
    std::cout << std::format("TEST OPTIONS off '{}' grain levels '{}' score '{}': {}\n", off, sd, score, ok ? "handed to the core" : "NOT TAKEN (an unknown part or method, or a core without testOptions)");
    return ok;
}

int wmain(int argc, wchar_t** argv) {
    bool hdrDisplay = false;   // --hdr-display 1: an HDR presenter (HDR sources stay HDR10, PQ BT.2020)
    if (argc < 3) {
        std::cout << "usage: pushcore_gpu_harness <video> <outdir> [--pushfps DIR] [--frames N] [--start S] [--paced 0|1]"
                     " [--copy 0|1] [--save 0,1,2,60] [--data DIR] [--sr 0|1] [--fg 0|1] [--multiplier N] [--warmup N] [--shaders DIR]\n";
        return 2;
    }
    const std::wstring input = argv[1];
    const std::filesystem::path outDir = argv[2];
    // the harness's own file: its folder is the default --pushfps (the build's pushcore.dll sits next to it)
    const std::filesystem::path exe = [] { wchar_t p[MAX_PATH]{}; GetModuleFileNameW(nullptr, p, MAX_PATH); return std::filesystem::path(p); }();
    std::wstring pushfps = exe.parent_path().wstring(), root, data, shaderDir;   // root: --root (default: the dll folder)
    std::string argNotes;   // notes on options, printed after the "loaded" line (that line is always the first)
    bool haveData = false;
    unsigned maxFrames = 120, warmup = 10, idleMs = 0;
    bool swapOpen = false;
    unsigned twoGraphMode = 0;   // P301 --two-graph-mode: 1 donor released before the main graph opens; 2 donor kept open, main closes first;
                                 // 3 donor kept open, both close together (two threads); 4 = 3 without the upgrade (parked session never taken);
                                 // 5 a parked quick graph (P312); 6 / 7 its route gate handed over / adopted across a reopen (C5c)
    unsigned twoGraphAt = 0;   // --two-graph N: a donor graph opens first; the main graph opens as the swap's; handover after N frames
    int warmWaitMs = -1;   // --warm-reopen N: prewarm, N ms wait, the open, a second open after the close; WARM lines from pushcore.log (-1 = off)
    double start = 1752;
    bool paced = false, copy = false;
    std::set<uint64_t> save{0, 1, 2, 60};
    int sr = -1, fgOpt = -1, mult = -1;
    int fgLevelOpt = -1;   // P483: --fglevel N (>= 0): submit with a clock (steady clock from the first submit) and fgLevel N; -1 = plain submit
    std::vector<std::pair<uint64_t, int>> fgLevelAt;   // P490: --fglevel-at "i:N,i:N": from source submit index i use fgLevel N (implies the clock)
    std::vector<std::pair<uint64_t, int>> aheadAt;   // --ahead "i:w,i:w": PushCoreSubmitTiming.ahead w for the pair that ends at source i; what the guard measured of each pair goes into pairs.csv (0:0 = that alone)
    std::vector<std::pair<uint64_t, int>> pairKAt;   // CAD-4a --pairk-at "i:k,i:k": from source submit index i, PushCoreSubmitTiming.pairMultiplier k (submit2; clock off unless --fglevel)
    auto schedule = [](const std::wstring& v, std::vector<std::pair<uint64_t, int>>& out) {   // "i:N,i:N", sorted by i
        for (size_t p0 = 0; p0 < v.size();) {
            size_t p1 = v.find(L',', p0); if (p1 == std::wstring::npos) p1 = v.size();
            const std::wstring e = v.substr(p0, p1 - p0); const size_t c = e.find(L':');
            if (c != std::wstring::npos) out.emplace_back(uint64_t(_wtoi64(e.substr(0, c).c_str())), _wtoi(e.substr(c + 1).c_str()));
            p0 = p1 + 1;
        }
        std::sort(out.begin(), out.end());
    };
    uint32_t grayWidth = 0;
    // PushMPC's own settings instead of a chain session (--backend vfg|dlssg|pushflow|fsr|frc|nvof|xefg|vpl|none, --srmethod rtx|fsr|nis|xess|ivsr|dlss): the filter's route
    bool useSettings = false, pinned = false;
    pm::wire::Values pins;   // --setting: each wired row's pinned value, Auto (kUnset) by default
    bool animeWanted = false, srAsked = false, fgAsked = false;   // --srmethod / --anime, --backend named the method; another one running is a FAIL
    // G10: --adapter nvidia (default) | intel | amd | any | warp (Windows' software GPU, sets PUSHMPC_TEST_WARP=1 for pushcore);
    // <video> = synthetic:WxH = no file: a textured square moving over a textured background, a hard cut at --cut N
    // (default 0 = none), 30 fps; --check 1 reads every output back and checks the square's position in the generated
    // frames and the hold on the cut pair; --selftest xefg|xess|ivsr|vpl|bridge|all runs pushcore_selfTest on the adapter
    // (--record 1 stores the hardware results; tools/pushcore_selftest is the stand-alone version)
    std::wstring adapterPick = L"nvidia", selfTest, runtimeOpt;
    SpanLook spanLook; bool spanCheck = false;
    bool grainEach = false;   // --grain-each 1
    GrainLook truth;   // --scene grain
    HudScene hud; bool hudWanted = false; uint32_t fine = 1, keep = 1; int64_t dumpFrom = -1;
    std::vector<std::pair<uint64_t, uint64_t>> drawnFrom; uint64_t cutAt = 0, drawn = 1, flashAt = 0, flashLen = UINT64_MAX, redraw = 0; float synMeta[3]{}; bool synHdr = false, checkMotion = false, selfTestRecord = false, flagged = true, prepared = false;
    uint64_t stepAt = 0, stepOut = UINT64_MAX, shown = 0; unsigned stepMode = 0;   // P423 TEST ONLY
    bool counts = false, player = true; std::string score;
    uint64_t discAt = 0;   // P675g TEST ONLY (--disc-at N): source frame N is submitted with PUSHCORE_SUBMIT_DISCONTINUITY (a cut at that frame)
    std::vector<std::pair<uint64_t, std::function<void(PushCoreSettings&)>>> live;   // TEST ONLY --nr-dials-at / --hdrcurve-at / --multiplier-at: the live changes (after source N)
    PushCoreSettings ps{};
    ps.structSize = sizeof(ps); ps.source = PUSHCORE_SETTINGS_PUSHMPC; ps.sr = 1; ps.srQuality = 4; ps.srTarget = PUSHCORE_SR_TARGET_4K;
    ps.multiplier = 4; ps.vfgQuality = 1; ps.nrTone = ps.nrStructure = 1; ps.fgBackend = PUSHCORE_FG_VFG; ps.fgTier = 1;
    ps.srMethod = PUSHCORE_SR_METHOD_RTX; ps.cutGuard = 1; ps.debandStrength = PUSHCORE_DEBAND_MEDIUM;
    for (int i = 3; i + 1 < argc; i += 2) {
        const std::wstring k = argv[i], v = argv[i + 1];
        if (k == L"--backend") {   // the name at index PUSHCORE_FG_* (none: VFG at 1x; an unknown name: "unknown option" below)
            static const wchar_t* const names[] = {L"vfg", L"dlssg", L"pushflow", L"fsr", L"frc", L"nvof", L"xefg", L"vpl"};
            uint32_t i = 0; while (i < std::size(names) && v != names[i]) ++i;
            if (v == L"none") { useSettings = true; ps.fgBackend = PUSHCORE_FG_VFG; ps.multiplier = 1; continue; }
            if (i < std::size(names)) { useSettings = fgAsked = true; ps.fgBackend = i; continue; }
        }
        if (k == L"--score") {   // "<part>/<method>[:<level>]" (engine/src/part_methods.h): this one method may run on a card it is not meant for, in this process
            score = utf8(v);
            if (v.starts_with(L"core-dml/")) SetEnvironmentVariableW(L"PUSHMPC_TEST_DMLVFG_ANY", L"1");   // the engine's own file asks by this name
            continue;
        }
        if (k == L"--fglite") { ps.fgLite = _wtoi(v.c_str()); continue; }
        if (k == L"--q") { ps.vfgQuality = uint32_t(_wtoi(v.c_str())); ps.fgTier = ps.vfgQuality; continue; }
        if (k == L"--srq") { const int q = _wtoi(v.c_str()); ps.sr = q > 0; ps.srQuality = q > 0 ? uint32_t(q) : 2u; continue; }
        if (k == L"--srmethod") {   // the name at index PUSHCORE_SR_METHOD_* (an unknown name: "unknown option" below)
            static const wchar_t* const names[] = {L"rtx", L"fsr", L"nis", L"xess", L"ivsr", nullptr, nullptr, nullptr, L"dlss"};
            uint32_t i = 0; while (i < std::size(names) && !(names[i] && v == names[i])) ++i;
            if (i < std::size(names)) { useSettings = srAsked = true; ps.srMethod = i; continue; }
        }
        if (k == L"--adapter" || k == L"--vendor") { adapterPick = v; continue; }
        if (k == L"--counts") { counts = v != L"0"; continue; }
        if (k == L"--player") { player = v != L"0"; continue; }   // 0: no lock is given and nobody else is at the context
        if (k == L"--cut") { cutAt = uint64_t(_wtoi64(v.c_str())); continue; }
        if (k == L"--flash") { flashAt = uint64_t(_wtoi64(v.c_str())); continue; }
        if (k == L"--flash-len") { flashLen = uint64_t(_wtoi64(v.c_str())); continue; }
        if (k == L"--redraw") { redraw = uint64_t(_wtoi64(v.c_str())); continue; }
        if (k == L"--drawn") {
            drawn = uint64_t(std::max(1, _wtoi(v.c_str())));
            for (size_t c = v.find(L','); c != std::wstring::npos; c = v.find(L',', c + 1))
                drawnFrom.emplace_back(uint64_t(_wtoi(v.c_str() + c + 1)), uint64_t(std::max(1, _wtoi(v.c_str() + v.find(L':', c) + 1))));
            continue;
        }
        if (k == L"--synth-hdr") { synHdr = _wtoi(v.c_str()) != 0; swscanf_s(v.c_str(), L"%*d,%f,%f,%f", &synMeta[0], &synMeta[1], &synMeta[2]); continue; }
        if (k == L"--check") { checkMotion = _wtoi(v.c_str()) != 0; continue; }
        if (k == L"--selftest") { selfTest = v; continue; }
        if (k == L"--record") { selfTestRecord = _wtoi(v.c_str()) != 0; continue; }
        if (k == L"--target") { ps.srTarget = v == L"1440p" ? PUSHCORE_SR_TARGET_1440P : v == L"5k" ? PUSHCORE_SR_TARGET_5K : PUSHCORE_SR_TARGET_4K; continue; }
        if (k == L"--cutguard") { ps.cutGuard = _wtoi(v.c_str()); continue; }
        // Neural Rendering on the settings route: --nr 0|1; --nr-dials i,t,s,k,style,mask,res,temporal,size,model (intensity,
        // tone, structure, skin, style, auto mask, residual total, temporal 0|1, NrSizePolicy number, model 0 B | 1 A) sets
        // PUSHCORE_EXT_NR_DIALS (and NR on)
        if (k == L"--nr") { useSettings = true; ps.nr = _wtoi(v.c_str()) != 0 ? 1 : 0; continue; }
        // TEST ONLY live changes: right after source N the run's settings with this edit go through pushcore_setSettings +
        // pushcore_applySettings (a player's live path); the returns, the frames inside and the output info are printed (LIVE-AT),
        // the core's log says whether it applied live. No reload follows. --nr-dials-at "N:<the 10 --nr-dials values>" (NR on +
        // these dials); --hdrcurve-at "N:<Veyra preset id[:display peak]>" or "N:off" (only the HDR curve fields: the live-only class);
        // --multiplier-at "N:k[,N:k]" (CAD-2: frame generation k per source frame, k <= the graph's: the live multiplier; OUTPUT META mult=)
        if (k == L"--multiplier-at") {
            std::vector<std::pair<uint64_t, int>> ks; schedule(v, ks);
            if (ks.empty() || std::any_of(ks.begin(), ks.end(), [](const auto& e) { return e.first == 0 || e.second < 1; })) {
                std::cout << "--multiplier-at needs N:k[,N:k], N >= 1, k >= 1\n"; return 1;
            }
            for (const auto& e : ks) live.emplace_back(e.first, [mk = e.second](PushCoreSettings& s2) { s2.multiplier = uint32_t(mk); });
            continue;
        }
        // --areas "<text>" (logic/picture/areas.h Read; a text it refuses: the bit without a box) and --areas-at "N:<text>" or "N:off": live from source N on
        if (k == L"--areas" || k == L"--areas-at") {
            const size_t c = k == L"--areas" ? 0 : v.find(L':') + 1;
            const std::string text(v.begin() + std::ptrdiff_t(c), v.end());
            const auto edit = [text](PushCoreSettings& s2) {
                const auto l = pm::areas::Read(text).value_or(pm::areas::List{});
                std::memcpy(s2.areas, &l, sizeof s2.areas);
                s2.extMask = text == "off" ? s2.extMask & ~PUSHCORE_EXT_AREAS : s2.extMask | PUSHCORE_EXT_AREAS;
            };
            useSettings = true;
            if (c) live.emplace_back(uint64_t(_wtoi64(v.c_str())), edit); else edit(ps);
            continue;
        }
        if (k == L"--nr-dials-at") {
            float f[10]{}; unsigned long long at = 0;
            if (swscanf_s(v.c_str(), L"%llu:%f,%f,%f,%f,%f,%f,%f,%f,%f,%f", &at, &f[0], &f[1], &f[2], &f[3], &f[4], &f[5], &f[6], &f[7], &f[8], &f[9]) != 11 || at == 0) {
                std::cout << "--nr-dials-at needs N:<10 comma-separated --nr-dials values>, N >= 1\n";
                return 1;
            }
            live.emplace_back(uint64_t(at), [f](PushCoreSettings& s2) {
                s2.nr = 1; s2.extMask |= PUSHCORE_EXT_NR_DIALS; s2.nrIntensity = f[0]; s2.nrTone = f[1]; s2.nrStructure = f[2]; s2.nrSkin = f[3];
                s2.nrStyle = uint32_t(int(f[4])); s2.nrAutoMask = uint32_t(int(f[5])); s2.nrResidualTotal = f[6];
                s2.nrTemporal = uint32_t(int(f[7])); s2.nrSize = uint32_t(int(f[8])); s2.nrModel = uint32_t(int(f[9]));
            });
            continue;
        }
        if (k == L"--hdrcurve-at") {
            const size_t c = v.find(L':');
            const uint64_t at = c == std::wstring::npos ? 0 : uint64_t(_wtoi64(v.substr(0, c).c_str()));
            if (!at) { std::cout << "--hdrcurve-at needs N:<preset[:peak]> or N:off, N >= 1\n"; return 1; }
            pm::Settings st; const std::wstring id = v.substr(c + 1);
            if (id != L"off") { st.hdrCurve = utf8(id.substr(0, id.find(L':'))); st.displayPeak = id.find(L':') != std::wstring::npos ? _wtoi(id.c_str() + id.find(L':') + 1) : 0; }
            live.emplace_back(at, [st](PushCoreSettings& s2) {
                s2.extMask &= ~uint32_t(PUSHCORE_EXT_HDR_CURVE); std::memset(s2.hdrCurve, 0, sizeof(s2.hdrCurve)); s2.hdrCurvePeakNits = 0;
                pm::HdrCurveFillCore(s2, st, 0.0f);
            });
            continue;
        }
        if (k == L"--nr-dials") {
            useSettings = true;
            float f[10]{};
            if (swscanf_s(v.c_str(), L"%f,%f,%f,%f,%f,%f,%f,%f,%f,%f", &f[0], &f[1], &f[2], &f[3], &f[4], &f[5], &f[6], &f[7], &f[8], &f[9]) != 10) {
                std::cout << "--nr-dials needs 10 comma-separated values: intensity,tone,structure,skin,style,mask,residual,temporal,size,model\n";
                return 1;
            }
            ps.nr = 1; ps.extMask |= PUSHCORE_EXT_NR_DIALS;
            ps.nrIntensity = f[0]; ps.nrTone = f[1]; ps.nrStructure = f[2]; ps.nrSkin = f[3]; ps.nrStyle = uint32_t(int(f[4])); ps.nrAutoMask = uint32_t(int(f[5]));
            ps.nrResidualTotal = f[6]; ps.nrTemporal = uint32_t(int(f[7])); ps.nrSize = uint32_t(int(f[8])); ps.nrModel = uint32_t(int(f[9]));
            continue;
        }
        // test switches (settings route): deband, the RTX VSR model family, the SR output height
        if (k == L"--deband") {
            useSettings = true;
            ps.deband = v == L"off" ? 0 : 1;
            ps.debandStrength = v == L"low" ? PUSHCORE_DEBAND_LOW : v == L"high" ? PUSHCORE_DEBAND_HIGH : v == L"anime" ? PUSHCORE_DEBAND_ANIME : PUSHCORE_DEBAND_MEDIUM;
            continue;
        }
        if (k == L"--srfamily") {
            useSettings = true;
            ps.srFamily = v == L"highbitrate" ? PUSHCORE_SR_FAMILY_HIGH_BITRATE : v == L"streaming" ? PUSHCORE_SR_FAMILY_STREAMING : PUSHCORE_SR_FAMILY_STANDARD;
            continue;
        }
        if (k == L"--srtarget") {   // WxH: pushcore's ABI takes a target class (1440p / 4K / 5K) and keeps the source's shape
            useSettings = true;
            const size_t x = v.find(L'x');
            const int tw = _wtoi(v.c_str()), th = x == std::wstring::npos ? 0 : _wtoi(v.c_str() + x + 1);
            ps.srTarget = th == 1440 ? PUSHCORE_SR_TARGET_1440P : th == 2880 ? PUSHCORE_SR_TARGET_5K : PUSHCORE_SR_TARGET_4K;
            if (th != 1440 && th != 2160 && th != 2880)
                argNotes += std::format("--srtarget {}x{}: no such class; 4K (2160 lines) is used\n", tw, th);
            argNotes += std::format("--srtarget {}x{}: the output is the source's shape fitted to {} lines (a 16:9 source: exactly {})\n", tw, th,
                                    th == 1440 ? 1440 : th == 2880 ? 2880 : 2160, th == 1440 ? "2560x1440" : th == 2880 ? "5120x2880" : "3840x2160");
            continue;
        }
        if (k == L"--anime") {   // test switch: the anime upscaler (srMethod PMML), model by PUSHCORE_ANIME_SR_* index
            useSettings = true;
            ps.sr = 1; ps.srMethod = PUSHCORE_SR_METHOD_PMML; ps.animeSrModel = uint32_t(_wtoi(v.c_str())); animeWanted = srAsked = true;
            continue;
        }
        if (k == L"--subtitles") { useSettings = true; ps.subtitleHold = _wtoi(v.c_str()); continue; }
        if (k == L"--held") { useSettings = true; ps.heldFrames = _wtoi(v.c_str()); continue; }
        if (k == L"--grain-back") { useSettings = true; if ((truth.back = v == L"1")) ps.extMask |= PUSHCORE_EXT_GRAIN_BACK; continue; }   // what the merge takes goes back over the shown picture
        if (k == L"--grain-each") { grainEach = v == L"1"; continue; }   // ... drawn anew for every shown picture
        if (k == L"--grain") {   // N[,AT:M ...]: grainRemoval N, then M live after source AT
            useSettings = true; ps.grainRemoval = _wtoi(v.c_str());
            for (size_t c = v.find(L','); c != std::wstring::npos; c = v.find(L',', c + 1))
                live.emplace_back(uint64_t(_wtoi(v.c_str() + c + 1)), [m = _wtoi(v.c_str() + v.find(L':', c) + 1)](PushCoreSettings& s2) { s2.grainRemoval = m; });
            continue;
        }
        if (k == L"--hudlock") { useSettings = true; ps.hudLock = _wtoi(v.c_str()); continue; }
        if (k == L"--setting") {   // Key=Word: the row by its schema key, the value by the row's words or range (wire::Legal)
            useSettings = pinned = true;
            const std::string kv = utf8(v), key = kv.substr(0, kv.find('=')), word = kv.substr(std::min(kv.size(), key.size() + 1));
            int row = -1;
            for (int r = 0; r < pm::wire::kRowCount; ++r) if (_stricmp(key.c_str(), pm::settings::kTable[pm::wire::kRows[r].desc].key) == 0) row = r;
            if (row >= 0 && pm::wire::Parse(pm::wire::kRows[row], std::string_view(word), pins.v[row])) continue;
            std::cout << "--setting " << kv << ": not a wired key with one of its words or an in-range number (schema/settings.json)\n";
            return 2;
        }
        if (k == L"--hdrcurve") {   // Veyra preset id[:display peak nits] (PUSHCORE_EXT_HDR_CURVE); runs on HDR output only
            useSettings = true; pm::Settings st = v == L"settings" ? pm::LoadSettings() : pm::Settings{};
            if (v != L"settings") { st.hdrCurve = utf8(v.substr(0, v.find(L':'))); st.displayPeak = v.find(L':') != std::wstring::npos ? _wtoi(v.c_str() + v.find(L':') + 1) : 0; }
            pm::HdrCurveFillCore(ps, st, 0.0f);
            continue;
        }
        if (k == L"--vision") {   // KIND[:PERCENT] (PUSHCORE_EXT_COLOUR_VISION; logic/picture/colour_vision.h)
            const size_t at = v.find(L':');
            useSettings = true; ps.colourVision = pm::vision::WordOf({ pm::vision::Kind(_wtoi(v.c_str())), at == std::wstring::npos ? pm::vision::kMost : uint32_t(_wtoi(v.c_str() + at + 1)) });
            ps.extMask |= ps.colourVision ? PUSHCORE_EXT_COLOUR_VISION : 0u;
            continue;
        }
        if (k == L"--sdrcurve") {
            const size_t at = v.find(L':');
            const pm::hdr::SdrCurve c = pm::hdr::SdrCurveFor(float(_wtof(v.c_str())), at == std::wstring::npos ? 0.0f : float(_wtof(v.c_str() + at + 1)), 0.0f, false);
            useSettings = true; ps.extMask |= PUSHCORE_EXT_SDR_CURVE;
            ps.sdrCurveWhite = c.white; ps.sdrCurveGain = c.gain; ps.sdrCurveGamma = c.gamma; ps.sdrCurveAverage = c.average;
            continue;
        }
        if (k == L"--holdflags") { useSettings = true; ps.holdFlags = uint32_t(std::wcstoul(v.c_str(), nullptr, 0)); continue; }   // PUSHCORE_HOLD_* (signs 4 needs --held 1)
        if (k == L"--scene" && v.rfind(L"grain:", 0) == 0) { std::istringstream in(utf8(v.substr(6))); char comma; if (!(in >> truth.grain)) truth.grain = -1; in >> comma >> truth.taps.across >> comma >> truth.taps.down; prepared = true; if (!truth) { std::cout << "unknown scene " << utf8(v) << "\n"; return 2; } continue; }
        if (k == L"--scene") { if (!hud.set(utf8(v))) { std::cout << "unknown scene " << utf8(v) << "\n"; return 2; } hudWanted = true; continue; }
        if (k == L"--spans") { spanCheck = _wtoi(v.c_str()) != 0; continue; }   // the span block of every source frame checked (SpanFault), the fullest one shown
        if (k == L"--fine") { fine = uint32_t(std::clamp(_wtoi(v.c_str()), 1, 16)); continue; }
        if (k == L"--keep") { keep = uint32_t(std::max(1, _wtoi(v.c_str()))); continue; }
        if (k == L"--dump") { dumpFrom = _wtoi64(v.c_str()); continue; }
        if (k == L"--runtime") { runtimeOpt = v; continue; }
        if (k == L"--gray") { grayWidth = uint32_t(_wtoi(v.c_str())); continue; }
        if (k == L"--pushfps") pushfps = v;
        else if (k == L"--root") root = v;   // the app root pushcore resolves runtimes and user data from (cfg.pushfpsDir)
        else if (k == L"--shaders") shaderDir = v;
        else if (k == L"--frames") maxFrames = unsigned(_wtoi(v.c_str()));
        else if (k == L"--start") start = _wtof(v.c_str());
        else if (k == L"--paced") paced = _wtoi(v.c_str()) != 0;
        else if (k == L"--copy") copy = _wtoi(v.c_str()) != 0;
        else if (k == L"--hdr-display") hdrDisplay = _wtoi(v.c_str()) != 0;
        else if (k == L"--data") { data = v; haveData = true; }
        else if (k == L"--sr") sr = _wtoi(v.c_str());
        else if (k == L"--fg") fgOpt = _wtoi(v.c_str());
        else if (k == L"--multiplier") mult = _wtoi(v.c_str());
        else if (k == L"--fglevel") fgLevelOpt = _wtoi(v.c_str());
        else if (k == L"--fglevel-at") { schedule(v, fgLevelAt); if (!fgLevelAt.empty() && fgLevelOpt < 0) fgLevelOpt = fgLevelAt.front().second; }
        else if (k == L"--pairk-at") schedule(v, pairKAt);
        else if (k == L"--ahead") schedule(v, aheadAt);
        else if (k == L"--warmup") warmup = unsigned(_wtoi(v.c_str()));
        else if (k == L"--swap-open") swapOpen = _wtoi(v.c_str()) != 0;   // P290 test hook: open as a seamless swap's graph
        else if (k == L"--two-graph") { twoGraphAt = unsigned(_wtoi(v.c_str())); swapOpen = twoGraphAt > 0; }   // P294: donor + swap graph, release/upgrade after N frames
        else if (k == L"--two-graph-mode") twoGraphMode = unsigned(_wtoi(v.c_str()));   // P301, see above
        else if (k == L"--warm-reopen") warmWaitMs = std::max(0, _wtoi(v.c_str()));   // see above
        else if (k == L"--step-at") stepAt = uint64_t(_wtoi64(v.c_str()));   // P423 TEST ONLY: after source N, step --step-mode
        else if (k == L"--disc-at") discAt = uint64_t(_wtoi64(v.c_str()));   // P675g TEST ONLY, see discAt
        else if (k == L"--step-out") stepOut = uint64_t(_wtoi64(v.c_str()));
        else if (k == L"--prepared") prepared = _wtoi(v.c_str()) != 0;
        else if (k == L"--disc") flagged = _wtoi(v.c_str()) != 0;
        else if (k == L"--step-mode") stepMode = unsigned(_wtoi(v.c_str()));   // 1 seek (flush), 2 drain + reload, 3 drain before the close, 4 another graph beside the running one takes over
        else if (k == L"--idle") idleMs = unsigned(_wtoi(v.c_str()));   // keep the open core idle this long before the close (idle cost)
        else if (k == L"--save") {
            save.clear();
            size_t p = 0;
            while (p < v.size()) { const size_t e = v.find(L',', p); const auto s = v.substr(p, e == std::wstring::npos ? std::wstring::npos : e - p); if (!s.empty()) save.insert(uint64_t(_wtoi64(s.c_str()))); if (e == std::wstring::npos) break; p = e + 1; }
        } else { std::cout << "unknown option " << utf8(k) << "\n"; return 2; }
    }
    std::filesystem::create_directories(outDir);
    if (FAILED(CoInitializeEx(nullptr, COINIT_MULTITHREADED))) return 2;
    if (const char* e = pm_env("PUSHMPC_TEST_D3D12_DEBUG"); e && *e == '1') d3d12debug::start();

    if (root.empty()) root = pushfps;
    // --- pushcore.dll by full path; its FFmpeg/FidelityFX imports resolve from its own folder ---
    // first output line: which pushcore.dll this run tests (full path, file time, size), so a stale dll shows at once
    const std::wstring dllPath = std::filesystem::absolute(std::filesystem::path(pushfps) / L"pushcore.dll").wstring();
    std::string dllInfo = utf8(dllPath) + " | not found";
    if (WIN32_FILE_ATTRIBUTE_DATA fa{}; GetFileAttributesExW(dllPath.c_str(), GetFileExInfoStandard, &fa)) {
        FILETIME lt{}; SYSTEMTIME st{}; FileTimeToLocalFileTime(&fa.ftLastWriteTime, &lt); FileTimeToSystemTime(&lt, &st);
        dllInfo = std::format("{} | {:04}-{:02}-{:02} {:02}:{:02}:{:02} local | {} bytes", utf8(dllPath), st.wYear, st.wMonth, st.wDay, st.wHour,
                              st.wMinute, st.wSecond, (uint64_t(fa.nFileSizeHigh) << 32) | fa.nFileSizeLow);
    }
    HMODULE dll = LoadLibraryExW(dllPath.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!dll) { std::cout << "cannot load " << dllInfo << " | error " << GetLastError() << "\n"; return 1; }
    std::cout << "loaded  " << dllInfo << "\nharness " << utf8(exe.wstring()) << "\n" << argNotes;
    SetDllDirectoryW(pushfps.c_str());   // the harness's own delay-loaded FFmpeg (same files)
    PushCoreApi table;
    if (const std::string why = pm::TakeTable(pm::CoreEntry(dll), table); !why.empty()) { std::cout << why << "\n"; return 1; }
    const PushCoreApi* const api = &table;   // the player's lock goes round an older core's calls (player_stand.h)
    std::cout << std::format("ABI     {} to {}\n", api->oldest, api->now);
    if (!handTestOptions(*api, truth, grainEach, score)) return 1;

    // --- D3D11 device on the NVIDIA adapter (or --adapter's), as LAV/MPC-VR would have it ---
    const bool warpAdapter = adapterPick == L"warp";
    const bool synthetic = input.rfind(L"synthetic:", 0) == 0;
    ComPtr<IDXGIFactory1> factory;
    CreateDXGIFactory1(IID_PPV_ARGS(&factory));
    ComPtr<IDXGIAdapter1> adapter, best;
    SIZE_T bestMem = 0;
    if (warpAdapter) best = WarpAdapter();   // warp_adapter.h: pushcore's D3D12 side may then take WARP (by LUID)
    else for (UINT i = 0; factory->EnumAdapters1(i, &adapter) != DXGI_ERROR_NOT_FOUND; ++i) {
        DXGI_ADAPTER_DESC1 d{}; adapter->GetDesc1(&d);
        const uint32_t want = adapterPick == L"intel" ? 0x8086u : adapterPick == L"amd" ? 0x1002u : adapterPick == L"any" ? 0u : 0x10DEu;
        if ((d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) || (want && d.VendorId != want)) continue;
        // strictly more memory: DXGI can list one GPU twice (equal memory, another LUID where NGX does not init); the first
        // such entry is the one the player and the filter use
        if (!best || d.DedicatedVideoMemory > bestMem) { best = adapter; bestMem = d.DedicatedVideoMemory; }
    }
    if (!best) { std::cout << "no " << utf8(adapterPick) << " adapter\n"; return 1; }
    uint64_t bestLuid = 0;
    { DXGI_ADAPTER_DESC1 d{}; best->GetDesc1(&d); bestLuid = (uint64_t(uint32_t(d.AdapterLuid.HighPart)) << 32) | d.AdapterLuid.LowPart; }
    // --selftest: pushcore_selfTest on this adapter, then exit (0 = passed)
    if (!selfTest.empty()) {
        const uint32_t which = selfTest == L"xess" ? PUSHCORE_SELFTEST_XESS_SR : selfTest == L"ivsr" ? PUSHCORE_SELFTEST_IVSR
                             : selfTest == L"vpl" ? PUSHCORE_SELFTEST_VPL_FI : selfTest == L"bridge" ? PUSHCORE_SELFTEST_BRIDGE
                             : selfTest == L"all" ? 31u : PUSHCORE_SELFTEST_XEFG;
        if (mult >= 2) SetEnvironmentVariableW(L"PUSHMPC_SELFTEST_XEFG_MULTIPLIER", std::to_wstring(mult).c_str());
        if (maxFrames != 120) SetEnvironmentVariableW(L"PUSHMPC_SELFTEST_FRAMES", std::to_wstring(maxFrames).c_str());
        if (!api->selfTest) { std::cout << "SELFTEST: this core has no self-test\n"; return 1; }
        std::vector<char> report(32768);
        const uint32_t flags = (warpAdapter ? PUSHCORE_SELFTEST_FLAG_WARP : 0u) | (selfTestRecord ? PUSHCORE_SELFTEST_FLAG_RECORD : 0u);
        const int r = api->selfTest(warpAdapter ? 0 : bestLuid, root.c_str(), which, flags, report.data(), uint32_t(report.size()));
        std::cout << "SELFTEST " << utf8(selfTest) << ": " << report.data() << "\n" << (r == PUSHCORE_OK ? "PASS" : "FAIL") << "\n";
        return r == PUSHCORE_OK ? 0 : 1;
    }
    if (counts && !gpucounts::start(best.Get())) { std::cout << "--counts cannot count on this adapter\n"; return 1; }
    ComPtr<ID3D11Device> device; ComPtr<ID3D11DeviceContext> imm;
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
    if (FAILED(D3D11CreateDevice(best.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, (synthetic ? 0 : D3D11_CREATE_DEVICE_VIDEO_SUPPORT) | D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                                 levels, 2, D3D11_SDK_VERSION, &device, nullptr, &imm))) { std::cout << "D3D11CreateDevice failed\n"; return 1; }
    { ComPtr<ID3D10Multithread> mt; if (SUCCEEDED(device.As(&mt))) mt->SetMultithreadProtected(TRUE); }
    if (spanCheck) spanLook.hostInit(device.Get(), imm.Get());
    ComPtr<ID3D11DeviceContext4> imm4; imm.As(&imm4);
    PlayerStand stand;
    if (player && !stand.open(device.Get(), imm.Get())) { std::cout << "--player: the stand-in player did not start\n"; return 1; }
    { DXGI_ADAPTER_DESC1 d{}; best->GetDesc1(&d); std::cout << "D3D11 device on " << utf8(d.Description) << std::format(" LUID {:08X}:{:08X}\n", unsigned(d.AdapterLuid.HighPart), d.AdapterLuid.LowPart); }

    // --- D3D11VA decode on that device ---
    // G10: the synthetic source (no decoder): NV12 frames made on the CPU, BT.709 limited range, 30 fps. A red textured
    // square moves by (vx, vy) per frame over a textured grey background; at frame --cut the background and the square's
    // path change completely (a hard cut).
    struct Synth {
        uint32_t W = 0, H = 0, S = 0; double vx = 0, vy = 0; uint64_t cut = 0;
        double px(double t) const { return W * 0.15 + vx * t; }
        double py(double t) const { return H * 0.30 + vy * t; }
        // RGB (8-bit) of frame k at continuous time t (t = k for real frames; scene = 0 before the cut, 1 after)
        void rgb(double t, int scene, std::vector<uint8_t>& img) const {
            img.assign(size_t(W) * H * 3, 0);
            const double sx = scene ? W * 0.6 - vx * (t - double(cut)) : px(t), sy = scene ? H * 0.55 : py(t);
            for (uint32_t y = 0; y < H; ++y) for (uint32_t x = 0; x < W; ++x) {
                uint8_t* p = &img[(size_t(y) * W + x) * 3];
                const bool c = ((x / 16) + (y / 16)) & 1;
                if (!scene) { p[0] = uint8_t(70 + (c ? 30 : 0) + (x * 37 % 19)); p[1] = uint8_t(80 + (y * 13 % 23)); p[2] = uint8_t(90 + ((x + y) % 29)); }
                else { p[0] = uint8_t(20 + (y * 7 % 31)); p[1] = uint8_t(120 + (c ? 50 : 0)); p[2] = uint8_t(60 + (x * 11 % 37)); }
                const double qx = x + 0.5 - sx, qy = y + 0.5 - sy;
                if (qx >= 0 && qy >= 0 && qx < S && qy < S) {
                    const bool cc = ((int(qx) / 6) + (int(qy) / 6)) & 1;
                    p[0] = uint8_t(cc ? 240 : 210); p[1] = uint8_t(cc ? 40 : 70); p[2] = uint8_t((int(qx) * 9 + int(qy) * 5) & 63);
                }
            }
        }
        void redrawn(uint64_t drawing, std::vector<uint8_t>& img) const {   // --redraw: a patch above the square's path, no drawing a shift of another
            for (uint32_t y = H / 16; y < H / 16 + S; ++y) for (uint32_t x = W / 2; x < W / 2 + S; ++x)
                std::fill_n(&img[(size_t(y) * W + x) * 3], 3, uint8_t((((x / 8) * 73) ^ ((y / 8) * 151) ^ (drawing * 199) ^ ((x / 8) * (y / 8) * (drawing + 3))) % 8 * 36));
        }
        void nv12(const std::vector<uint8_t>& rgb, uint8_t* dst, uint32_t pitch) const {   // BT.709 limited range (hud_scene.h RgbTo420)
            uint8_t* uv = dst + size_t(pitch) * H;
            pushmpc::hud::scene::RgbTo420(rgb.data(), W, H, dst, pitch, uv, uv + 1, pitch, 2);
        }
        void p010(uint8_t* dst, uint32_t pitch) const {   // --synth-hdr: BT.2020 NCL limited range, PQ, 10 bits in the high bits
            auto pq = [](double nits) { const double y = std::pow(nits / 10000.0, 0.1593017578125); return std::pow((0.8359375 + 18.8515625 * y) / (1 + 18.6875 * y), 78.84375); };
            const double e0 = pq(0.05), r1k = pq(1000);
            auto px = [&](uint32_t x, uint32_t y, double* e) {   // R'G'B' of pixel (x, y)
                if (y < H / 2) { e[0] = e[1] = e[2] = e0 + (1 - e0) * x / (W - 1); return; }
                const uint32_t q = std::min(3u, 4 * x / W); e[0] = q == 0 ? 1 : q == 3 ? r1k : 0; e[1] = q == 1; e[2] = q == 2;
            };
            auto put = [](uint8_t* p, double v) { const uint16_t w = uint16_t(std::clamp(std::lround(v), 0L, 1023L) << 6); std::memcpy(p, &w, 2); };
            for (uint32_t y = 0; y < H; ++y) for (uint32_t x = 0; x < W; ++x) {
                double e[3]; px(x, y, e); put(dst + size_t(y) * pitch + 2 * x, 64 + 876 * (0.2627 * e[0] + 0.678 * e[1] + 0.0593 * e[2]));
            }
            for (uint32_t y = 0; y < H / 2; ++y) for (uint32_t x = 0; x < W / 2; ++x) {   // chroma of the block's top-left pixel (patches are 2-aligned)
                double e[3]; px(2 * x, 2 * y, e); const double yy = 0.2627 * e[0] + 0.678 * e[1] + 0.0593 * e[2];
                uint8_t* c = dst + size_t(pitch) * H + size_t(y) * pitch + 4 * x;
                put(c, 512 + 896 * (e[2] - yy) / 1.8814); put(c + 2, 512 + 896 * (e[0] - yy) / 1.4746);
            }
        }
    } syn;
    ComPtr<ID3D11Texture2D> synTex, synStaging;   // the harness's own picture (synthetic, or a file frame with the scene on it)
    auto ownTextures = [&](uint32_t w, uint32_t h, DXGI_FORMAT f) {
        D3D11_TEXTURE2D_DESC d{}; d.Width = w; d.Height = h; d.MipLevels = 1; d.ArraySize = 1; d.Format = f; d.SampleDesc = {1, 0};
        d.Usage = D3D11_USAGE_DEFAULT; d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        if (FAILED(device->CreateTexture2D(&d, nullptr, &synTex))) { std::cout << "no NV12 texture on this device\n"; return false; }
        d.Usage = D3D11_USAGE_STAGING; d.BindFlags = 0; d.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE | D3D11_CPU_ACCESS_READ;
        if (FAILED(device->CreateTexture2D(&d, nullptr, &synStaging))) { std::cout << "no NV12 staging texture\n"; return false; }
        return true;
    };
    auto sceneAt = [&](uint32_t w, uint32_t h) {   // the scene at the picture's size: mask.raw, SUBZONE; returns the overlay's pixel count
        hud.W = w; hud.H = h;
        const auto m = hud.mask();
        size_t n = 0; for (uint8_t b : m) n += b;
        if (FILE* fp = _wfopen((outDir / L"mask.raw").wstring().c_str(), L"wb")) { const uint32_t dims[2] = { hud.W, hud.H }; fwrite(dims, 4, 2, fp); fwrite(m.data(), 1, m.size(), fp); fclose(fp); }
        const auto z = veyra::pipeline::overlay::subtitleZoneFor(w, h);
        std::cout << std::format("SUBZONE {}x{}+{}+{}\n", z.w, z.h, z.x, z.y);
        return n;
    };
    uint64_t synIndex = 0;
    AVFormatContext* fmt = nullptr; AVStream* st = nullptr; AVCodecContext* dec = nullptr; AVBufferRef* hwdev = nullptr;
    AVPacket* pkt = nullptr; AVFrame* decoded = nullptr;
    int vs = -1;
    AVPixelFormat sw = AV_PIX_FMT_NV12;
    if (synthetic) {
        unsigned w = 640, h = 360;
        swscanf_s(input.c_str() + 10, L"%ux%u", &w, &h);
        syn.W = std::max(64u, w) & ~1u; syn.H = std::max(64u, h) & ~1u; syn.S = std::max(16u, syn.H / 5);
        syn.vx = std::max(2.0, syn.W / 80.0); syn.vy = std::max(0.5, syn.H / 240.0); syn.cut = cutAt;
        if (!ownTextures(syn.W, syn.H, synHdr ? DXGI_FORMAT_P010 : DXGI_FORMAT_NV12)) return 1;
        if (truth) {
            truth.make(syn.W, syn.H, synHdr); maxFrames = truth.pictures();
        } else if (hudWanted) {
            const size_t n = sceneAt(syn.W, syn.H);
            std::cout << std::format("HUDSCENE {} {}x{} at {} fps (time step 1/{} frame), pan {:.2f},{:.2f} px a frame from frame {:.0f}, overlay pixels {}\n",
                                     hud.name, syn.W, syn.H, 30 * fine, fine, hud.vx, hud.vy, hud.t0, n);
        } else
        std::cout << std::format("synthetic source {}x{} {} 30 fps, square {} px moving {:.1f},{:.1f} px per frame, cut at {}\n", syn.W, syn.H, synHdr ? "P010 PQ BT.2020 (static ramp + patches)" : "NV12", syn.S, syn.vx, syn.vy, cutAt);
    } else {
    if (avformat_open_input(&fmt, utf8(input).c_str(), nullptr, nullptr) < 0 || avformat_find_stream_info(fmt, nullptr) < 0) { std::cout << "cannot open input\n"; return 1; }
    vs = av_find_best_stream(fmt, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    if (vs < 0) { std::cout << "no video stream\n"; return 1; }
    st = fmt->streams[vs];
    const AVCodec* codec = avcodec_find_decoder(st->codecpar->codec_id);
    dec = avcodec_alloc_context3(codec);
    avcodec_parameters_to_context(dec, st->codecpar);
    hwdev = av_hwdevice_ctx_alloc(AV_HWDEVICE_TYPE_D3D11VA);
    auto* hwctx = reinterpret_cast<AVD3D11VADeviceContext*>(reinterpret_cast<AVHWDeviceContext*>(hwdev->data)->hwctx);
    hwctx->device = device.Get(); device->AddRef();   // FFmpeg releases it
    if (av_hwdevice_ctx_init(hwdev) < 0) { std::cout << "D3D11VA device init failed\n"; return 1; }
    dec->hw_device_ctx = av_buffer_ref(hwdev);
    dec->get_format = pickD3D11;
    dec->extra_hw_frames = 4;
    if (!codec || avcodec_open2(dec, codec, nullptr) < 0) { std::cout << "no decoder\n"; return 1; }
    if (const AVPixFmtDescriptor* pd = av_pix_fmt_desc_get(AVPixelFormat(st->codecpar->format)); hudWanted && (!pd || pd->comp[0].depth != 8)) {
        std::cout << "--scene on file input needs 8-bit NV12\n"; return 2;
    }
    if (start > 0) av_seek_frame(fmt, -1, int64_t(start * AV_TIME_BASE), AVSEEK_FLAG_BACKWARD);
    pkt = av_packet_alloc();
    decoded = av_frame_alloc();
    }
    bool eof = false;
    double decodeMs = 0; uint64_t decodedCount = 0;
    auto drawingOf = [&](uint64_t i) { uint64_t at = 0, k = drawn; for (const auto& [a, m] : drawnFrom) if (i >= a) { at = a; k = m; } return at + (i - at) / k * k; };
    auto synRgb = [&](uint64_t i) {   // the synthetic picture of source frame i (the HDR one is static: --synth-hdr)
        std::vector<uint8_t> rgb;
        const double drawnAt = double(drawingOf(i));
        if (synHdr) {}
        else if (hudWanted) hud.rgb(drawnAt / double(fine), rgb);
        else syn.rgb(drawnAt, cutAt && i >= cutAt ? 1 : 0, rgb);
        if (redraw && !rgb.empty()) syn.redrawn(i / redraw, rgb);
        return rgb;
    };
    std::vector<std::vector<uint8_t>> pictures;   // --prepared
    if (synthetic && prepared && !truth) for (uint64_t i = 0; i < maxFrames; ++i) pictures.push_back(drawingOf(i) != i ? pictures.back() : synRgb(i));
    uint64_t sinceStart = 0;   // file frames decoded from --start on (--keep)
    auto sceneOnFrame = [&]() {   // --scene on a file: the decoded frame (its whole coded texture) -> staging, the overlay on, -> synTex
        if (decoded->format != AV_PIX_FMT_D3D11) return false;
        auto* src = reinterpret_cast<ID3D11Texture2D*>(decoded->data[0]);
        D3D11_TEXTURE2D_DESC d{}; src->GetDesc(&d);
        if (!synTex) {
            if (!ownTextures(d.Width, d.Height, d.Format)) return false;
            std::cout << std::format("HUDSCENE {} {}x{} on the file's frames, still, keep 1 of {}, overlay pixels {}\n", hud.name,
                                     decoded->width, decoded->height, keep, sceneAt(uint32_t(decoded->width), uint32_t(decoded->height)));
        }
        imm->CopySubresourceRegion(synStaging.Get(), 0, 0, 0, 0, src, UINT(reinterpret_cast<intptr_t>(decoded->data[1])), nullptr);
        D3D11_MAPPED_SUBRESOURCE m{};
        if (FAILED(imm->Map(synStaging.Get(), 0, D3D11_MAP_READ_WRITE, 0, &m))) return false;
        uint8_t* y = static_cast<uint8_t*>(m.pData);
        hud.nv12Over(y, y + size_t(m.RowPitch) * d.Height, m.RowPitch, 0);
        imm->Unmap(synStaging.Get(), 0);
        imm->CopyResource(synTex.Get(), synStaging.Get());
        return true;
    };
    auto decodeNext = [&]() -> bool {   // leaves a D3D11 frame in `decoded` (synthetic: makes the next frame)
        if (synthetic) {
            std::vector<uint8_t> rgb = synIndex < pictures.size() ? std::move(pictures[synIndex]) : truth ? std::vector<uint8_t>() : synRgb(synIndex);
            if (flashAt && synIndex >= flashAt && synIndex - flashAt < flashLen) for (uint8_t& c : rgb) c = uint8_t(std::min(255, c + 60));
            D3D11_MAPPED_SUBRESOURCE m{};
            if (FAILED(imm->Map(synStaging.Get(), 0, D3D11_MAP_WRITE, 0, &m))) return false;
            if (truth) truth.picture(synIndex, static_cast<uint8_t*>(m.pData), m.RowPitch); else if (synHdr) syn.p010(static_cast<uint8_t*>(m.pData), m.RowPitch); else syn.nv12(rgb, static_cast<uint8_t*>(m.pData), m.RowPitch);
            imm->Unmap(synStaging.Get(), 0);
            spanLook.hostCopy([&] { imm->CopyResource(synTex.Get(), synStaging.Get()); });
            ++decodedCount;
            return true;
        }
        const auto t = Clock::now();
        for (;;) {
            const int r = avcodec_receive_frame(dec, decoded);
            if (r == 0) {
                if (start > 0 && decoded->best_effort_timestamp != AV_NOPTS_VALUE &&
                    decoded->best_effort_timestamp * av_q2d(st->time_base) < start - 0.001) { av_frame_unref(decoded); continue; }
                if (sinceStart++ % keep) { av_frame_unref(decoded); continue; }   // --keep N
                decodeMs += msBetween(t, Clock::now()); ++decodedCount;
                return !hudWanted || sceneOnFrame();
            }
            if (r != AVERROR(EAGAIN) || eof) return false;
            for (;;) {
                if (av_read_frame(fmt, pkt) < 0) { eof = true; avcodec_send_packet(dec, nullptr); break; }
                const bool mine = pkt->stream_index == vs;
                if (mine) avcodec_send_packet(dec, pkt);
                av_packet_unref(pkt);
                if (mine) break;
            }
        }
    };
    if (!decodeNext()) { std::cout << "no first frame\n"; return 1; }
    PushCoreStreamInfo si{};
    si.structSize = sizeof(si);
    if (synthetic) {
        si.width = syn.W; si.height = syn.H; si.format = PUSHCORE_INPUT_NV12; si.fpsNum = 30 * fine; si.fpsDen = 1;
        si.range = AVCOL_RANGE_MPEG; si.matrix = AVCOL_SPC_BT709; si.primaries = AVCOL_PRI_BT709; si.transfer = AVCOL_TRC_BT709;
        if (synHdr) { si.format = PUSHCORE_INPUT_P010; si.matrix = AVCOL_SPC_BT2020_NCL; si.primaries = AVCOL_PRI_BT2020; si.transfer = AVCOL_TRC_SMPTE2084;
                      si.masteringPeakNits = synMeta[0]; si.maxCllNits = synMeta[1]; si.maxFallNits = synMeta[2]; }
    } else {
    if (decoded->format != AV_PIX_FMT_D3D11) { std::cout << "decoder did not produce D3D11 frames\n"; return 1; }
    sw = AVPixelFormat(reinterpret_cast<AVHWFramesContext*>(decoded->hw_frames_ctx->data)->sw_format);
    {
        D3D11_TEXTURE2D_DESC d{}; reinterpret_cast<ID3D11Texture2D*>(decoded->data[0])->GetDesc(&d);
        std::cout << std::format("decoder: D3D11VA {}x{} texture array {}x{}x{} format {} sw {}\n", decoded->width, decoded->height, d.Width, d.Height,
                                 d.ArraySize, int(d.Format), av_get_pix_fmt_name(sw));
    }
    si.width = uint32_t(decoded->width); si.height = uint32_t(decoded->height);
    si.format = sw == AV_PIX_FMT_P010 ? PUSHCORE_INPUT_P010 : PUSHCORE_INPUT_NV12;
    si.fpsNum = st->avg_frame_rate.num; si.fpsDen = (st->avg_frame_rate.den ? st->avg_frame_rate.den : 1) * int(keep);
    si.range = decoded->color_range; si.matrix = decoded->colorspace; si.primaries = decoded->color_primaries; si.transfer = decoded->color_trc;
    }
    si.displayHdr = hdrDisplay ? 1 : 0;

    const std::wstring logFile = (outDir / L"pushcore.log").wstring();
    PushCoreConfig cfg{};
    cfg.structSize = sizeof(cfg); cfg.callerNow = PUSHCORE_NOW;
    cfg.pushfpsDir = root.c_str();
    if (shaderDir.empty()) {
        const auto own = exe.parent_path().parent_path() / L"shaders";
        std::error_code ec;
        if (std::filesystem::exists(own / L"PushMpcHudCount.dxil", ec)) shaderDir = own.wstring();
    }
    if (!shaderDir.empty()) cfg.shaderDir = shaderDir.c_str();
    std::cout << "shaders " << (shaderDir.empty() ? utf8(root) + "\\shaders" : utf8(shaderDir)) << "\n";
    cfg.dataDir = haveData ? data.c_str() : nullptr;
    if (!runtimeOpt.empty()) cfg.runtimeDir = runtimeOpt.c_str();
    cfg.logFile = logFile.c_str();
    if (player) stand.into(cfg, table);
    cfg.sr = sr; cfg.fg = fgOpt; cfg.multiplier = mult; cfg.vfgQuality = -1;
    cfg.flags = copy ? PUSHCORE_FLAG_EGRESS_COPY : 0;
    if (useSettings) {
        if (mult >= 1) ps.multiplier = uint32_t(mult);
        if (pinned) pm::wire::Fill(ps, pins.v);   // the hosts' one fill: every pin sent (bit + slice), Auto rows nothing
        cfg.settings = &ps; cfg.dataDir = haveData ? data.c_str() : L""; cfg.sr = cfg.fg = cfg.multiplier = -1;
        std::cout << std::format("settings: backend {} x{} quality/tier {} SR {} (method {}, level {}) cut guard {} subtitle hold {} hud lock {} impl pick {:#x} hold flags {:#x}\n", ps.fgBackend,
                                 ps.multiplier, ps.vfgQuality, ps.sr, ps.srMethod, ps.srQuality, ps.cutGuard, ps.subtitleHold, ps.hudLock, ps.implPick, ps.holdFlags);
        if (ps.nr)
            std::cout << std::format("settings: NR on tone {} structure {}{}\n", ps.nrTone, ps.nrStructure, (ps.extMask & PUSHCORE_EXT_NR_DIALS)
                ? std::format(" dials intensity {} skin {} style {} mask {} residual {} temporal {} size {} model {}", ps.nrIntensity, ps.nrSkin, ps.nrStyle,
                              ps.nrAutoMask, ps.nrResidualTotal, ps.nrTemporal, ps.nrSize, ps.nrModel) : std::string());
    }
    if (!live.empty() && !useSettings) {
        std::cout << "--nr-dials-at / --hdrcurve-at / --multiplier-at need the settings route (--nr / --nr-dials / --backend / --hdrcurve)\n";
        return 1;
    }
    char err[1024]{};
    const auto openStart = Clock::now();
    const auto swapNext = api->swapOpen;
    // P294 --two-graph: the playing (donor) graph opens first, like the filter's old graph; the main graph then opens with the
    // swap flag and the upscaler share flag set (as the filter does around a swap open)
    const auto shareNext = api->shareVideoSr; const auto releaseSr = api->releaseVideoSr; const auto upgradeSr = api->upgradeVideoSr;
    PushCore* donor = nullptr;
    PushCore* quick = nullptr;
    std::thread quickClose;
    // P312 mode 5 (the P298 freeze): a quick graph (NIS + VFG, PUSHCORE_FLAG_QUICK_GRAPH | NO_WARM_CACHE, as the filter opens
    // it) plays a few frames and is parked; the donor plays with RTX VSR (--srq 19 equivalent); the main graph opens with the
    // anime upscaler (--anime); at the handover the donor is released (kept open) and the parked quick graph closes on
    // another thread while the main graph keeps being fed
    // C5c modes 6 / 7 (the route's handover; --held 1): the same quick graph hands its route gate over, 6 to the main graph
    // (pushcore_routeHandover), 7 as a blob across a reopen (it stays first: routeHandover(quick, nullptr); closed before the
    // main graph opens; pushcore_routeAdopt); each gate compared as its pushcore_routeState blob, a new file (routeReset) at the end
    const auto routeHandover = api->routeHandover; const auto routeState = api->routeState; const auto routeAdopt = api->routeAdopt; const auto routeReset = api->routeReset;
    auto gateOf = [&](PushCore* c) { std::vector<uint8_t> b(PUSHCORE_ROUTE_STATE_MAX); uint32_t n = 0;
        if (routeState(c, b.data(), uint32_t(b.size()), &n) != PUSHCORE_OK) n = 0; b.resize(n); return b; };
    std::vector<uint8_t> quickGate, emptyGate; bool routeOk = true;
    PushCoreSettings psQuick = ps, psDonor = ps;
    if (twoGraphMode >= 5) {
        if (!useSettings) { std::cout << "two-graph mode 5-7 needs the settings route (--anime N, --held 1)\n"; return 1; }
        if (twoGraphMode > 5 && !(routeHandover && routeState && routeAdopt && routeReset)) { std::cout << "two-graph mode 6/7: route exports missing\n"; return 1; }
        if (twoGraphMode == 5) {
            wdStart(outDir, api->debugPhase);
            psQuick.sr = 1; psQuick.srMethod = PUSHCORE_SR_METHOD_NIS; psQuick.animeSrModel = 0;
            psDonor.sr = 1; psDonor.srMethod = PUSHCORE_SR_METHOD_RTX; psDonor.srQuality = 19; psDonor.animeSrModel = 0;
        }
        PushCoreConfig qc = cfg; qc.settings = &psQuick; qc.flags |= PUSHCORE_FLAG_QUICK_GRAPH | PUSHCORE_FLAG_NO_WARM_CACHE;
        quick = api->open(&qc, &si, device.Get(), err, sizeof(err));
        if (!quick) { std::cout << "two-graph mode " << twoGraphMode << ": QUICK OPEN FAILED: " << err << "\n"; return 1; }
        PushCoreOutputInfo qo = pmSized<PushCoreOutputInfo>(); api->outputInfo(quick, &qo);
        std::cout << "two-graph mode " << twoGraphMode << ": quick graph open: " << qo.description << std::endl;
        uint32_t fed = 0, outs = 0; PushCoreFrame qf[32];
        for (int spin = 0; spin < 2000 && (fed < 8 || outs < 8u * qo.multiplier - (qo.multiplier - 1)); ++spin) {
            if (fed < 8 && api->canSubmit(quick) && api->submit(quick, synTex.Get(), 0, int64_t(fed) * 333333 + 10000000, fed == 0 ? PUSHCORE_SUBMIT_DISCONTINUITY : 0, nullptr) == PUSHCORE_OK) ++fed;
            uint32_t n = 0;
            if (api->poll(quick, qf, sizeof qf[0], 32, &n, 5) != PUSHCORE_OK) break;
            for (uint32_t i = 0; i < n; ++i) { imm4->Wait(qf[i].readyFence, qf[i].readyValue); api->presented(quick, qf[i].lease, imm.Get()); ++outs; }
            imm->Flush();
        }
        std::cout << "two-graph mode " << twoGraphMode << ": quick graph played " << fed << " sources, " << outs << " outputs; parked" << std::endl;
        if (twoGraphMode == 5) cfg.settings = &psDonor;
        if (twoGraphMode == 7) { routeHandover(quick, nullptr); quickGate = gateOf(quick); api->close(quick); quick = nullptr; }   // the reopen: one instance at a time
    }
    if (twoGraphAt) {
        if (!shareNext || !releaseSr || !upgradeSr) { std::cout << "two-graph: share/release/upgrade exports missing\n"; return 1; }
        donor = api->open(&cfg, &si, device.Get(), err, sizeof(err));
        if (twoGraphMode == 5) cfg.settings = &ps;
        if (!donor) { std::cout << "two-graph: DONOR OPEN FAILED: " << err << "\n"; return 1; }
        std::cout << "two-graph: donor graph open; main graph opens with the swap + share flags" << std::endl;
        if (twoGraphMode == 1) std::cout << "two-graph: donor released before the main graph opens: release " << releaseSr(donor) << std::endl;
        shareNext(1);
    }
    if (swapOpen) { std::cout << (swapNext ? "swap-open: swapOpen(1) around the open\n" : "swap-open: the core has none\n"); if (swapNext) swapNext(1); }
    int warmRc = 0;   // --warm-reopen: the fast start as the filter calls it at the input connection
    if (warmWaitMs >= 0) {
        warmRc = api->prewarm ? api->prewarm(&cfg, cfg.settings, bestLuid) : -99;
        std::cout << "WARM prewarm rc " << warmRc << " wait " << warmWaitMs << " ms" << std::endl;
        Sleep(DWORD(warmWaitMs));   // a wait that covers the prewarm's NGX Init lets the prewarm, not the open, build the core
    }
    const auto measured = [&](auto&& open) {   // the video memory line of every graph of the run (change_over.h)
        return pm::GraphsMemory().Opened(*api, pm::VideoMemoryReader(device.Get()), open, [](const std::string& line) { std::cout << line << std::endl; });
    };
    PushCore* core = measured([&] { return api->open(&cfg, &si, device.Get(), err, sizeof(err)); });
    if (swapOpen && swapNext) swapNext(0);
    if (twoGraphAt) shareNext(0);
    const double openMs = msBetween(openStart, Clock::now());
    if (!core) { std::cout << "OPEN FAILED: " << err << "\n"; return 1; }
    if (twoGraphMode > 5) {
        emptyGate = gateOf(core);
        if (twoGraphMode == 6) { quickGate = gateOf(quick); routeOk = routeHandover(quick, core) == PUSHCORE_OK; api->close(quick); quick = nullptr; }
        else routeOk = routeAdopt(core, quickGate.data(), uint32_t(quickGate.size())) == PUSHCORE_OK;
        routeOk = routeOk && gateOf(core) == quickGate && quickGate.size() > emptyGate.size();   // a quick gate no larger than an empty one: blind
        std::cout << std::format("ROUTE {}: quick gate {} bytes, empty {} bytes, {}\n", twoGraphMode == 6 ? "handover" : "adopt", quickGate.size(), emptyGate.size(), routeOk ? "carried" : "NOT CARRIED");
    }
    PushCoreOutputInfo oi = pmSized<PushCoreOutputInfo>();
    api->outputInfo(core, &oi);
    std::cout << "pushcore: " << oi.description << std::format("\nopen {:.0f} ms, egress {}, output format {}\n", openMs,
                                                                 oi.egressMode == PUSHCORE_EGRESS_DIRECT ? "direct" : "copy", oi.dxgiFormat);
    const auto outputMeta = [&](const char* when) {   // at open and after the run (a failed curve pass re-resolves it)
        PushCoreOutputInfo i = pmSized<PushCoreOutputInfo>();
        if (api->outputInfo(core, &i) == PUSHCORE_OK && i.hdrOutput) std::cout << std::format("OUTPUT META{}: rewritten={} peak={} min={} cll={} fall={} gen={} mult={}\n", when,
            i.hdrMetaRewritten, i.hdr10Metadata.maxMasteringLuminance, i.hdr10Metadata.minMasteringLuminance, i.hdr10Metadata.maxContentLightLevel, i.hdr10Metadata.maxFrameAverageLightLevel, i.generation, i.multiplier);
    };
    outputMeta("");
    const uint32_t m = oi.multiplier;

    // "Backbuffer": what MPC-VR's presenter would draw into.
    D3D11_TEXTURE2D_DESC bd{};
    bd.Width = oi.width; bd.Height = oi.height; bd.MipLevels = 1; bd.ArraySize = 1; bd.Format = DXGI_FORMAT(oi.dxgiFormat);
    bd.SampleDesc = {1, 0}; bd.Usage = D3D11_USAGE_DEFAULT; bd.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    ComPtr<ID3D11Texture2D> backbuffer, staging;
    device->CreateTexture2D(&bd, nullptr, &backbuffer);
    bd.Usage = D3D11_USAGE_STAGING; bd.BindFlags = 0; bd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    device->CreateTexture2D(&bd, nullptr, &staging);

    // --- run ---
    stand.pictures();
    std::deque<PushCoreFrame> queue;
    pm::ChangeOver over; PushCore* retired = nullptr;   // --step-mode 4
    std::vector<int64_t> sourcePts;
    std::vector<uint32_t> perSource, perSourceM;   // outputs per source, and the multiplier each source was submitted under (a live change moves it)
    uint32_t mNow = m;
    uint64_t submitted = 0, presentedCount = 0, real = 0, generated = 0, orderErrors = 0, ptsErrors = 0, sizeErrors = 0, busy = 0;
    uint64_t late = 0, pngs = 0, pngFail = 0;
    int64_t lastPts = INT64_MIN, lastRealPts = INT64_MIN, prevOutPts = INT64_MIN;
    std::vector<int64_t> steps;   // --held: output pts steps
    const bool heldOn = useSettings && ps.heldFrames != 0;
    bool haveFrame = true, failed = false;
    std::vector<double> lateness;
    Clock::time_point clockStart{}; int64_t clockOrigin = 0; bool clockRunning = false;
    const double leadMs = 60;    // paced: first paced output is due this long after the clock starts
    const uint64_t pacedFrom = 4; // paced: sources before this (graph and VFG warm-up) are shown at once, then the clock starts
    HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    const double outIntervalMs = si.fpsNum > 0 ? 1000.0 * si.fpsDen / si.fpsNum / m : 10;
    FILE* gray = nullptr;
    if (grayWidth >= 16 && grayWidth <= oi.width) {
        gray = _wfopen((outDir / L"gray.raw").wstring().c_str(), L"wb");
        if (gray) { const uint32_t dims[2] = { grayWidth, std::max<uint32_t>(1, uint32_t(uint64_t(oi.height) * grayWidth / oi.width)) }; fwrite(dims, 4, 2, gray); }
    }
    std::ofstream csv(outDir / L"outputs.csv");
    csv << "output,source,kind,subframe,pts100ns,presentMs,latenessMs\n";
    uint32_t subtitleMax = 0; uint64_t subtitleSamples = 0;   // Subtitle Hold pixels seen in the stats during the run
    uint32_t hudMax = 0, hudLastComposing = 0; uint64_t hudComposingPolls = 0, hudPolls = 0;   // Live HUD Lock in the stats during the run
    FILE* dump = nullptr; uint64_t dumped = 0;
    if (dumpFrom >= 0) {
        if (oi.dxgiFormat != 28 && oi.dxgiFormat != 24) std::cout << "--dump: the output is not RGBA8 or R10G10B10A2 (format " << oi.dxgiFormat << "): nothing dumped\n";
        else if ((dump = _wfopen((outDir / L"dump.raw").wstring().c_str(), L"wb")) != nullptr) { const uint32_t dims[2] = { oi.width, oi.height }; fwrite(dims, 4, 2, dump); }
    }
    const auto runStart = Clock::now();
    Clock::time_point steadyStart{}; uint64_t steadyBase = 0; bool steady = false;
    const uint64_t lastSave = save.empty() ? 0 : *save.rbegin();
    const uint64_t steadyFrom = std::max<uint64_t>(warmup, lastSave + 4);
    double submitMs = 0, submitMax = 0; uint64_t submitMaxAt = 0;

    // G10 --check: the square's position in each generated frame against the interpolation of its two real neighbours'
    // positions (measured in the real outputs), and on the cut pair the hold (each generated frame = one of the pair's real
    // frames, not a blend across the cut)
    const uint64_t edgeAt = cutAt ? cutAt : flashAt;
    struct CheckState {
        std::map<uint64_t, std::vector<uint8_t>> real;              // source index -> real output
        std::vector<std::pair<PushCoreFrame, std::vector<uint8_t>>> pendingGen;
        std::vector<double> posErr; uint64_t gens = 0, holdsOk = 0, holdsBad = 0, noSquare = 0, repairOk = 0, repairBad = 0;
    } chk;
    auto centroid = [&](const std::vector<uint8_t>& img, double& cx, double& cy) {
        double sx = 0, sy = 0, n = 0;
        for (uint32_t y = 0; y < oi.height; ++y) for (uint32_t x = 0; x < oi.width; ++x) {
            const uint8_t* p = &img[(size_t(y) * oi.width + x) * 4];
            if (p[0] >= 170 && p[0] > p[1] + 90 && p[0] > p[2] + 90) { sx += x; sy += y; n += 1; }
        }
        if (n < 16) return false;
        cx = sx / n; cy = sy / n; return true;
    };
    auto psnr8 = [&](const std::vector<uint8_t>& a, const std::vector<uint8_t>& b) {
        double se = 0; size_t n = 0;
        for (size_t i = 0; i < a.size(); i += 4) for (int k = 0; k < 3; ++k) { const double d = double(a[i + k]) - b[i + k]; se += d * d; ++n; }
        const double mse = se / double(n ? n : 1);
        return mse < 1e-9 ? 99.0 : 10.0 * std::log10(255.0 * 255.0 / mse);
    };
    auto checkOutput = [&](const PushCoreFrame& f, std::vector<uint8_t> img) {
        if (f.kind != PUSHCORE_FRAME_REAL) { chk.pendingGen.push_back({f, std::move(img)}); return; }
        const uint64_t k = f.sourceIndex;
        auto prev = chk.real.find(k - 1);
        for (auto& [g, gi] : chk.pendingGen) {
            if (g.sourceIndex != k || prev == chk.real.end()) continue;
            ++chk.gens;
            if (cutAt && k == cutAt) {   // the cut pair: held (A or B), never a blend of the two shots
                const double pa = psnr8(gi, prev->second), pb = psnr8(gi, img);
                if (std::max(pa, pb) >= 35.0) ++chk.holdsOk; else { ++chk.holdsBad; std::cout << std::format("CHECK cut pair {} subframe {}: PSNR vs A {:.1f} dB, vs B {:.1f} dB (not held)\n", k, g.subframe, pa, pb); }
                continue;
            }
            if (cutAt && k > cutAt && k <= cutAt + 1) continue;   // the first pair after the cut: history restarts
            double ax, ay, bx, by, gx, gy;
            if (!centroid(prev->second, ax, ay) || !centroid(img, bx, by) || !centroid(gi, gx, gy)) { ++chk.noSquare; continue; }
            const double ph = double(g.pts100ns - sourcePts[k - 1]) / double(sourcePts[k] - sourcePts[k - 1]);   // its time in the pair: any (live) multiplier
            chk.posErr.push_back(std::hypot(gx - (ax + (bx - ax) * ph), gy - (ay + (by - ay) * ph)));
            if (chk.posErr.back() > 4.0 * std::max(1.0, double(oi.width) / double(si.width))) std::cout << std::format("CHECK source {} subframe {}: square {:.2f} px off\n", k, g.subframe, chk.posErr.back());
        }
        chk.pendingGen.clear();
        if (const auto a = chk.real.find(edgeAt - drawn); drawn > 1 && edgeAt && k < edgeAt && a != chk.real.end()) {   // --drawn: a held frame right before the cut or flash
            const double p = psnr8(img, a->second);
            ++(p >= 45.0 ? chk.repairOk : chk.repairBad);
            std::cout << std::format("REPAIR held frame {} before the {} at {}: PSNR to the picture it holds {:.1f} dB{}\n", k, cutAt ? "cut" : "flash", edgeAt, p, p >= 45.0 ? "" : " (a mix of two shots)");
        }
        chk.real[k] = std::move(img);
        if (chk.real.size() > 4) chk.real.erase(chk.real.begin());
    };

    auto present = [&](const PushCoreFrame& f) -> bool {
        wdTick();
        if (f.width != oi.width || f.height != oi.height || !f.texture) ++sizeErrors;
        imm4->Wait(f.readyFence, f.readyValue);           // GPU-side wait for the graph's output
        spanLook.hostCopy([&] { imm->CopyResource(backbuffer.Get(), f.texture); });   // the presenter's one pass
        if (f.kind == PUSHCORE_FRAME_REAL) shown = f.sourceIndex;
        const bool snap = save.count(f.sourceIndex) != 0;
        if (grayWidth && gray) {   // motion analysis: the output's luma, box-downscaled
            imm->CopyResource(staging.Get(), backbuffer.Get());
            D3D11_MAPPED_SUBRESOURCE map{};
            if (SUCCEEDED(imm->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &map))) {
                const uint32_t gw = grayWidth, gh = std::max<uint32_t>(1, uint32_t(uint64_t(oi.height) * gw / oi.width)), bx = oi.width / gw, by = oi.height / gh;
                std::vector<uint8_t> row(gw);
                const bool r10 = oi.dxgiFormat == 24;
                for (uint32_t y = 0; y < gh; ++y) {
                    for (uint32_t x = 0; x < gw; ++x) {
                        uint64_t acc = 0;
                        for (uint32_t yy = 0; yy < by; ++yy) {
                            const uint8_t* p = static_cast<const uint8_t*>(map.pData) + size_t(y * by + yy) * map.RowPitch + size_t(x * bx) * 4;
                            for (uint32_t xx = 0; xx < bx; ++xx, p += 4) {
                                if (r10) { const uint32_t v = *reinterpret_cast<const uint32_t*>(p); acc += (((v & 1023) + 2 * ((v >> 10) & 1023) + ((v >> 20) & 1023)) >> 2) >> 2; }
                                else acc += (uint32_t(p[0]) + 2u * p[1] + p[2]) >> 2;
                            }
                        }
                        row[x] = uint8_t(acc / (uint64_t(bx) * by));
                    }
                    fwrite(row.data(), 1, gw, gray);
                }
                imm->Unmap(staging.Get(), 0);
            }
        }
        PushCore* const from = over.Source(core);
        if (api->presented(from, f.lease, imm.Get()) != PUSHCORE_OK) { std::cout << "presented failed: " << api->lastError(from) << "\n"; return false; }
        if (snap) {   // picture check only: CPU readback of the backbuffer copy
            imm->CopyResource(staging.Get(), backbuffer.Get());
            D3D11_MAPPED_SUBRESOURCE map{};
            if (SUCCEEDED(imm->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &map))) {
                const auto name = std::format(L"frame{:05}-{}-{}.png", f.sourceIndex, f.subframe ? f.subframe - 1 : (f.sourceIndex ? m - 1 : 0),
                                              f.kind == PUSHCORE_FRAME_REAL ? L"real" : L"generated");
                if (oi.dxgiFormat == 24) {   // R10G10B10A2 (HDR10): the raw 10-bit words, for precision checks
                    std::wstring raw = (outDir / name).wstring(); raw.replace(raw.size() - 3, 3, L"r10");
                    if (FILE* fp = _wfopen(raw.c_str(), L"wb")) {
                        const uint32_t dims[2] = { oi.width, oi.height }; fwrite(dims, 4, 2, fp);
                        for (uint32_t y = 0; y < oi.height; ++y) fwrite(static_cast<const uint8_t*>(map.pData) + size_t(y) * map.RowPitch, 4, oi.width, fp);
                        fclose(fp); ++pngs;
                    } else ++pngFail;
                } else if (savePng((outDir / name).wstring(), static_cast<const uint8_t*>(map.pData), oi.width, oi.height, map.RowPitch)) ++pngs; else ++pngFail;
                imm->Unmap(staging.Get(), 0);
            } else ++pngFail;
        }
        if (dump && int64_t(f.sourceIndex) >= dumpFrom) {   // HUD Lock fidelity: the output as the presenter got it
            imm->CopyResource(staging.Get(), backbuffer.Get());
            D3D11_MAPPED_SUBRESOURCE map{};
            if (SUCCEEDED(imm->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &map))) {
                const uint32_t head[3] = { uint32_t(f.sourceIndex), f.subframe, f.kind == PUSHCORE_FRAME_REAL ? 0u : 1u };
                fwrite(head, 4, 3, dump);
                for (uint32_t y = 0; y < oi.height; ++y) fwrite(static_cast<const uint8_t*>(map.pData) + size_t(y) * map.RowPitch, 4, oi.width, dump);
                imm->Unmap(staging.Get(), 0);
                ++dumped;
            }
        }
        if (truth) {
            imm->CopyResource(staging.Get(), backbuffer.Get());
            D3D11_MAPPED_SUBRESOURCE map{};
            if (truth.reads(oi.width, oi.height, oi.dxgiFormat) && SUCCEEDED(imm->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &map))) { truth.shown(f.sourceIndex, map.pData, map.RowPitch); imm->Unmap(staging.Get(), 0); }
        }
        if (checkMotion && oi.dxgiFormat == 28) {   // G10 synthetic check: every output read back (RGBA8)
            imm->CopyResource(staging.Get(), backbuffer.Get());
            D3D11_MAPPED_SUBRESOURCE map{};
            if (SUCCEEDED(imm->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &map))) {
                std::vector<uint8_t> img(size_t(oi.width) * oi.height * 4);
                for (uint32_t y = 0; y < oi.height; ++y) memcpy(&img[size_t(y) * oi.width * 4], static_cast<const uint8_t*>(map.pData) + size_t(y) * map.RowPitch, size_t(oi.width) * 4);
                imm->Unmap(staging.Get(), 0);
                checkOutput(f, std::move(img));
            }
        }
        imm->Flush();
        const auto now = Clock::now();
        double lateMs = 0;
        if (paced && clockRunning) { lateMs = msBetween(clockStart, now) - (leadMs + double(f.pts100ns - clockOrigin) / 1e4); lateness.push_back(lateMs); if (lateMs > outIntervalMs / 2) ++late; }
        // checks
        if (f.pts100ns <= lastPts) ++orderErrors;
        lastPts = f.pts100ns;
        if (heldOn && f.sourceIndex < sourcePts.size()) {
            // re-timing: a real output at its source time; a generated one between the real output before it and its
            // batch's real frame (the pair may span held frames)
            const int64_t b = sourcePts[f.sourceIndex];
            if (f.kind == PUSHCORE_FRAME_REAL) { if (f.pts100ns != b) ++ptsErrors; lastRealPts = b; }
            else if (lastRealPts == INT64_MIN || f.pts100ns <= lastRealPts || f.pts100ns >= b) ++ptsErrors;
            ++perSource[f.sourceIndex];
            if (prevOutPts != INT64_MIN) steps.push_back(f.pts100ns - prevOutPts);
            prevOutPts = f.pts100ns;
        } else if (f.sourceIndex < sourcePts.size()) {
            const int64_t b = sourcePts[f.sourceIndex];
            if (f.kind == PUSHCORE_FRAME_REAL) { if (f.pts100ns != b) ++ptsErrors; }
            else if (f.sourceIndex == 0) ++ptsErrors;
            else {
                const int64_t a = sourcePts[f.sourceIndex - 1], d = b - a;
                const int64_t k = perSourceM[f.sourceIndex], expect = a + (d / k) * f.subframe + ((d % k) * f.subframe + k / 2) / k;   // FrameBatch::interpolate
                if (f.pts100ns != expect) ++ptsErrors;
            }
            ++perSource[f.sourceIndex];
        } else ++ptsErrors;
        (f.kind == PUSHCORE_FRAME_REAL ? real : generated)++;
        csv << std::format("{},{},{},{},{},{:.3f},{:.3f}\n", presentedCount, f.sourceIndex, f.kind == PUSHCORE_FRAME_REAL ? "real" : "generated",
                           f.subframe, f.pts100ns, msBetween(runStart, now), lateMs);
        ++presentedCount;
        if (!steady && f.sourceIndex >= steadyFrom) { steady = true; steadyStart = now; steadyBase = presentedCount; }
        return true;
    };

    PushCoreFrame got[32];
    // P423 TEST ONLY (--step-at/--step-mode): a seek, a rebuild (drain + reload), a drain before the close or a change over in the run
    uint64_t srcBase = 0, flushAt = 0; bool nextDisc = false, stepDone = false;
    const auto drainFn = api->drain;
    // what comes out now, from the graph whose turn it is: after a change over the old one up to its last picture, then the new one without
    // the picture both were given. One picture at a time while the old one plays, so nothing of it waits when it goes
    auto take = [&](uint32_t most, uint32_t waitMs, uint32_t& n) -> bool {
        PushCore* const from = over.Source(core);
        (void)over.Drain(*api);
        if (api->poll(from, got, sizeof got[0], over.Old() ? 1 : most, &n, waitMs) != PUSHCORE_OK) return false;
        if (from != core) return true;
        uint32_t kept = 0;
        for (uint32_t i = 0; i < n; ++i) {
            if (over.Drops(core, from, got[i].pts100ns)) { api->presented(core, got[i].lease, nullptr); continue; }
            got[i].sourceIndex += srcBase; got[kept++] = got[i];
        }
        n = kept;
        return true;
    };
    auto shownLast = [&](const PushCoreFrame& f) {
        if (over.Last(over.Source(core), f)) over.Retire(*api, core, [&](PushCore* old) { retired = old; }, [](const std::string& line) { std::cout << "STEP change over: " << line << "\n"; });
    };
    auto pumpOut = [&](uint32_t most = 32) -> bool {
        uint32_t n = 0; if (!take(most, 2, n)) return false;
        for (uint32_t i = 0; i < n; ++i) { if (!present(got[i])) return false; shownLast(got[i]); }
        return true;
    };
    auto pending = [&] { PushCoreStats s = pmSized<PushCoreStats>(); api->stats(core, &s); return s.pendingFrames; };
    auto step = [&]() -> bool {
        const auto t0 = Clock::now();
        if (stepMode == 1) {   // seek: out until only the held frame (if any) is inside, or up to --step-out's frame, then flush
            if (stepOut != UINT64_MAX) { while (shown < stepOut) if (!pumpOut(1)) return false; }
            else while (pending() > 1 && msBetween(t0, Clock::now()) < 200) if (!pumpOut()) return false;
            const uint64_t left = pending();
            if (api->flush(core) != PUSHCORE_OK) return false;
            flushAt = submitted; nextDisc = true;
            std::cout << std::format("STEP seek after source {}: {} frame(s) inside at the flush, {} shown ({:.0f} ms)\n", submitted, left, shown, msBetween(t0, Clock::now()));
            return true;
        }
        if (stepMode == 4) {   // the new graph opens while the running one hands out what it has; it takes over at the next source picture
            auto b = std::make_shared<pm::Beside>();
            over.Expect(pm::ChangeOver::Kind::Change, b);
            pm::OpenBeside(b, [](std::function<void()> f) { std::thread(std::move(f)).detach(); }, api, true,
                [&](pm::Beside&, std::string& why) { char e[1024] = {}; PushCoreConfig c = cfg; c.flags |= PUSHCORE_FLAG_WARMUP_GPU_ONLY; PushCore* const g = measured([&] { return api->open(&c, &si, device.Get(), e, sizeof(e)); }); why = e; return g; },
                [&](PushCore* g) { api->close(g); }, [](const pm::BesideEnd&) {});
            while (over.Opening()) if (!pumpOut()) return false;
            return true;
        }
        if (!drainFn) { std::cout << "STEP: no pushcore_drain\n"; return false; }
        int r = PUSHCORE_BUSY;
        while (msBetween(t0, Clock::now()) < 3000) {
            r = drainFn(core, 1); if (r == PUSHCORE_ERROR) return false;
            if (!pumpOut()) return false;
            if (r == PUSHCORE_OK && pending() == 0) break;
        }
        std::cout << std::format("STEP drain after source {}: {} ({} inside, {:.0f} ms)\n", submitted, r == PUSHCORE_OK ? "done" : "NOT DONE", pending(), msBetween(t0, Clock::now()));
        if (stepMode == 2) {
            const int rr = api->reload(core);
            srcBase = submitted; nextDisc = true;
            std::cout << std::format("STEP reload: {}\n", rr);
            return rr == PUSHCORE_OK;
        }
        return true;   // 3: the close follows at the end of the run
    };
    while (!failed) {
        // ingest: one decoded frame at a time, as soon as the graph has a free slot
        if (haveFrame && submitted < maxFrames && api->canSubmit(core)) {
            if (discAt && submitted == discAt && !stepDone) nextDisc = true;   // P675g TEST ONLY (--disc-at): stays set over BUSY resubmits until OK
            const uint32_t disc = flagged && (submitted == 0 || nextDisc) ? PUSHCORE_SUBMIT_DISCONTINUITY : 0;
            const int64_t pts = synthetic ? (fine > 1 ? int64_t(synIndex) * 10000000 / (30 * int64_t(fine)) : int64_t(synIndex) * 333333) + 10000000 : av_rescale_q(decoded->best_effort_timestamp, st->time_base, AVRational{1, 10000000});
            const auto t = Clock::now();
            int r;
            if (fgLevelOpt >= 0 || !pairKAt.empty() || !aheadAt.empty()) {
                // P483: the renderer's clock path (ABI 2): stream time = first pts + steady time since the first submit
                static Clock::time_point clockStart; static int64_t clockBasePts = 0;
                if (submitted == 0) { clockStart = t; clockBasePts = pts; }
                PushCoreSubmitTiming tm = pmSized<PushCoreSubmitTiming>();
                tm.streamNow100ns = fgLevelOpt < 0 ? INT64_MIN : clockBasePts + std::chrono::duration_cast<std::chrono::nanoseconds>(t - clockStart).count() / 100;
                tm.presentLead100ns = 0; tm.fgLevel = std::max(fgLevelOpt, 0);
                for (const auto& [at, lv] : fgLevelAt) if (submitted >= at) tm.fgLevel = lv;   // P490: live level schedule
                for (const auto& [at, pk] : pairKAt) if (submitted >= at) tm.pairMultiplier = uint32_t(pk);   // CAD-4a: per-pair k schedule
                for (const auto& [at, word] : aheadAt) { tm.filmTime100ns = pts; if (submitted == at) tm.ahead = uint32_t(word); }
                r = synTex ? api->submit(core, synTex.Get(), 0, pts, disc, &tm)
                              : api->submit(core, reinterpret_cast<ID3D11Texture2D*>(decoded->data[0]), uint32_t(reinterpret_cast<intptr_t>(decoded->data[1])),
                                             pts, disc, &tm);
            } else
            r = synTex ? api->submit(core, synTex.Get(), 0, pts, disc, nullptr)
                                    : api->submit(core, reinterpret_cast<ID3D11Texture2D*>(decoded->data[0]), uint32_t(reinterpret_cast<intptr_t>(decoded->data[1])),
                                                  pts, disc, nullptr);
            if (!aheadAt.empty() && api->takeGuardPairs) {
                static std::ofstream pcsv(outDir / L"pairs.csv"); PushCoreGuardPair got[16]; uint32_t n = 0;
                if (api->takeGuardPairs(core, got, uint32_t(sizeof got[0]), uint32_t(std::size(got)), &n) == PUSHCORE_OK) for (uint32_t i = 0; i < n; ++i) pcsv << std::format("{},{:.5f},{:.5f}\n", got[i].filmTime100ns, got[i].light, got[i].change);
            }
            { const double d = msBetween(t, Clock::now()); submitMs += d; if (submitted && d > submitMax) { submitMax = d; submitMaxAt = submitted; } }
            if (r == PUSHCORE_ERROR) { std::cout << "SUBMIT FAILED at " << submitted << ": " << api->lastError(core) << "\n"; failed = true; break; }
            if (r == PUSHCORE_OK) {
                sourcePts.push_back(pts); perSource.push_back(0); perSourceM.push_back(mNow); ++submitted; nextDisc = false;
                if (over.Expects(pm::ChangeOver::Kind::Change)) {
                    const auto t0 = Clock::now();
                    const auto took = over.AtSubmit(*api, core, oi, synTex ? synTex.Get() : reinterpret_cast<ID3D11Texture2D*>(decoded->data[0]), synTex ? 0 : uint32_t(reinterpret_cast<intptr_t>(decoded->data[1])), pts,
                                                    pmSized<PushCoreSubmitTiming>(), [](PushCoreSubmitTiming& tm) { tm.streamNow100ns = INT64_MIN; }, [&](PushCore* g) { api->close(g); });
                    if (took.step == pm::ChangeOver::Step::Over) srcBase = submitted - 1;   // its first picture is this one
                    if (took.step != pm::ChangeOver::Step::Nothing) std::cout << std::format("STEP change over at source {}: {} (open {:.0f} ms beside the running graph, the submit {:.1f} ms)\n", submitted - 1,
                        took.step == pm::ChangeOver::Step::Over ? "done" : "NOT DONE: " + took.why, took.openMs, msBetween(t0, Clock::now()));
                }
                if (counts) std::cout << gpucounts::line(std::to_string(submitted));
                for (const auto& [at, edit] : live) if (submitted == at) {   // TEST ONLY --nr-dials-at / --hdrcurve-at / --multiplier-at: the live settings path
                    PushCoreSettings s2 = ps; edit(s2);
                    const uint64_t inside = pending();
                    const auto t0 = Clock::now();
                    const int rs = api->setSettings(core, &s2);
                    outputMeta(" LIVE-SET");   // setSettings alone (the hosts' live-only class) publishes a changed output info
                    const int ra = api->applySettings(core);
                    std::cout << std::format("LIVE-AT after source {}: {} frame(s) inside; setSettings {}, applySettings {} ({}) in {:.1f} ms\n", submitted, inside, rs, ra,
                                             ra == PUSHCORE_OK ? "OK" : ra == PUSHCORE_NEEDS_REBUILD ? "NEEDS_REBUILD" : "ERROR", msBetween(t0, Clock::now())) << std::flush;
                    if (ra == PUSHCORE_ERROR) std::cout << "LIVE-AT error: " << api->lastError(core) << "\n";
                    outputMeta(" LIVE-AT");
                    if (PushCoreOutputInfo li = pmSized<PushCoreOutputInfo>(); ra == PUSHCORE_OK && api->outputInfo(core, &li) == PUSHCORE_OK && li.multiplier) mNow = li.multiplier;   // the next sources' count
                }
                if (stepAt && stepMode && !stepDone && submitted == stepAt) { stepDone = true; if (!step()) { std::cout << "STEP FAILED: " << api->lastError(core) << "\n"; failed = true; break; } }
                if (donor && submitted == twoGraphAt) {   // P294: the handover, as HandOverVideoSr runs it (release old, upgrade new, close old)
                    const int rr = releaseSr(donor), ur = twoGraphMode == 4 ? -9 : upgradeSr(core);
                    std::cout << "two-graph: handover after " << submitted << " frames: release " << rr << " upgrade " << ur << std::endl;
                    if (twoGraphMode == 5 && quick) {   // P312: the parked quick graph closes on its own thread, the main graph keeps playing
                        g_wdMainTid = GetCurrentThreadId(); g_wdGraphs[0] = quick; g_wdGraphs[1] = donor; g_wdGraphs[2] = core;
                        wdTick(); g_wdArmed = true;
                        quickClose = std::thread([&, q = quick] {
                            g_wdCloseTid = GetCurrentThreadId();
                            const auto t0 = Clock::now();
                            std::cout << "two-graph mode 5: quick graph close starts on thread " << GetCurrentThreadId() << std::endl;
                            api->close(q);
                            g_wdGraphs[0] = nullptr; wdTick();
                            std::cout << std::format("two-graph mode 5: quick graph closed in {:.0f} ms (while the main graph played)", msBetween(t0, Clock::now())) << std::endl;
                        });
                        quick = nullptr;
                    }
                    if (twoGraphMode < 2) { api->close(donor); donor = nullptr; }
                    else std::cout << "two-graph: donor kept open until the end (mode " << twoGraphMode << ")" << std::endl;
                }
                if (synthetic) ++synIndex; else av_frame_unref(decoded);
                haveFrame = submitted < maxFrames && decodeNext();
                continue;
            }
            ++busy;
        }
        const bool moreToSubmit = haveFrame && submitted < maxFrames;
        if (prepared && !moreToSubmit && drainFn) drainFn(core, 1);
        uint32_t n = 0;
        if (!take(32, queue.empty() ? 2 : 0, n)) { std::cout << "POLL FAILED: " << api->lastError(over.Source(core)) << "\n"; failed = true; break; }
        for (uint32_t i = 0; i < n; ++i) queue.push_back(got[i]);
        // present
        while (!queue.empty()) {
            if (paced && !clockRunning && queue.front().sourceIndex >= pacedFrom) { clockRunning = true; clockStart = Clock::now(); clockOrigin = queue.front().pts100ns; }
            if (paced && clockRunning) {
                const double due = leadMs + double(queue.front().pts100ns - clockOrigin) / 1e4;
                const double now = msBetween(clockStart, Clock::now());
                if (now < due) {
                    if (due - now > 0.3) {   // high-resolution timer, not Sleep
                        LARGE_INTEGER t; t.QuadPart = -int64_t((due - now - 0.2) * 10000);
                        SetWaitableTimer(timer, &t, 0, nullptr, nullptr, FALSE);
                        WaitForSingleObject(timer, INFINITE);
                    }
                    break;
                }
            }
            if (!present(queue.front())) { failed = true; break; }
            shownLast(queue.front());
            queue.pop_front();
        }
        PushCoreStats s = pmSized<PushCoreStats>(); api->stats(core, &s);
        if (spanCheck) spanLook.look(*api, core, s);
        if (s.subtitleHoldPixels != PUSHCORE_PIXELS_NOT_AVAILABLE) { subtitleMax = std::max(subtitleMax, s.subtitleHoldPixels); subtitleSamples += s.subtitleHoldPixels > 0 ? 1 : 0; }
        if (useSettings && ps.hudLock) { hudMax = std::max(hudMax, s.hudLockPixels); ++hudPolls; if (s.hudLockState == 1) { ++hudComposingPolls; hudLastComposing = uint32_t(submitted); } }
        if (!moreToSubmit && queue.empty() && !over.Old() && s.pendingFrames == 0 && s.leasesOut == 0) break;
        if (msBetween(runStart, Clock::now()) > 600000) { std::cout << "TIMEOUT\n"; failed = true; break; }
    }
    const auto runEnd = Clock::now();
    const double wallS = msBetween(runStart, runEnd) / 1000;
    const double steadyS = steady ? msBetween(steadyStart, runEnd) / 1000 : 0;
    const double steadyFps = steadyS > 0 ? double(presentedCount - steadyBase) / steadyS : 0;

    std::vector<PushCoreGpuTiming> timings(16384);
    uint32_t tn = 0;
    if (const std::string costs = pm::CoreAccount::Text(*api, core); !costs.empty()) std::cout << costs << "\n";   // each element, as the hosts log it
    api->takeGpuTimings(core, timings.data(), uint32_t(sizeof(PushCoreGpuTiming)), uint32_t(timings.size()), &tn);
    timings.resize(tn);
    std::vector<double> srV, fgV, graphV;
    std::ofstream tcsv(outDir / L"gpu-timings.csv");
    tcsv << "sourceFrameId,colorMs,srMs,fgBatchMs,fg1Ms,graphMs,pairK,nrMs,videoHdrMs,busyMs,graphBusyMs\n";
    for (const auto& t : timings) {
        tcsv << std::format("{},{:.4f},{:.4f},{:.4f},{:.4f},{:.4f},{},{:.4f},{:.4f},{:.4f},{:.4f}\n", t.sourceFrameId, t.colorMs, t.srMs, t.fgBatchMs, t.fg1Ms, t.graphMs, t.pairMultiplier, t.nrMs, t.videoHdrMs, t.busyMs, t.graphBusyMs);
        if (t.sourceFrameId <= warmup) continue;   // ids are 1-based; skip warm-up
        srV.push_back(t.srMs); fgV.push_back(t.fgBatchMs); graphV.push_back(t.graphMs);
    }
    const Agg srA = aggregate(srV), fgA = aggregate(fgV), grA = aggregate(graphV);
    // animeSrModel preset to none: a pushcore without the field (or without the anime upscaler) leaves it so
    PushCoreStats s = pmSized<PushCoreStats>(); s.animeSrModel = ~0u; api->stats(core, &s);
    // P483: pairs per admission decision (fast-model pairs, code 5, are counted in full: the core exposes no separate counter)
    std::cout << std::format("FG pairs: fglevel {} full(incl. fast) {} reduced {} none {}\n", fgLevelOpt, s.fgFull, s.fgReduced, s.fgSkipped);

    if (gray) fclose(gray);
    if (dump) fclose(dump);
    uint64_t countMismatch = 0;
    uint64_t seekDropped = 0;   // P423: sources from before the seek that never came out (the frames inside at the flush)
    const auto wanted = [&](size_t i) { return i == 0 || (flushAt && i == flushAt) || (stepMode == 2 && srcBase && i == srcBase) ? 1u : perSourceM[i]; };   // a start (the first, after a seek, after a rebuild): one picture, no pair ends there
    if (!heldOn) for (size_t i = 0; i < perSource.size(); ++i) {
        if (flushAt && i < flushAt && perSource[i] == 0) { ++seekDropped; std::cout << std::format("STEP seek dropped source {} (pts {})\n", i, sourcePts[i]); continue; }
        if (perSource[i] != wanted(i)) ++countMismatch;
    }
    if (stepMode) std::cout << std::format("STEP summary mode {} at {}: seekDropped {}\n", stepMode, stepAt, seekDropped);
    uint64_t expected = heldOn ? presentedCount : submitted ? 1 - seekDropped : 0;
    if (!heldOn) for (size_t i = 1; i < perSourceM.size(); ++i) expected += wanted(i);   // P423: minus the sources a TEST ONLY seek dropped
    if (heldOn) {
        // output steps on the 1/k grid of the source interval: on-grid share, the step histogram
        const double grid = sourcePts.size() > 1 ? double(sourcePts.back() - sourcePts.front()) / double(sourcePts.size() - 1) / m : 1;
        std::map<long, uint64_t> hist; uint64_t onGrid = 0;
        for (int64_t d : steps) { const double u = double(d) / grid; const long r = std::lround(u); if (std::fabs(u - double(r)) < 0.05) ++onGrid; ++hist[r]; }
        std::string h;
        for (auto& kv : hist) h += std::format(" {}:{}", kv.first, kv.second);
        uint64_t zeroSources = 0; for (size_t i = 1; i < perSource.size(); ++i) zeroSources += perSource[i] == 0;
        std::cout << std::format("EVENNESS grid {:.3f} ms; steps {} on grid {:.1f} %; steps in grid units (units:count){}; source frames with no output (held, re-timed) {}; held stats: found {} dropped {} spans {} ratio {:.1f} % of {} graph x{}; source repair {} (frames {}, parts {})\n",
                                 grid / 1e4, steps.size(), steps.empty() ? 0.0 : 100.0 * onGrid / steps.size(), h, zeroSources,
                                 s.heldFrames, s.heldDropped, s.heldSpans, s.heldRatioPermille / 10.0, s.heldTested, s.heldGraphMultiplier, s.repairActive ? "on" : "off", s.repairedFrames, s.repairedParts);
    }
    std::cout << std::format(
        "RESULT source={} outputs={} real={} generated={} skippedGenerated={} expectedOutputs={} countMismatches={} orderErrors={} ptsErrors={} sizeErrors={} pngs={} pngFailures={}\n",
        submitted, presentedCount, real, generated, s.skippedGenerated, expected, countMismatch, orderErrors, ptsErrors, sizeErrors, pngs, pngFail);
    outputMeta(" end");
    const bool spansBad = spanCheck && !spanLook.report();
    std::cout << std::format("CUTS held by the cut guard (pushcore stats, read back): {}\n", s.cutGuardCuts);
    std::cout << std::format("SUBTITLE HOLD state {} (0 off, 1 running, 2 unavailable, 3 not in this graph, 4 Auto waiting for text); pixels held: {}\n", s.subtitleHoldState,
                             s.subtitleHoldPixels == PUSHCORE_PIXELS_NOT_AVAILABLE ? std::string("not available")
                             : std::format("last {}, max {}; loop samples with pixels {}", s.subtitleHoldPixels, subtitleMax, subtitleSamples));
    std::cout << std::format(
        "TIMING gpu (D3D12 timestamps, source frames > {}): VSR mean {:.2f} median {:.2f} p95 {:.2f} ms (n={}); VFG batch mean {:.2f} median {:.2f} p95 {:.2f} ms (n={}); graph span median {:.2f} p95 {:.2f} ms\n",
        warmup, srA.mean, srA.median, srA.p95, srA.n, fgA.mean, fgA.median, fgA.p95, fgA.n, grA.median, grA.p95);
    std::cout << std::format(
        "TIMING throughput: {} steady state (outputs of source >= {}): {:.1f} output fps ({:.2f} source fps); wall {:.1f} s; open {:.0f} ms; "
        "submit CPU mean {:.2f} max after the first {:.1f} ms (source {}); decode mean {:.2f} ms; busy={}; egress={}\n",
        paced ? "paced" : "unpaced", steadyFrom, steadyFps, steadyFps / m, wallS, openMs, submitted ? submitMs / submitted : 0, submitMax, submitMaxAt,
        decodedCount ? decodeMs / decodedCount : 0, busy, oi.egressMode == PUSHCORE_EGRESS_DIRECT ? "direct" : "copy");
    if (paced) {
        const Agg l = aggregate([&] { std::vector<double> v; for (double x : lateness) v.push_back(x + 1000); return v; }());
        std::cout << std::format("TIMING paced: lateness median {:.2f} p95 {:.2f} ms (target 0, interval {:.2f} ms); late>half-interval {}\n",
                                 l.median - 1000, l.p95 - 1000, outIntervalMs, late);
    }
    bool checkPass = true;
    if (player) {
        std::ifstream log(logFile); const std::string all((std::istreambuf_iterator<char>(log)), {}); const size_t held = all.find("the player's context is held where the core waits");
        std::cout << stand.line(submitted) << (held == std::string::npos ? "" : "; " + all.substr(held, all.find('\n', held) - held)) << "\n";
        checkPass = stand.right() && held == std::string::npos;
    }
    if (checkMotion) {
        std::vector<double> e = chk.posErr; std::sort(e.begin(), e.end());
        const double med = e.empty() ? -1 : e[e.size() / 2], p90 = e.empty() ? -1 : e[std::min(e.size() - 1, size_t(0.9 * double(e.size())))];
        const double tol = 2.0 * std::max(1.0, double(oi.width) / double(si.width));   // 2 source pixels
        checkPass = checkPass && (m == 1 || (!e.empty() && med <= tol && (!cutAt || cutAt >= submitted || (chk.holdsBad == 0 && chk.holdsOk > 0)))) && chk.repairBad == 0 && (drawn == 1 || !edgeAt || chk.repairOk == drawn - 1);
        std::cout << std::format("CHECK generated frames checked {}: square position error median {:.2f} p90 {:.2f} px (tolerance {:.1f}), no square {}; cut pair {}: held {} not held {}; "
                                 "cuts counted {}\n", chk.gens, med, p90, tol, chk.noSquare, cutAt, chk.holdsOk, chk.holdsBad, s.cutGuardCuts);
    }
    if (truth) { std::cout << truth.text(); checkPass = checkPass && truth.ok(); }
    {
        const char* srNames[] = {"RTX VSR", "FSR", "NIS", "XeSS", "Intel VSR", "RTX VSR through ZLUDA", "anime upscaler", "plain resize", "DLSS SR"};
        std::cout << std::format("METHOD frame generation {} (fallback {}: {}), upscaler {} ({}), picks run {:#x}\n", s.fgBackend, s.fgFallback, s.fgNote, s.srMethod,
                                 s.srMethod < std::size(srNames) ? srNames[s.srMethod] : s.srMethod == PUSHCORE_SR_METHOD_NONE ? "none" : "?", s.implRun);
    }
    if (useSettings && ps.hudLock)
        std::cout << std::format("HUD LOCK asked {} state {} (0 off, 1 composing, 2 unavailable, 3 not in this graph, 4 Auto: counting, not composing); "
                                 "locked pixels last {} max {}, moving {}; polls {} composing {} (last at source {})\n",
                                 ps.hudLock, s.hudLockState, s.hudLockPixels, hudMax, s.hudLockMovingPixels, hudPolls, hudComposingPolls, hudLastComposing);
    if (dumpFrom >= 0) std::cout << std::format("DUMP {} outputs of source >= {} in dump.raw\n", dumped, dumpFrom);
    if (warpAdapter)
        std::cout << std::format("GRAPH ran on WARP: {} (frame generation {}, {} generated frames, {} real)\n",
                                 m > 1 && generated > 0 && s.fgBackend != PUSHCORE_FG_NONE ? "yes" : (m == 1 && real > 0 ? "yes, without frame generation" : "no"),
                                 s.fgBackend, generated, real);
    // the upscaler asked (--srmethod / --anime) is the one that ran: a stand-in under the asked name is a FAIL (RTX VSR through ZLUDA is RTX VSR)
    const bool sameSr = s.srMethod == ps.srMethod || (ps.srMethod == PUSHCORE_SR_METHOD_RTX && s.srMethod == PUSHCORE_SR_METHOD_ZLUDA_VSR);
    const bool srOk = !srAsked || !ps.sr || (sameSr && (!animeWanted || (s.animeSrModel == ps.animeSrModel && s.animeSrMs > 0)));
    if (srAsked && ps.sr) std::cout << std::format("UPSCALER asked {} ran {}{}\n", ps.srMethod, s.srMethod, srOk ? "" : ": NOT the asked upscaler");
    // the same for frame generation (the backend that ran, not the fallback flag alone; 1x asked = none; a graph that fell to 1x fails)
    const bool fgOk = !fgAsked || ps.multiplier == 1 || (s.fgBackend == ps.fgBackend && !s.fgFallback);
    if (fgAsked && ps.multiplier != 1) std::cout << std::format("FRAME GENERATION asked {} ran {} (fallback {}){}\n", ps.fgBackend, s.fgBackend, s.fgFallback, fgOk ? "" : ": NOT the asked frame generation");
    if (animeWanted)
        std::cout << std::format("ANIME requested model {}: running model {} (upscaler {}){}\n", ps.animeSrModel, int(s.animeSrModel), s.srMethod,
                                 srOk ? "" : ": NOT the anime upscaler");
    if (twoGraphMode > 5) {
        const bool fresh = routeReset(core) == PUSHCORE_OK && gateOf(core) == emptyGate;
        std::cout << std::format("ROUTE new file: the gate {}\n", fresh ? "starts from zero" : "NOT RESET");
        routeOk = routeOk && fresh;
    }
    const bool pass = !failed && submitted > 1 && countMismatch == 0 && orderErrors == 0 && ptsErrors == 0 && sizeErrors == 0 &&
                      presentedCount == expected && (m == 1 || generated > 0) && checkPass && srOk && fgOk && !spansBad && routeOk;
    std::cout << (pass ? "PASS" : "FAIL") << "\n";

    if (idleMs) { std::cout << "IDLE " << idleMs << " ms (core open, no frames)" << std::endl; Sleep(idleMs); std::cout << "IDLE done" << std::endl; }
    if (twoGraphMode == 5) {
        wdTick();
        if (quickClose.joinable()) { std::cout << "two-graph mode 5: waiting for the quick graph's close" << std::endl; quickClose.join(); }
        if (quick) { api->close(quick); quick = nullptr; }   // the handover never came
        wdTick(); std::cout << "two-graph mode 5: closing the donor, then the main graph" << std::endl;
        if (donor) { api->close(donor); donor = nullptr; g_wdGraphs[1] = nullptr; }
        wdTick();
        api->close(core); core = nullptr; g_wdGraphs[2] = nullptr;
        g_wdArmed = false;
        std::cout << "two-graph mode 5: all closed" << std::endl;
    }
    if (donor && (twoGraphMode == 3 || twoGraphMode == 4)) {   // P301: both graphs close at the same time (file close / seek after a retire)
        std::cout << "two-graph: closing both graphs together" << std::endl;
        std::thread td([&] { api->close(donor); });
        api->close(core); td.join(); donor = nullptr; core = nullptr;
        std::cout << "two-graph: both closed" << std::endl;
    } else if (donor && twoGraphMode == 2) { std::cout << "two-graph: main graph closes first" << std::endl; api->close(core); core = nullptr; api->close(donor); donor = nullptr; std::cout << "two-graph: both closed" << std::endl; }
    if (donor) api->close(donor);
    if (uint64_t b = 0, u = 0; pm::VideoMemoryOfDevice(device.Get(), b, u)) std::cout << std::format("video memory at the end: {:.2f} GB\n", double(u) / pm::GraphRoom::kGb);
    if (core) api->close(core);
    if (retired) api->close(retired);
    if (counts) std::cout << gpucounts::line("end");
    bool warmOk = true;
    if (warmWaitMs >= 0) {   // the second open of this process: what the first kept (NGX core, VideoSuperRes model) must be reused
        PushCore* again = api->open(&cfg, &si, device.Get(), err, sizeof(err));
        std::cout << "WARM reopen open " << (again ? "ok" : "FAILED") << std::endl;
        if (again) api->close(again);
        std::ifstream log(logFile, std::ios::binary);
        size_t prewarmed = 0, coreHit = 0, coreInit = 0;
        for (std::string l; std::getline(log, l);) {
            prewarmed += l.find("fast start: D3D12 device ready") != std::string::npos;
            coreHit += l.find("ngx-core-cache") != std::string::npos && l.find("event=hit") != std::string::npos;
            coreInit += l.find("NGX core initialised and kept for the graph") != std::string::npos;
        }
        warmOk = warmRc == PUSHCORE_OK && again && prewarmed >= 1 && coreHit == 2;   // the init count is printed, not judged (no fault turned it red alone: AUDIT-28 N3)
        std::cout << "WARM prewarm done " << prewarmed << "\nWARM NGX core reused " << coreHit << "\nWARM NGX init " << coreInit << "\nWARM " << (warmOk ? "PASS" : "FAIL") << std::endl;
    }
    av_frame_free(&decoded); av_packet_free(&pkt);
    avcodec_free_context(&dec); av_buffer_unref(&hwdev); avformat_close_input(&fmt);
    CoUninitialize();
    return pass && warmOk ? 0 : 1;
}

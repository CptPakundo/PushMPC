// pushmpc.Enhance: the process-wide pushcore host. One D3D11 device and one warm PushCore per process; pushcore.dll and
// this plugin are pinned (GetModuleHandleEx PIN), so VapourSynth unloading the plugin when mpv tears down the script on
// a seek does not unload them. Each new script instance takes ownership (a token); the core is reused with
// pushcore_flush when the stream matches, re-set with setSettings + reload when only the settings differ, and reopened
// otherwise (pushcore's own NGX warm cache keeps the models across that).
//
// Fast start (as the MPC-HC filter and mpv's own route): a cold open whose full graph waits for NGX (RTX VSR / Neural Rendering,
// ~2 s) opens a quick graph first (the driver's RTX VSR through the D3D11 video processor where it answers, else NVIDIA
// Image Scaling; no NGX: ~0.5 s) and the full graph on a worker thread (pushcore's GPU-only warm-up: no use of the
// immediate context, so no lock). At a submit after the full graph is ready, that source frame also goes into the full
// graph as its first one; the quick graph delivers up to and including it, the full graph from the next one on. Other settings while pictures
// play go the same way (ChangeTo): one unit, platform/core/change_over.h.
//
// Ingress: VapourSynth YUV420P8 / P10..P16 planes -> a staging NV12 / P010 texture (UV interleaved on the CPU) -> a
// DEFAULT texture -> pushcore (streamNow = INT64_MIN: the full group, always).
// Egress: wait on the frame's fence, copy to a staging texture (4:4:4), or convert to 4:2:0 in a compute shader first
// (Auto, by the readback bandwidth), map, write the VapourSynth planes, return the lease.
#pragma once
#include <windows.h>
#include <d3d11_4.h>
#include <dxgi1_6.h>
#include <wrl/client.h>
#include <cstdint>
#include <atomic>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <tuple>
#include <vector>
#include "pushmpc/pushcore_abi.h"
#include "schedule.h"
#include "../../../base/utf8.h"   // stored::Bytes
#include "../../../logic/auto/step/gates.h"   // LostUpscalers
#include "../../../logic/picture/out_yuv.h"   // the matrix and range of the pictures handed out
#include "../../../platform/core/loader.h"      // the one way to load the core
#include "../../../platform/core/core_film.h"   // what the running pictures cost, to and from the one store
#include "../../../logic/auto/step/patience.h"   // how long a film waits for a call
#include "../../../logic/auto/step/failed.h"     // and how often it takes the engine again
#include "../../../platform/core/bounded_core.h"
#include "../../../platform/core/locked_core.h"
#include "../../../platform/core/graph_open.h"  // how a graph opens, and one beside the running one that takes over
#include "../../../platform/os/status_file.h"   // what plays, for the app and the status text

namespace pm::hdr { struct Title; class ScreenHost; }
namespace pmvs {
using Microsoft::WRL::ComPtr;

// a planar YUV 4:2:0 source frame as VapourSynth holds it (bits 8 = 1 byte per sample, 9..16 = 2 bytes)
struct PlaneView { const uint8_t* data[3] = {}; ptrdiff_t stride[3] = {}; uint32_t width = 0, height = 0; int bits = 8; };
// what the output frames are in VapourSynth
enum class OutFmt { Rgb24, Rgb30, Yuv420P8, Yuv420P10 };
inline const char* OutFmtName(OutFmt f) { return f == OutFmt::Rgb24 ? "RGB24" : f == OutFmt::Rgb30 ? "RGB30" : f == OutFmt::Yuv420P8 ? "YUV420P8" : "YUV420P10"; }
inline bool OutIs420(OutFmt f) { return f == OutFmt::Yuv420P8 || f == OutFmt::Yuv420P10; }
// an output frame the caller allocated: three planes, written by the host
struct OutImage { uint8_t* data[3] = {}; ptrdiff_t stride[3] = {}; void* handle = nullptr; };

struct HostPaths { std::wstring coreDir, runtimeDir, shaderDir, logFile; bool film = false; };   // film: a player's film goes on without a core whose call does not come back (bounded_core.h); a script waits
enum class AdapterPick { Auto, Warp };

class CoreHost : public Backend<void*> {
public:
    static CoreHost& Get();          // never destroyed (the warm core lives until the process exits)
    std::mutex& Lock() { return m_lock; }

    // pushcore.dll (pinned) and its table; idempotent
    bool Load(const HostPaths& paths, std::string& err);
    bool Loaded() const { return m_api != nullptr; }
    uint32_t Number() const { return m_api ? m_api->now : 0; }   // the interface number of the core (pushcore_abi.h)
    bool Caps(PushCoreCaps& caps);   // for adapter 0 (false: no core, or no answer)
    bool EnsureDevice(uint64_t luid, AdapterPick pick, std::string& err);
    uint64_t DeviceLuid() const { return m_luid; }
    std::string DeviceName() const { return m_deviceName; }
    std::string Driver() const { return m_driver; }   // the version of the card's driver, "" = not known

    // take the core for a new instance (open, reuse or reopen); returns the owner token (0 = failed)
    uint64_t Acquire(const CoreKey& key, const PushCoreStreamInfo& si, const PushCoreSettings& ps, Reuse& how, double& ms, std::string& err);
    void Release(uint64_t token);    // the instance is gone: return everything, keep the core warm
    // round 8b: the player's file number for the next Acquire (Enhance file=, else the mpv scripts' side file:
    // player_file.h; -1 = not given). Another number than the last instance's = a new file: a reused core's route gate starts from zero (mpv
    // reloads the script on every seek with the same number: the gate keeps its evidence there)
    void SetFile(int64_t file) { m_file = file; }
    bool Owns(uint64_t token) const { return token && token == m_owner.load(); }
    // another instance holds the core now (lock-free: a caller that has no instance asks without waiting for Lock())
    bool Busy() const { return m_owner.load() != 0; }
    const PushCoreOutputInfo& OutInfo() const { return m_out; }
    // other settings for the stream that plays, by the one rule (change_over.h WayOf): no picture is lost. ended(why, shape): "" = they run; else they do not,
    // and shape = false: only because their pictures differ from what the player was told (its filter would have to open again)
    using Ended = std::function<void(const std::string& why, bool shape)>;
    // to: the size its pictures will have, for the room it takes on the card; none: as those that run
    void ChangeTo(const PushCoreSettings& ps, pm::ChangeOver::Same same, bool user, Ended ended, pm::Extent to = {});
    bool Settle(std::string& err) { return !m_last.picture || !Drained() || OpenInPlace(err); }   // a change that opens in the running graph's place: done as soon as that one is out. false: nothing runs
    bool Changing() { return m_over.Busy() || m_last.wanted || (!Answers() && !Gone()); }   // a graph is on its way, the old one plays to its last picture, or the one that ran is out of reach and may come back: the next change waits
    bool Answers() const { return !Stands(m_core); }   // the running graph is in reach
    bool Takes() { return Answers() && !Changing(); }  // a change can be made now
    bool Alone() const { return m_alone; }   // the picture submitted last is the first one its graph has, or no graph has it, though it follows the one before: no made picture of that pair will come
    bool Stats(PushCoreStats& st);
    pm::live::Showing& Live() { return m_live; }   // what plays, with the status text as a picture (its box), for a route that shows it; from any thread
    const std::shared_ptr<pm::CoreNotes>& Notes() const { return m_film.account.notes; }   // for the core's time account, from any thread
    // the colour the last instance of a stream found in its frames (mpv reloads the script on every seek)
    void RememberColour(uint32_t w, uint32_t h, int bits, int64_t fn, int64_t fd, const Colour& c) { m_colours[{ w, h, bits, fn, fd }] = c; }
    bool RecallColour(uint32_t w, uint32_t h, int bits, int64_t fn, int64_t fd, Colour& c) const { auto it = m_colours.find({ w, h, bits, fn, fd }); if (it == m_colours.end()) return false; c = it->second; return true; }

    // per output stream: the VapourSynth format and the 4:2:0 conversion
    bool ConfigureEgress(OutFmt fmt, const pm::YuvColour& as, std::string& err);
    // VapourSynth's: limited range BT.2020 (HDR output) or BT.709, as it tags them
    bool ConfigureEgress(OutFmt fmt, bool hdrMatrix, std::string& err) { return ConfigureEgress(fmt, pm::HandedOut(pm::YuvColour::kBt709, pm::YuvColour::kLimited, hdrMatrix), err); }

    // set by the instance around Pipeline::Produce (under Lock)
    std::function<bool(int64_t s, PlaneView& v)> source;   // the VapourSynth frame for source s
    std::function<bool(uint32_t w, uint32_t h, OutImage& img)> alloc; // a new VapourSynth output frame
    std::function<void(void* handle)> release;            // frees an output frame
    std::function<void(int64_t pts, bool generated, void* handle)> tag; // frame props after the pixels are in
    bool keeps = false;   // the host keeps the pictures of a poll and says itself when one goes to the player (Handed); else a poll is that moment
    void Handed(bool made) { m_live.Handed(pm::Mono100ns(), m_run.fps > 0 ? 1000.0 / (m_run.fps * std::max(1u, m_out.multiplier)) : 0.0, made); }   // a picture for the status text's graphs
    // zero copy (VLC's hardware-decoded pictures): source frames as textures on the adopted device, and the output frames
    // handed over as they come from pushcore (rawOut returns true when it read the frame on Context(); the host then
    // returns it with that context, else without)
    std::function<bool(int64_t s, ID3D11Texture2D*& tex, uint32_t& slice)> sourceTex;
    std::function<bool(const PushCoreFrame& fr, std::string& err)> rawOut;
    // use the caller's D3D11 device instead of the host's own; the core is reopened when the device changes. mutex: the caller's own lock on its context, null = none
    bool AdoptDevice(ID3D11Device* dev, HANDLE mutex, std::string& err);
    [[nodiscard]] pm::PlayerLock::Hold Mine() { return m_player.Mine(); }   // round work of the caller's own on Context()
    ID3D11Device* Device() const { return m_dev.Get(); }
    ID3D11DeviceContext* Context() const { return m_ctx.Get(); }
    ID3D11DeviceContext4* Context4() const { return m_ctx4.Get(); }

    // Backend
    bool CanSubmit() override;
    bool Submit(int64_t s, int64_t pts, bool discontinuity, std::string& err) override;
    bool Full() const override { return m_full; }
    pm::OsdWhy why = pm::OsdWhy::None;   // the caller's reason for its next Acquire, for what plays (Tell)
    uint32_t pairK = 0;   // the count of the pair ending at the next submit (logic/auto/pair_rate.h), 0 = the graph's
    const Grid* grid = nullptr;   // a pipeline whose pairs have counts of their own: they come from there
    uint32_t handW = 0, handH = 0;   // the size 4:2:0 pictures are handed out at (0: the graph's own); another one is the plain resize
    bool Poll(uint32_t timeoutMs, std::vector<Out<void*>>& out, std::string& err) override;
    bool Flush(std::string& err) override;
    void Release(void* f) override { if (f && release) release(f); }
    uint64_t NowMs() override { return GetTickCount64(); }

    // the upscalers the playing file lost: kept across its instances (mpv adds the filter again at a seek), gone with another file (< 0: not known)
    pm::step::LostUpscalers& LostFor(int64_t file) { if (file < 0 || file != m_lostFile) { m_lost = {}; m_live.New(); } m_lostFile = file; return m_lost; }
    // Once a second while the owner's pictures play, as the filter's Auto tick: what they cost (film, d, c: what the running graph was planned for), and
    // true: the full graph lost its upscaler, and a plan without it is due (struck out of g)
    bool EachSecond(pm::Gpu& g, const pm::Source& film, const pm::Display& d, const pm::Choice& c, const std::string& preset);
    // what a plan counts with on this card (core_film.h Stored), and the film planned with it, once its graph is there (Acquire). name: what names it among
    // this player's: the same one opened again goes on with what it measured
    pm::Costs CostsOf(const pm::Gpu& g) const;
    void Film(const pm::Costs& c, const pm::Gpu& g, const std::string& name);
    void CatchUp(uint64_t token);   // ... of a film that falls behind (core_film.h)
    void SaveCosts();               // what the film measured goes into the store now: before the plan of a filter that goes on with it
    void Costs(uint64_t token, pm::Costs& c) const { if (Owns(token)) c = m_film.costs; }   // before each further plan of the owner's: as the card does now
    std::string LostStatus() const { return pm::stored::Bytes(m_lost.Status()); }   // gates.h Status, behind a host's own description

private:
    CoreHost() = default;
    pm::BoundedCore::Bound BoundOf(const PushCoreStreamInfo& si, pm::BoundedCore::Graphs graph);
    bool Readback(PushCore* core, const PushCoreFrame& fr, OutImage& img, std::string& err);
    bool EnsureStaging(DXGI_FORMAT fmt, uint32_t w, uint32_t h, std::string& err);
    bool EnsureUpload(uint32_t w, uint32_t h, bool p010, std::string& err);
    void ReturnAll(const char* why);
    void CloseCore();
    // fast start, and a change while pictures play
    bool QuickWanted(const PushCoreSettings& ps, std::string& why);
    bool Quick() const { return m_over.Expects(pm::ChangeOver::Kind::FastStart); }   // m_core is the quick graph, the full one is on its way
    void OpenBeside(pm::ChangeOver::Kind kind, pm::ChangeOver::Same same, const PushCoreSettings& ps);
    bool Took(int r, std::string& err);
    bool Give(ID3D11Texture2D* tex, uint32_t slice, int64_t pts, bool discontinuity, PushCoreSubmitTiming& t, std::string& err);
    void Left(PushCore* graph);
    bool Stands(PushCore* graph) const { return m_paths.film && pm::BoundedCore::Stands(graph); }
    bool Gone();
    void OldStands();
    void Again(const std::string& why);
    void NotAgain(const std::string& why, int64_t pts);
    void Submitted(ID3D11Texture2D* tex, uint32_t slice, int64_t pts);
    void Handover(ID3D11Texture2D* tex, uint32_t slice, int64_t pts);
    void RetireOld(const char* why);
    void Refused(const std::string& why, bool shape);
    bool Drained() const;
    bool OpenInPlace(std::string& err);
    void Changed(const std::string& why, bool shape = true);
    std::vector<uint8_t> RouteGate() const;
    void AdoptGate(const std::vector<uint8_t>& gate);
    void DropNext();
    void CloseRetired() { CloseAsync(std::exchange(m_retired, nullptr), "the idle graph"); }
    static void SettingsOf(CoreKey& key, const PushCoreSettings& ps);
    void CloseAsync(PushCore* core, std::string what);
    void ReturnFrom(PushCore* core);
    void Tell(const PushCoreStats* read = nullptr);
    pm::live::FileShowing m_live;
    struct { uint32_t w = 0, h = 0; double fps = 0; bool hdr = false; PushCoreSettings set{}; pm::Gpu gpu; } m_run;   // what the core was opened for

    std::mutex m_lock;
    pm::PlayerLock m_player;                 // on m_dev's context, given to every graph
    pm::Core m_loaded; const PushCoreApi* m_api = nullptr;   // the table inside m_loaded, once it is loaded
    // a quick graph opens with PUSHCORE_FLAG_QUICK_GRAPH (the held-frame route never arms there) and the full graph takes its gate at the handover;
    // the gate goes on across a reopen for the same file (one core alive at a time) and starts from zero with a new one. A core without these
    // calls: their pointers are null. m_file = the player's file number for the next Acquire (SetFile; -1 = not given)
    int64_t m_file = -1, m_lastFile = -1; bool m_fileSeen = false;
    pm::step::LostUpscalers m_lost; int64_t m_lostFile = -1; uint64_t m_lostTick = 0;
    pm::step::GrainKept m_grainKept;
    pm::CoreFilm m_film{ pm::measure::kSecond };   // its clock: pm::Mono100ns
    HostPaths m_paths;
    ComPtr<ID3D11Device> m_dev;
    ComPtr<ID3D11DeviceContext> m_ctx;
    ComPtr<ID3D11DeviceContext4> m_ctx4;
    uint64_t m_luid = 0; bool m_warp = false; std::string m_deviceName, m_driver; uint32_t m_vendor = 0;   // the device adapter's PCI vendor
    PushCore* m_core = nullptr;
    CoreKey m_key;
    pm::GraphOpen m_open;                    // how a graph of this stream opens
    pm::ChangeOver m_over;                   // the graph that is to take over, and the old one until its last frame
    PushCore* m_retired = nullptr;           // the old graph after it: idle, closed at the next quiet moment
    struct Want { PushCoreSettings ps{}; pm::ChangeOver::Same same; bool user = false; Ended ended; } m_want;   // the change that is under way
    // a change that opens in the running graph's place: the next picture is that graph's last one, kept for the new graph; it plays out before it closes
    struct { bool wanted = false; ComPtr<ID3D11Texture2D> picture; int64_t pts = 0; uint64_t tick = 0; } m_last;
    // a call of m_core did not come back: its every call answers so at once (bounded_core.h), and the film's own pictures play. Once the call is back the same graph opens again, on a
    // thread of its own, and takes over at a picture; by the rule for engines that fail in a film (failed.h), once, and once more behind a pause where it does not open
    pm::step::FailedEngines<int> m_stood{ "no name" }; std::string m_name;   // m_name: the film's, by its owner
    bool m_full = false;
    bool m_gap = false;                      // a source picture was not taken meanwhile: the next pair is none
    bool m_alone = false;                    // Alone
    uint64_t m_overTick = 0;
    std::atomic<bool> m_fullOpened{false};   // written by the opening thread
    PushCoreOutputInfo m_out = pmSized<PushCoreOutputInfo>();
    std::atomic<uint64_t> m_owner{0};
    std::shared_ptr<pm::hdr::ScreenHost> m_screens; std::shared_ptr<pm::hdr::Title> m_title;   // the player's screen host (stays to the process end); what plays, from Acquire to Release
    uint64_t m_nextToken = 1;
    // ingress ring
    struct Up { ComPtr<ID3D11Texture2D> staging, tex; };
    std::vector<Up> m_up; size_t m_upNext = 0; uint32_t m_upW = 0, m_upH = 0; bool m_upP010 = false;
    // egress
    OutFmt m_fmt = OutFmt::Rgb24; pm::YuvColour m_as;
    ComPtr<ID3D11Texture2D> m_stage; DXGI_FORMAT m_stageFmt = DXGI_FORMAT_UNKNOWN; uint32_t m_stageW = 0, m_stageH = 0;
    ComPtr<ID3D11ComputeShader> m_cs; ComPtr<ID3D11Buffer> m_cb;
    ComPtr<ID3D11Texture2D> m_plane[3], m_planeStage[3]; ComPtr<ID3D11UnorderedAccessView> m_uav[3]; uint32_t m_planeW = 0, m_planeH = 0;
    std::map<ID3D11Texture2D*, ComPtr<ID3D11ShaderResourceView>> m_srv;
    std::map<std::tuple<uint32_t, uint32_t, int, int64_t, int64_t>, Colour> m_colours;
};

} // namespace pmvs

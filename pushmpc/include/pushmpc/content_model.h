// PushMPC: the image model behind ContentDetect's drawn-vs-not evidence (optional; every route that links pmml: the
// MPC-HC filter, the Kodi add-on, the VapourSynth plugin, the IINA bridge). CLIP ViT-B/32's image encoder (OpenAI, MIT;
// Setup fetches the pinned ONNX file into <pmml runtime>/content-model/) runs through pmml (DirectML on Windows, CoreML
// on macOS, ONNX Runtime CPU otherwise) on a 224x224 thumbnail about once a second, on its own thread: the caller
// thread only hands over the thumbnail and picks up the probability. No model, no runtime, or a failure: the
// hand-built cues alone decide (ContentDetector without SetImageEvidence).
#pragma once
#if defined(PUSHMPC_CONTENT_MODEL) && PUSHMPC_CONTENT_MODEL
#include <cstdio>
#include <cstdlib>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include "pmml/pmml.h"
#include "pushmpc/content_detect.h"

namespace pushmpc::content {

namespace detail {
// The model's session, one per process (P30). Building it takes about a second (176 MB on the CPU), and mpv makes a
// new filter on every seek: so the first ContentModel that needs it starts the build on a detached loader thread, and
// later ones (after a seek, the next file) reuse the loaded session. A ContentModel that goes away while the build runs
// does not wait for it: its own thread only waits for the loader's signal, and wakes on its stop. The loader touches
// only this state (never a ContentModel or its log); the module stays loaded for it (pmml::pinHostModule). Kept for the
// process, as pushcore keeps VideoSuperRes (pushmpc/src/PushCoreGpu.cpp, vfxpool): it lives only in a player's process
// and does nothing between runs. Runs are one at a time (runMx): one session, DirectML allows no concurrent Run, and
// pmml's run wrapper keeps a counter.
struct SharedImageModel {
    std::mutex mx;                  // the fields below except runMx
    std::condition_variable cv;     // state changes (and a ContentModel's stop)
    enum State { Idle, Loading, Ready, Failed } state = Idle;
    std::string path;               // the pmml runtime the session (or the build in flight) is for
    std::shared_ptr<pmml::RawSession> session;
    std::string err;                // Failed: why
    unsigned attempt = 0;           // builds started in this process
    unsigned loads = 0, announced = 0;   // sessions built / load lines written
    double loadMs = 0;
    std::mutex runMx;               // one run at a time on the session
};
inline SharedImageModel& Shared() { static SharedImageModel* s = new SharedImageModel(); return *s; }   // never destroyed
} // namespace detail

class ContentModel {
public:
    using Log = std::function<void(const std::string&)>;
    explicit ContentModel(Log log) : m_log(std::move(log)) { m_thread = std::thread([this] { Loop(); }); }
    // never waits for the model's build (the loader runs on); at most for the inference in flight
    ~ContentModel()
    {
        { std::lock_guard<std::mutex> lk(m_mx); m_stop = true; }
        m_cv.notify_all();
        auto& g = detail::Shared();
        { std::lock_guard<std::mutex> lk(g.mx); }   // m_stop is seen by a waiter, or set before it waits
        g.cv.notify_all();
        if (m_thread.joinable()) m_thread.join();
    }
    // streaming thread: a thumbnail (ClipInput) of the frame at pts; dropped when the previous one is still running
    void Offer(std::vector<float> input, double pts)
    {
        std::lock_guard<std::mutex> lk(m_mx);
        if (m_busy || m_failed) return;
        m_in = std::move(input); m_inPts = pts; m_busy = true;
        m_cv.notify_all();
    }
    // streaming thread: the newest result (true once per result); pCg: rendered 3D CG among the drawn looks
    bool Take(double& pDrawn, double& pts, double& pCg)
    {
        std::lock_guard<std::mutex> lk(m_mx);
        if (!m_have) return false;
        m_have = false; pDrawn = m_p; pts = m_pPts; pCg = m_pCg; return true;
    }
    bool Take(double& pDrawn, double& pts) { double c; return Take(pDrawn, pts, c); }
    bool Failed() const { std::lock_guard<std::mutex> lk(m_mx); return m_failed; }
    double LastMs() const { return m_ms.load(); }

private:
    static std::filesystem::path Runtime()
    {
        namespace fs = std::filesystem;
        auto ok = [](const fs::path& p) {
            std::error_code ec;
            return !p.empty() && fs::exists(p / "content-model" / "vision_model_fp16.onnx", ec) && fs::exists(p / "ort", ec);
        };
        if (const char* e = std::getenv("PMML_RUNTIME"); e && *e && ok(e)) return e;
#if defined(_WIN32)
        // (no windows.h here: it is included by hosts whose own APIs its macros break, e.g. Kodi's vfs::CreateDirectory)
        if (const char* la = std::getenv("LOCALAPPDATA"); la && ok(fs::path(la) / "PushMPC" / "pmml")) return fs::path(la) / "PushMPC" / "pmml";
#elif defined(__APPLE__)
        if (const char* h = std::getenv("HOME"); h && ok(fs::path(h) / "Library/Application Support/PushMPC/pmml")) return fs::path(h) / "Library/Application Support/PushMPC/pmml";
        // Homebrew's pushmpc-setup keeps its pmml runtime in the XDG data folder
        if (const char* x = std::getenv("XDG_DATA_HOME"); x && *x && ok(fs::path(x) / "pushmpc/pmml")) return fs::path(x) / "pushmpc/pmml";
        if (const char* h = std::getenv("HOME"); h && ok(fs::path(h) / ".local/share/pushmpc/pmml")) return fs::path(h) / ".local/share/pushmpc/pmml";
#else
        if (const char* x = std::getenv("XDG_DATA_HOME"); x && *x && ok(fs::path(x) / "pushmpc/pmml")) return fs::path(x) / "pushmpc/pmml";
        if (const char* h = std::getenv("HOME"); h && ok(fs::path(h) / ".local/share/pushmpc/pmml")) return fs::path(h) / ".local/share/pushmpc/pmml";
#endif
        return {};
    }
    static const char* BackendFor(const std::filesystem::path& rt)
    {
        std::error_code ec;
#if defined(_WIN32)
        if (std::filesystem::exists(rt / "ort" / "directml", ec)) return "ort:directml:dml:0";
#elif defined(__APPLE__)
        return "ort:core:coreml:0";
#endif
        return "ort:core:cpu:0";
    }
    // the loader: builds the session for runtime rt on its own detached thread (the caller holds g.mx)
    static void StartLoadLocked(detail::SharedImageModel& g, const std::filesystem::path& rt)
    {
        g.state = detail::SharedImageModel::Loading; g.path = rt.string(); g.session.reset(); g.err.clear(); ++g.attempt;
        pmml::pinHostModule();   // the loader may outlive every ContentModel (and the host's last object)
        try {
            std::thread([&g, rt] {
                const auto t0 = std::chrono::steady_clock::now();
                std::unique_ptr<pmml::RawSession> s;
                std::string err;
                try {
                    const std::string model = (rt / "content-model" / "vision_model_fp16.onnx").string(), cache = (rt / "cache").string();
                    pmml::Backend b; pmml::Backend::parse(BackendFor(rt), &b);
                    s = pmml::RawSession::create(rt.string(), b, model, {}, cache, &err);
                    if (!s && b.ep != "cpu") { pmml::Backend::parse("ort:core:cpu:0", &b); err.clear(); s = pmml::RawSession::create(rt.string(), b, model, {}, cache, &err); }
                } catch (...) { s.reset(); if (err.empty()) err = "the model's session could not be made"; }
                const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
                {
                    std::lock_guard<std::mutex> lk(g.mx);
                    if (s) { g.session = std::shared_ptr<pmml::RawSession>(std::move(s)); g.state = detail::SharedImageModel::Ready; ++g.loads; g.loadMs = ms; }
                    else { g.state = detail::SharedImageModel::Failed; g.err = err.empty() ? std::string("the model's session could not be made") : err; }
                }
                g.cv.notify_all();
            }).detach();
        } catch (...) { g.state = detail::SharedImageModel::Failed; g.err = "no thread for the model's loader"; }
    }
    // this ContentModel's thread: the process's session (waits for its build, or starts one), or the reason there is none
    std::shared_ptr<pmml::RawSession> Acquire(std::string& line, std::string& err)
    {
        using S = detail::SharedImageModel;
        auto& g = detail::Shared();
        const std::filesystem::path rt = Runtime();
        if (rt.empty()) { err = "no image model installed (Setup: the content model) or no pmml runtime"; return nullptr; }
        std::unique_lock<std::mutex> lk(g.mx);
        unsigned seen = 0;   // the build this ContentModel waited for (its failure is this one's too)
        while (!m_stop) {
            if (g.state == S::Loading) { seen = g.attempt; g.cv.wait(lk); continue; }
            if (g.state == S::Ready && g.path == rt.string()) {
                const std::string what = "content: image model " + g.session->describe();
                char ms[96];
                if (g.announced < g.loads) { g.announced = g.loads; std::snprintf(ms, sizeof(ms), ", loaded in %.0f ms (load %u in this process)", g.loadMs, g.loads); }
                else std::snprintf(ms, sizeof(ms), ", reused (loaded once in this process)");
                line = what + ms;
                return g.session;
            }
            if (g.state == S::Failed && seen == g.attempt) { err = g.err; return nullptr; }
            // nothing loaded, an earlier build failed (each new ContentModel tries again), or another runtime
            StartLoadLocked(g, rt);
            seen = g.attempt;
        }
        return nullptr;
    }
    void Loop()
    {
        auto& g = detail::Shared();
        std::shared_ptr<pmml::RawSession> s;
        {
            std::string line, err;
            s = Acquire(line, err);
            if (m_stop) return;
            if (s) m_log(line);
            else { m_log("content: image model not used (" + err + "): the hand-built cues decide"); std::lock_guard<std::mutex> lk(m_mx); m_failed = true; return; }
        }
        std::vector<float> emb(512);
        while (true) {
            std::vector<float> in; double pts;
            {
                std::unique_lock<std::mutex> lk(m_mx);
                m_cv.wait(lk, [&] { return m_stop || (m_busy && !m_in.empty()); });
                if (m_stop) return;
                in.swap(m_in); pts = m_inPts;
            }
            std::string err;
            bool ok;
            {
                std::lock_guard<std::mutex> rl(g.runMx);
                const auto t0 = std::chrono::steady_clock::now();
                ok = s->run(in.data(), { 1, 3, 224, 224 }, { emb.data() }, { emb.size() * sizeof(float) }, &err);
                m_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
            }
            if (!ok) {   // the next ContentModel builds a new session (as each made its own before)
                std::lock_guard<std::mutex> gl(g.mx);
                if (g.session == s) { g.session.reset(); g.state = detail::SharedImageModel::Idle; }
            }
            std::lock_guard<std::mutex> lk(m_mx);
            m_busy = false;
            if (!ok) { m_failed = true; m_log("content: image model failed (" + err + "): the hand-built cues decide"); return; }
            m_p = ImageDrawnProbability(emb.data()); m_pCg = ImageCgProbability(emb.data()); m_pPts = pts; m_have = true;
        }
    }
    Log m_log;
    mutable std::mutex m_mx;
    std::condition_variable m_cv;
    std::thread m_thread;
    std::vector<float> m_in;
    double m_inPts = 0, m_p = 0.5, m_pPts = 0, m_pCg = 0.5;
    bool m_busy = false, m_have = false, m_failed = false;
    std::atomic<bool> m_stop{ false };   // set under m_mx; read under m_mx or the shared state's lock
    std::atomic<double> m_ms{ -1.0 };
};

} // namespace pm
#endif

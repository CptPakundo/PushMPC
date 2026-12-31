// PushMPC: the image model behind ContentDetect's drawn-vs-not evidence (optional; every route that links pmml: the
// MPC-HC filter, the Kodi add-on, the VapourSynth plugin, the IINA bridge). CLIP ViT-B/32's image encoder (OpenAI, MIT;
// Setup fetches the pinned ONNX file into <pmml runtime>/content-model/) runs through pmml on a 224x224 thumbnail about
// once a second, on a quiet thread of its own: the caller thread only hands over the thumbnail and picks up the
// probability. Where it runs: kWays below. No model, no runtime, or a failure: the hand-built cues alone decide
// (ContentDetector without SetImageEvidence).
#pragma once
#ifndef PUSHMPC_CONTENT_MODEL
#error "the image model: this target calls pm_image_model(<target>) of pmml/pmml.cmake, or pm_no_image_model(<target>) where it does without it"
#endif
#if PUSHMPC_CONTENT_MODEL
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
#include <utility>
#include <vector>
#include "pmml/pmml.h"
#include "../../../logic/content/content_detect.h"
#include "../../../platform/os/quiet_thread.h"
#include "pushmpc/pm_data_root.h"   // pm::MlRuntimeFolder

namespace pushmpc::content {

namespace detail {
// Where the model runs, the first that starts. On Windows and Linux one quiet processor thread. DirectML computes in the
// 16 bits of the file, the processor in 32: on the card one film of twenty was judged otherwise. The same verdicts would
// need the model widened there, to twice the file's 176 MB.
inline constexpr const char* kWays[] = {
#if defined(__APPLE__)
    "ort:core:coreml:0",
#endif
    "ort:core:cpu:0",
};
// The model's session, one per process (P30). Building it takes about a second (176 MB on the CPU), and mpv makes a
// new filter on every seek: so the first ContentModel that needs it starts the build on a detached loader thread, and
// later ones (after a seek, the next file) reuse the loaded session. A ContentModel that goes away while the build runs
// does not wait for it: its own thread only waits for the loader's signal, and wakes on its stop. The loader touches
// only this state (never a ContentModel or its log); the module stays loaded for it (pmml::pinHostModule). Kept for the
// process, as pushcore keeps VideoSuperRes (engine/src/warm_state.cpp, vfxpool): it lives only in a player's process
// and does nothing between runs. Runs are one at a time (running): one session, and pmml's run wrapper keeps a counter.
struct SharedImageModel {
    std::mutex mx;                  // the fields below
    std::condition_variable cv;     // state changes (and a ContentModel's stop)
    enum State { Idle, Loading, Ready, Failed } state = Idle;
    std::string path;               // the pmml runtime the session (or the build in flight) is for
    std::shared_ptr<pmml::RawSession> session;
    std::string refused;            // why a way before the session's own is not it
    std::string err;                // Failed: why
    unsigned attempt = 0;           // builds started in this process
    unsigned loads = 0, announced = 0;   // sessions built / load lines written
    double loadMs = 0;
    bool processor = false;         // the session runs on the thread that asks (else CoreML's own do the work)
    bool running = false;           // one run at a time on the session
};
inline SharedImageModel& Shared() { static SharedImageModel* s = new SharedImageModel(); return *s; }   // never destroyed
} // namespace detail

class ContentModel {
public:
    using Log = std::function<void(const std::string&)>;
    explicit ContentModel(Log log) : m_log(std::move(log)) { m_thread = std::thread([this] { Loop(); }); }
    // never waits for the model's build (the loader runs on), nor for a whole look: the one in flight is broken off
    ~ContentModel()
    {
        { std::lock_guard<std::mutex> lk(m_mx); m_stop = true; }
        m_cv.notify_all();
        auto& g = detail::Shared();
        { std::lock_guard<std::mutex> lk(g.mx); if (m_looking) m_looking->stop(); }   // m_stop is seen by a waiter, or set before it waits
        g.cv.notify_all();
        pm::HurryThread(m_thread);
        if (m_thread.joinable()) m_thread.join();
    }
    // streaming thread: a thumbnail (ClipInput) of the frame at pts; dropped when the previous one is still running
    void Offer(std::vector<float> input, double pts)
    {
        std::lock_guard<std::mutex> lk(m_mx);
        if (m_failed) return;
        if (m_busy) { m_dropped = true; return; }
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
            return !p.empty() && fs::exists(p / "content-model" / "vision_model_fp16.onnx", ec);
        };
        const fs::path rt = pm::MlRuntimeFolder();   // the one pmml folder (a set PMML_RUNTIME is authoritative)
        return ok(rt) ? rt : fs::path();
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
                std::string refused, err;
                bool processor = false;
                try {
                    const std::string model = (rt / "content-model" / "vision_model_fp16.onnx").string(), cache = (rt / "cache").string();
                    for (const char* way : detail::kWays) {
                        pmml::Backend b; pmml::Backend::parse(way, &b);
                        processor = b.ep == "cpu";
                        if (!err.empty()) refused += (refused.empty() ? "" : "; ") + std::exchange(err, {});
                        s = pmml::RawSession::create(rt.string(), b, model, {}, cache, &err, true);
                        if (s) break;
                        err = std::string(way) + " did not start (" + err + ")";
                    }
                } catch (...) { s.reset(); if (err.empty()) err = "the model's session could not be made"; }
                const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
                {
                    std::lock_guard<std::mutex> lk(g.mx);
                    g.refused = refused; g.processor = processor;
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
                std::string what = "content: image model " + g.session->describe();
                char ms[96];
                if (g.announced < g.loads) { g.announced = g.loads; if (!g.refused.empty()) what += " [" + g.refused + "]"; std::snprintf(ms, sizeof(ms), ", loaded in %.0f ms (load %u in this process)", g.loadMs, g.loads); }
                else std::snprintf(ms, sizeof(ms), ", reused (loaded once in this process)");
                line = what + ms;
                if (g.processor) pm::QuietThread();   // this thread does the looks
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
        bool late = false;   // said once
        while (true) {
            std::vector<float> in; double pts;
            {
                std::unique_lock<std::mutex> lk(m_mx);
                m_cv.wait(lk, [&] { return m_stop || (m_busy && !m_in.empty()); });
                if (m_stop) return;
                in.swap(m_in); pts = m_inPts; m_dropped = false;   // what was dropped while the model loaded says nothing about its pace
            }
            std::string err;
            {
                std::unique_lock<std::mutex> gl(g.mx);
                g.cv.wait(gl, [&] { return m_stop || !g.running; });
                if (m_stop) return;
                g.running = true; m_looking = s.get(); m_looking->resume();   // under this lock: from here on a stop() counts, also before the run's first step
            }
            const auto t0 = std::chrono::steady_clock::now();
            const bool ok = s->run(in.data(), { 1, 3, 224, 224 }, { emb.data() }, { emb.size() * sizeof(float) }, &err);
            m_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
            {
                std::lock_guard<std::mutex> gl(g.mx);
                g.running = false; m_looking = nullptr;
                if (!ok && !m_stop && g.session == s) { g.session.reset(); g.state = detail::SharedImageModel::Idle; }   // the next ContentModel builds a new session (as each made its own before)
            }
            g.cv.notify_all();
            if (m_stop) return;
            if (ok && !late && (m_ms > kLateMs || Dropped())) {
                late = true; char what[160];
                std::snprintf(what, sizeof(what), "content: image model is slow here (a look took %.0f ms): what it says may come later than the picture it is about", m_ms.load());
                m_log(what);
            }
            std::lock_guard<std::mutex> lk(m_mx);
            m_busy = false;
            if (!ok) { m_failed = true; m_log("content: image model failed (" + err + "): the hand-built cues decide"); return; }
            m_p = ImageDrawnProbability(emb.data()); m_pCg = ImageCgProbability(emb.data()); m_pPts = pts; m_have = true;
        }
    }
    bool Dropped() const { std::lock_guard<std::mutex> lk(m_mx); return m_dropped; }
    static constexpr double kLateMs = 500;   // up to 400 ms of film no verdict of 20 stretches moved, at 600 ms 14 came at another time (12-27)
    Log m_log;
    mutable std::mutex m_mx;
    std::condition_variable m_cv;
    std::thread m_thread;
    std::vector<float> m_in;
    double m_inPts = 0, m_p = 0.5, m_pPts = 0, m_pCg = 0.5;
    bool m_busy = false, m_have = false, m_failed = false;
    bool m_dropped = false;   // a picture came while the look before it still ran
    pmml::RawSession* m_looking = nullptr;   // under the shared state's lock: the session while this one's run is in flight
    std::atomic<bool> m_stop{ false };   // set under m_mx; read under m_mx or the shared state's lock
    std::atomic<double> m_ms{ -1.0 };
};

} // namespace pm
#endif

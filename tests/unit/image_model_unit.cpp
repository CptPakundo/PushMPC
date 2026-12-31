// The image model behind ContentDetect (pushmpc/content_model.h) beside playback: one processor thread and none that spins
// after its work, the answers of a session with every thread, a look that can be broken off. Needs a runtime with the model:
// PMML_RUNTIME (ort/core, content-model/). One module (content_model) of the one test runner.
#define PUSHMPC_CONTENT_MODEL 1
#include <algorithm>
#include <atomic>
#include <cmath>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>
#include "pushmpc/content_model.h"
#include "../contract/logic_test.h"

namespace {
namespace fs = std::filesystem;
using namespace pushmpc::content;

void Env(const char* name, const std::string& v)
{
#ifdef _WIN32
    _putenv_s(name, v.c_str());
#else
    setenv(name, v.c_str(), 1);
#endif
}
double ProcessorMs()   // of the whole process
{
#ifdef _WIN32
    FILETIME a, b, k, u; GetProcessTimes(GetCurrentProcess(), &a, &b, &k, &u);
    const auto ms = [](FILETIME f) { return double((uint64_t(f.dwHighDateTime) << 32) | f.dwLowDateTime) / 1e4; };
    return ms(k) + ms(u);
#else
    return 1e3 * double(std::clock()) / CLOCKS_PER_SEC;
#endif
}
void Rest(int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }
std::vector<float> Picture(int k)   // flat areas with lines, waves, both: far apart in what the model says
{
    std::vector<uint8_t> y(640 * 360), c(640 * 180);
    for (int j = 0; j < 360; ++j) for (int i = 0; i < 640; ++i)
        y[size_t(j) * 640 + i] = uint8_t(k % 3 == 0 ? ((i + k * 9) % 90 < 3 || j % 70 < 3 ? 20 : 90 + 40 * ((i / 90 + j / 70 + k) % 4)) : 128 + (k % 3 == 1 ? 80 : 40) * std::sin((i + k) / 17.0) * std::cos(j / (9.0 + k)));
    for (int j = 0; j < 180; ++j) for (int i = 0; i < 640; ++i) c[size_t(j) * 640 + i] = uint8_t(128 + 60 * std::sin((i / 2 + 40 * k) / 50.0 + (i % 2) * j / 40.0));
    return ClipInput(y.data(), 640, c.data(), static_cast<const uint8_t*>(nullptr), 640, 640, 360, 8, true);
}
struct Looks   // a host: hands over pictures, hears the log
{
    std::mutex mx; std::string log;
    ContentModel model{ [this](const std::string& l) { std::lock_guard<std::mutex> lk(mx); log += l + "\n"; } };
    double p = -1, cg = -1;
    bool Look(int k)
    {
        model.Offer(Picture(k), k);
        for (double t; !model.Take(p, t, cg); Rest(1)) if (model.Failed()) return false;
        return true;
    }
    std::string Log() { std::lock_guard<std::mutex> lk(mx); return log; }
};
bool Has(const std::string& s, const char* what) { return s.find(what) != std::string::npos; }
constexpr const char* kSlow = "content: image model is slow here";
// a film closed in the middle of a look does not wait for the look's end: whole looks and closings in turns, the middle one of seven each. And a picture that comes while a look runs is told once
void Closing(logic_test::Counts& lt_counts_)
{
    using Clock = std::chrono::steady_clock;
    const auto since = [](Clock::time_point t) { return std::chrono::duration<double, std::milli>(Clock::now() - t).count(); };
    std::vector<double> looks, closings;
    for (int k = 0; k < 7; ++k) {
        auto a = std::make_unique<Looks>(); CHECK(a->Look(k));   // the model is there, its thread waits
        looks.push_back(a->model.LastMs());
        a->model.Offer(Picture(k + 1), k + 1); Rest(8);
        const auto t = Clock::now(); a.reset(); closings.push_back(since(t));
    }
    std::sort(looks.begin(), looks.end()); std::sort(closings.begin(), closings.end());
    std::printf("image model: a look %.0f ms, closing in the middle of one %.0f ms\n", looks[3], closings[3]);
    CHECK_MSG(closings[3] < looks[3] / 4, "closing in the middle of a look took %.0f ms, a whole look %.0f", closings[3], looks[3]);
    Looks b; CHECK(b.Look(0)); CHECK_MSG(b.model.LastMs() > 500 || !Has(b.Log(), kSlow), "%s", b.Log().c_str());
    for (int k = 1, more = 2; k < 40 && more; ++k) { b.model.Offer(Picture(k), k); Rest(8); CHECK(b.Look(k)); more -= Has(b.Log(), kSlow); }   // the second picture comes too early and is dropped
    const std::string log = b.Log(); const size_t at = log.find(kSlow);
    CHECK_MSG(at != std::string::npos && log.find(kSlow, at + 1) == std::string::npos, "said once: %s", log.c_str());
}
}  // namespace

// The runner takes the modules by name: this one comes before flowRun, since its row with the DirectML build alone needs a process without ort/core. It goes red by itself if the order breaks
LOGIC_MODULE(content_model) {
    const std::string rt = pm_env_str("PMML_RUNTIME");
    const fs::path box = pm::stored::Path(rt), model = box / "content-model" / "vision_model_fp16.onnx";
    std::error_code ec;
    if (rt.empty() || !fs::exists(model, ec) || !fs::exists(box / "ort" / "core", ec)) { logic_test::Skip(lt_counts_, "PMML_RUNTIME names no runtime with ort/core and content-model"); return; }
#ifdef _WIN32
    if (fs::exists(box / "ort" / "directml", ec)) {   // first, before ort/core is in the process: a PC with the model and only the ONNX Runtime with DirectML, as installs before 1.0 had it
        const fs::path only = fs::temp_directory_path() / ("pmml_unit_model_" + std::to_string(GetCurrentProcessId()));
        fs::create_directories(only / "ort" / "directml", ec); fs::create_directories(only / "content-model", ec);
        std::ofstream(only / "ort" / "directml" / "onnxruntime.dll");   // the mark of a runtime folder; the files are the box's, by the override
        fs::create_hard_link(model, only / "content-model" / model.filename(), ec);
        if (ec) fs::copy_file(model, only / "content-model" / model.filename(), ec);
        Env("PMML_RUNTIME", pm::stored::Text(only)); Env("PUSHMPC_DMLVFG_RUNTIME", pm::stored::Text(box / "ort" / "directml"));
        {
            Looks a; CHECK(!a.Look(0));
            CHECK_MSG(Has(a.Log(), "content: image model not used (ort:core:cpu:0 did not start (no ONNX Runtime 'core' installed") && Has(a.Log(), ": the hand-built cues decide"), "%s", a.Log().c_str());
        }
        Env("PMML_RUNTIME", rt); Env("PUSHMPC_DMLVFG_RUNTIME", "");
        fs::remove_all(only, ec);
    }
#endif
    {
        Looks a; CHECK_MSG(a.Look(0), "no answer: %s", a.Log().c_str());
        Rest(300);
#ifndef __APPLE__   // there CoreML takes it
        double run = 0; const double t0 = ProcessorMs();
        for (int k = 1; k <= 5; ++k) { CHECK(a.Look(k)); run += a.model.LastMs(); Rest(300); }
        const double used = ProcessorMs() - t0;
        std::printf("image model: %.1f ms a look, %.1f ms of processor\n", run / 5, used / 5);
        CHECK_MSG(used < run * 1.3 + 5 * 30, "5 looks of %.0f ms in all took %.0f ms of processor: one thread, and none that spins after its work", run, used);
#endif
        Looks b; CHECK(b.Look(1)); CHECK_MSG(Has(a.Log(), ", loaded in ") && Has(b.Log(), ", reused"), "%s%s", a.Log().c_str(), b.Log().c_str());
    }
    std::string err;
    const auto open = [&](bool beside) { pmml::Backend b; pmml::Backend::parse("ort:core:cpu:0", &b); return pmml::RawSession::create(rt, b, pm::stored::Text(model), {}, "", &err, beside); };
    const auto ask = [&](pmml::RawSession& s, int k, double& p, double& cg) {
        std::vector<float> e(512); const auto in = Picture(k);
        if (!s.run(in.data(), { 1, 3, 224, 224 }, { e.data() }, { e.size() * sizeof(float) }, &err)) return false;
        p = ImageDrawnProbability(e.data()); cg = ImageCgProbability(e.data()); return true;
    };
    const auto one = open(true), all = open(false); CHECK_MSG(one && all, "%s", err.c_str());
    if (!one || !all) return;
    double p = 0, cg = 0, most = 0;
    for (int k = 0; k < 6; ++k) { double q = 0, qcg = 0; CHECK_MSG(ask(*one, k, p, cg) && ask(*all, k, q, qcg), "%s", err.c_str()); most = std::max({ most, std::fabs(p - q), std::fabs(cg - qcg) }); }
    CHECK_MSG(most <= 0.001, "one thread answers as all of them do: the largest difference is %.5f", most);
    // a look that is broken off gives no answer; the next one, also after a stop that came too late, is whole
    std::atomic<bool> done{ false }; bool whole = true;
    std::thread look([&] { whole = ask(*one, 0, p, cg); done = true; });
    while (!done) one->stop();
    look.join();
    CHECK(!whole); one->resume(); CHECK_MSG(ask(*one, 0, p, cg), "a run after a broken off one: %s", err.c_str());
    one->stop(); CHECK_MSG(!ask(*one, 0, p, cg), "a stop between the look's announcement and its first step was lost");
    one->resume(); CHECK_MSG(ask(*one, 0, p, cg), "a run after a stop that came too late: %s", err.c_str());
    Closing(lt_counts_);
}

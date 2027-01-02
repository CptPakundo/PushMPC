// See network.h.
#include "network.h"
#include <cmath>
#include <cstring>
#include <fstream>
#include "../../base/clock.h"
#include "../../base/sha256.h"
#include "../../base/utf8.h"

namespace pm::ahead {
namespace {
constexpr int kFloat = 1, kSteps = 8, kStepBits = 5, kColours = kSteps * kSteps * kSteps, kThree = 3;   // ONNX's number of a float; the network is told how often each of 8 x 8 x 8 colours is in a picture
std::vector<uint8_t> BytesOf(const std::filesystem::path& p) { std::ifstream in(p, std::ios::binary); return { std::istreambuf_iterator<char>(in), {} }; }
}  // namespace

std::string NameOf(const std::filesystem::path& model)
{
    const auto b = BytesOf(model); Sha256 s; s.Update(b.data(), b.size());
    return b.empty() ? std::string() : s.HexUpper() + "-" + std::to_string(kWindow) + "-" + std::to_string(kContext);
}

Network::Network(std::filesystem::path runtime, std::filesystem::path model, uint64_t card, std::function<void()> told)
    : runtime_(std::move(runtime)), model_(std::move(model)), told_(std::move(told)), card_(pmml::dmlDevice(card)),
      in_{ { "frames", kFloat, { 1, kWindow, kSmallY, kSmallX, kThree }, std::vector<uint8_t>(size_t(kWindow * kSmallBytes) * sizeof(float)) },
           { "hist", kFloat, { 1, kWindow, kColours }, std::vector<uint8_t>(size_t(kWindow * kColours) * sizeof(float)) } },
      thread_([this] { Work(); }) {}

Network::~Network()
{
    { std::lock_guard lock(m_); end_ = true; }
    wake_.notify_all();
    thread_.join();
}

bool Network::Load(bool card, std::string& why)
{
    if (sessions_[card]) return true;
    if (card && card_ < 0) { why = "no graphics card for it"; return false; }
    const auto graph = BytesOf(model_);
    if (graph.empty()) { why = "the network's file is not there"; return false; }
    pmml::Backend on{ "ort", "directml", card ? "dml" : "cpu", card ? card_ : 0 };
    sessions_[card] = pmml::GraphSession::create(stored::Text(runtime_), on, graph, {}, &why, true);
    return sessions_[card] != nullptr;
}

void Network::Ask(const Windows::Window& w, bool card)
{
    auto* const pictures = reinterpret_cast<float*>(in_[0].data.data()); auto* const colours = reinterpret_cast<float*>(in_[1].data.data());
    std::fill_n(colours, size_t(kWindow * kColours), 0.0f);
    for (size_t t = 0; t < w.size(); ++t) {
        const auto& p = w[t]->rgb; float* const of = colours + t * size_t(kColours);
        for (size_t i = 0; i < p.size(); ++i) pictures[t * p.size() + i] = float(p[i]);
        for (size_t i = 0; i < p.size(); i += size_t(kThree)) ++of[size_t(((p[i] >> kStepBits) * kSteps + (p[i + 1] >> kStepBits)) * kSteps + (p[i + 2] >> kStepBits))];
        float sum = 0;
        for (int k = 0; k < kColours; ++k) sum += of[k] * of[k];
        for (int k = 0; k < kColours; ++k) of[k] /= std::sqrt(sum);
    }
    { std::lock_guard lock(m_); asked_ = true; onCard_ = card; }
    wake_.notify_all();
}

bool Network::Answer(Ran& out)
{
    std::lock_guard lock(m_);
    if (!done_) return false;
    done_ = false; out = ran_;
    return true;
}

bool Network::Run(bool card, Ran& out, std::string& why)
{
    if (!Load(card, why)) return false;
    const double from = MonoMs();
    if (!sessions_[card]->run(in_, &out_, &why)) { sessions_[card].reset(); return false; }
    out.ms = MonoMs() - from;
    const size_t each = out_.empty() ? 0 : out_[0].data.size() / (sizeof(float) * size_t(kWindow));   // two a picture: the last of its shot; within a change of shots, which nobody asks for here
    if (!each) { why = "the network gave no answer"; return false; }
    for (size_t t = 0; t < size_t(kWindow); ++t) std::memcpy(&out.scores[t], out_[0].data.data() + t * each * sizeof(float), sizeof(float));
    return true;
}

void Network::Work()
{
    Ran first; std::string why;
    bool ok = card_ >= 0 && Run(true, first, why);   // compiles its shaders, on an empty window: no film waits for that later
    if (!ok) { std::string other; const bool had = card_ >= 0; { std::lock_guard lock(m_); card_ = -1; } ok = Run(false, first, other); why = had ? why + "; " + other : other; }
    { std::lock_guard lock(m_); is_ = ok ? Is::Ready : Is::Failed; why_ = why; }
    told_();
    for (;;) {
        bool card;
        { std::unique_lock lock(m_); wake_.wait(lock, [&] { return end_ || asked_; }); if (end_) return; asked_ = false; card = onCard_; }
        Ran r; r.card = card; why.clear();
        r.failed = !Run(card, r, why);
        { std::lock_guard lock(m_); ran_ = r; done_ = true; if (r.failed) why_ = why; }
        told_();
    }
}

}  // namespace pm::ahead

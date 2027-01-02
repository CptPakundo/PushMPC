// engines/ahead/network.h: the network that says of each picture how sure it is the last one of its shot (TransNetV2), on the graphics card (DirectML) or on the processor, through the product's one
// way to run a model (pmml). It is loaded, warmed up and asked on a thread of its own, one window at a time.
#pragma once
#include <condition_variable>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include "../../logic/picture/ahead_read.h"
#include "../../pmml/include/pmml/pmml.h"

namespace pm::ahead {

class Network {
public:
    enum class Is { Loading, Ready, Failed };
    // card: the LUID of the player's graphics card; told: something changed (any thread)
    Network(std::filesystem::path runtime, std::filesystem::path model, uint64_t card, std::function<void()> told);
    ~Network();
    Is State() const { std::lock_guard lock(m_); return is_; }
    bool HasCard() const { std::lock_guard lock(m_); return card_ >= 0; }   // once it is Ready
    std::string Why() const { std::lock_guard lock(m_); return why_; }
    void Ask(const Windows::Window& w, bool card);
    bool Answer(Ran& out);

private:
    void Work();
    bool Load(bool card, std::string& why);
    bool Run(bool card, Ran& out, std::string& why);
    const std::filesystem::path runtime_, model_;
    const std::function<void()> told_;
    mutable std::mutex m_; std::condition_variable wake_;
    Is is_ = Is::Loading; std::string why_;
    int card_ = -1;
    bool asked_ = false, onCard_ = false, done_ = false, end_ = false;
    Ran ran_;
    std::vector<uint8_t> bytes_;
    std::unique_ptr<pmml::GraphSession> sessions_[2];   // the processor's, the card's
    std::vector<pmml::GraphTensor> in_, out_;
    std::thread thread_;
};
std::string NameOf(const std::filesystem::path& model);   // tells this network, and the way it is asked, from every other

}  // namespace pm::ahead

// SPDX-License-Identifier: GPL-3.0-or-later
// engines/gpu/gpu_pairs.h: which pairs of a film's pictures the Vulkan engine searches motion for, and when: the one rule of every host that feeds it a film
// (gpu_backend.h; mpv's vulkan_backend.cpp and vulkan_host_backend.cpp). A pair is started as soon as its second picture is here where pictures are added between the
// two, and at no other. One whose count is 1 can still be asked for: a repeat before it has a count of its own, and its made picture lies in this pair. It is made then.
#pragma once
#include <cstdint>
#include <map>
#include <string>
#include <utility>
#include "gpu_engine.h"

namespace pmvs::gpu {

struct PairInfo { int id = -1; int cut = 0; bool pending = false; };   // cut: DecideCut, DecidePair. pending: the card works on it, or its answer was not read yet

class Pairs {
public:
    using Slots = std::map<int64_t, int>;   // a distinct picture's slot in the engine
    Pairs(Engine& engine, const Slots& slots) : m_engine(engine), m_slots(slots) {}

    // d1 is here, the distinct picture after d0 (-1: none before it); k: the count of the pair that ends at it
    bool Came(int64_t d0, int64_t d1, int k, std::string& err) { return d0 < 0 || k <= 1 || Start(d0, d1, err); }
    bool Began(int64_t d0, int64_t d1) const { return m_pairs.count({ d0, d1 }) != 0; }
    // the pair an output needs. decide(stats, info): once, when its motion is read: info.cut, and what the host keeps of it; false = an error
    template <class Decide> bool For(int64_t d0, int64_t d1, PairInfo& out, std::string& err, Decide&& decide)
    {
        if (!Start(d0, d1, err)) return false;
        PairInfo& is = m_pairs[{ d0, d1 }];
        if (is.pending) {
            PairStats st; PairInfo read{ is.id };
            if (!m_engine.EstimateEnd(is.id, st, err) || !decide(st, read)) return false;
            is = read;
        }
        out = is;
        return true;
    }
    // the pairs before the first picture an output can still need go, but for the last one: the next one's temporal predictor
    void Prune(int64_t front) { Release([&](const auto& p) { return p.first.first < front && p.second.id != m_last; }); }
    bool Uses(int64_t picture) const { for (const auto& p : m_pairs) if (p.first.first == picture || p.first.second == picture) return true; return false; }
    void Drop() { Release([](const auto&) { return true; }); m_last = -1; m_lastKey = { -1, -1 }; }

private:
    using Key = std::pair<int64_t, int64_t>;
    bool Start(int64_t d0, int64_t d1, std::string& err)
    {
        if (Began(d0, d1)) return true;
        const auto a = m_slots.find(d0), b = m_slots.find(d1);
        if (a == m_slots.end() || b == m_slots.end()) { err = "Vulkan engine: a picture of the pair is gone"; return false; }
        const int id = m_engine.EstimateBegin(a->second, b->second, m_lastKey.second == d0 ? m_last : -1, err);
        if (id < 0) return false;
        m_lastKey = { d0, d1 }; m_last = id;
        m_pairs[m_lastKey] = { id, 0, true };
        return true;
    }
    template <class Goes> void Release(Goes&& goes) { for (auto it = m_pairs.begin(); it != m_pairs.end();) if (goes(*it)) { m_engine.ReleasePair(it->second.id); it = m_pairs.erase(it); } else ++it; }

    Engine& m_engine; const Slots& m_slots;
    std::map<Key, PairInfo> m_pairs;   // (d0, d1)
    int m_last = -1; Key m_lastKey{ -1, -1 };
};

}  // namespace pmvs::gpu

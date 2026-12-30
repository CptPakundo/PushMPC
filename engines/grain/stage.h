// engines/grain/stage.h: grain removal in front of an engine whose pictures lie in normal memory (machine learning, NVIDIA's on Linux, Apple's): pictures go in as they
// come, and each goes on to the engine when the one after it is here: with its luma cleaned, or as it came. So everything is one picture later (later()), once, in this
// one place; the engine behind sees nothing of it but the pictures. P: what the host needs to hand its picture on (its planes, number, date).
//   What a picture lost goes with it (Item::back). Where the finished pictures lie in normal memory too, the host hands each one with its time to front.lays() (back.h), and it gets its grain again.
//   A picture nothing follows (the end, or a seek after it) goes on as it came. What the engine has no room for waits here, in order.
// No device and no system in it. Contract: tests/contract/grain_stage.cpp. What opens it: engines/gpu/grain_front.h.
#pragma once
#include <cstddef>
#include <cstdint>
#include <deque>
#include <optional>
#include <utility>
#include <vector>
#include "front.h"

namespace pm::grain {

enum class Took { Yes, Busy, Failed };   // an engine's answer to a picture

template <class P> class Stage {
public:
    struct Item { P picture; int64_t at = kNoTime; std::vector<uint8_t> clean = {}; Back back = {}; };   // at: its time in the film; clean: its luma without grain, rows as long as pitch(); empty: it goes on as it came; back: what it gets back
    StreamFront front;                                        // opened by the host before the first picture
    void size(uint32_t w, uint32_t h, const Storage& st) { row_ = size_t(w) * SampleBytes(st); rows_ = h; }

    int later() const { return front.later(); }
    size_t pitch() const { return row_; }
    bool behind() const { return !ready_.empty(); }           // pictures the engine has not taken yet: hand them on before the next one comes
    // the pictures the host still has to keep, oldest first
    template <class F> void each(F&& f) const { for (const Item& i : ready_) f(i.picture); if (waits_) f(waits_->picture); }

    void come(P picture, Raw luma, bool restart, int64_t at)  // luma: readable during the call. restart: it does not follow the one before
    {
        restart = std::exchange(fresh_, false) || restart;
        const auto before = front.next({ luma, restart });
        if (waits_ && !restart && before == Front::Before::Cleaned) {
            waits_->clean = std::exchange(spare_, {}); waits_->clean.resize(row_ * rows_);
            if (!front.cleaned({ waits_->clean.data(), row_ })) waits_->clean.clear(); else waits_->back = front.back();
        }
        end(); waits_ = Item{ std::move(picture), at };
    }
    void end() { if (waits_) ready_.push_back(*std::exchange(waits_, {})); }   // nothing follows the newest picture
    void drop() { waits_.reset(); ready_.clear(); told_ = false; fresh_ = true; }   // a seek: none of them is wanted any more
    template <class F> bool give(F&& engine)                  // Took engine(Item&), which may take its picture and its clean luma for its own. False: it failed, and that picture is gone
    {
        while (!ready_.empty()) {
            Item& next = ready_.front(); if (LaysBack* const l = front.lays(); l && !std::exchange(told_, true)) l->film(next.at, next.back);
            const Took took = engine(next);
            if (took == Took::Busy) return true;
            told_ = false; spare_ = std::move(ready_.front().clean); ready_.pop_front();
            if (took == Took::Failed) return false;
        }
        return true;
    }

private:
    size_t row_ = 0; uint32_t rows_ = 0; bool fresh_ = true, told_ = false;   // told_: the oldest of ready_ is known to who lays grain
    std::optional<Item> waits_; std::deque<Item> ready_; std::vector<uint8_t> spare_;
};

}  // namespace pm::grain

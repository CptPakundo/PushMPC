// engines/grain/front.h: grain removal for every engine but the Direct3D one: in front of an engine, luma pictures go in as they lie in memory and the one before
// each comes back without its grain; inside the Vulkan engine (engines/gpu/gpu_engine_grain.cpp) they lie on the card already. Here is what is the same everywhere:
// which picture is the centre, what work it needs, the scene's levels (the meter's feed, feed.h) and which scene they belong to. What takes the grain out is a
// Remover: a graphics card's (engines/gpu/gpu_grain.h) or the processor's (engines/portable/portable_grain.h). Luma alone: the caller keeps its pictures, their colour and
// their times, and is one picture late.
// No device and no system in it. Contract: tests/contract/grain_front.cpp.
#pragma once
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>
#include "../../logic/picture/grain_plan.h"
#include "feed.h"
#include "wish.h"

namespace pm::grain {

// Runs the plan. One thread calls it. False from take or shown: it cannot any more, and why() says it.
struct Remover {
    static constexpr int kPlaces = 3;   // the raw pictures a centre needs
    struct Centre { std::array<int, kPlaces> places; MergeConsts merge; Work work; };   // where the pictures before, at and after it lie
    virtual ~Remover() = default;
    virtual bool take(int place, Raw picture, const Centre* centre) = 0;   // copies the picture to its place and starts the centre (null: none yet); waits for neither
    virtual bool shown(Shown to) = 0;            // the picture of the centre started last, waited for
    virtual bool counted(CutWords& words) = 0;   // the newest counts that are there and were not given yet; never waits. False: none
    virtual void restart() = 0;                  // the counts begin at 0, and no older ones are given
    virtual const std::string& why() const = 0;
    virtual double ms() const { return 0; }      // what a centre takes there, the median of the last ones; 0: not timed
    virtual const char* where() const { return ""; }   // what does it, for the log and the status, where that is not the graphics card
    virtual pushmpc::grainmeter::Buffers* tiles() { return nullptr; }   // who copies the meter's pieces out of the picture taken last; null: it lies in normal memory, the front does
};

// a stored sample of 2 bytes as the meter takes it: a 10-bit code
inline uint16_t MeterCode(const Storage& st, uint16_t v) { return uint16_t(std::min(float(v >> st.shift) * st.toCode + 0.5f, float(kP010.top))); }

// the meter's buffers where the pictures lie in normal memory: copied at once, 8 bit as it is, the others as 10-bit codes
class MemoryTiles final : public pushmpc::grainmeter::Buffers {
public:
    using Sample = pushmpc::grainmeter::Sample;
    explicit MemoryTiles(const Storage& store) : st(store) {}
    Raw picture{};   // the one at hand
    Sample sample() const { return SampleBytes(st) == sizeof(uint16_t) ? Sample::U16Codes : Sample::NV12; }
    bool Make(const pushmpc::grainmeter::Layout& l, int count) override
    {
        row_ = size_t(l.BufferW()) * SampleBytes(st); own_.assign(size_t(count), std::vector<uint8_t>(row_ * size_t(l.BufferH()))); return true;
    }
    void Copy(int buffer, const pushmpc::grainmeter::Box* boxes, int n) override
    {
        const size_t bytes = SampleBytes(st);
        for (const auto* b = boxes; b != boxes + n; ++b) for (int y = 0; y < b->h; ++y) {
            const uint8_t* from = static_cast<const uint8_t*>(picture.data) + size_t(b->y + y) * picture.pitch + size_t(b->x) * bytes;
            uint8_t* to = own_[size_t(buffer)].data() + size_t(b->toY + y) * row_ + size_t(b->toX) * bytes;
            if (bytes == 1) { std::memcpy(to, from, size_t(b->w)); continue; }
            for (int x = 0; x < b->w; ++x) { uint16_t v; std::memcpy(&v, from + size_t(x) * bytes, bytes); v = MeterCode(st, v); std::memcpy(to + size_t(x) * bytes, &v, bytes); }
        }
    }
    Back Open(int buffer, const uint8_t*& data, size_t& pitch) override { data = own_[size_t(buffer)].data(); pitch = row_; return Back::Open; }
    void Close(int) override {}

private:
    Storage st; size_t row_ = 0; std::vector<std::vector<uint8_t>> own_;
};

class Front {
public:
    struct In { Raw luma{}; bool restart = false; uint64_t guardCuts = 0; };   // restart: it does not follow the one before (a seek); the cuts the engine's own guard has counted
    // the picture before the one that came in: there is none; it goes out as it came; cleaned() has it without its grain
    enum class Before { None, AsIs, Cleaned };
    // log: the meter's lines, also from its thread; onStart runs first on that thread (its priority)
    Front(uint32_t w, uint32_t h, const Storage& store, std::unique_ptr<Remover> remover, pushmpc::grainmeter::Worker::Log log, std::function<void()> onStart = {})
        : w_(w), h_(h), st(store), remover_(std::move(remover)), tiles_(store), feed_(remover_->tiles() ? *remover_->tiles() : tiles_, std::move(log), std::move(onStart)) {}
    void strength(double setting) { strength_ = setting; }                                          // the user's, from the next picture on
    void pin(const double (&sd)[kBands]) { pinned_ = true; std::copy_n(sd, kBands, pin_); }         // a test's strengths as they are, instead of the meter's levels

    // A picture comes in (no luma: the Remover has it). What it says of the one before holds until the next call. The last picture, and the last before a restart, have none after them: the caller
    // lets them out as they came
    Before next(const In& in)
    {
        if (in.restart) count_ = 0;
        const uint64_t n = count_++; const Before plain = n ? Before::AsIs : Before::None;
        if (off()) return plain;
        if (!n) { remover_->restart(); starts_ = levelStarts_ = 0; }
        Remover::Centre c{}; const bool whole = n >= 2; if (whole) c = centre(n);
        if (!remover_->take(int(n % Remover::kPlaces), in.luma, whole ? &c : nullptr)) { broken_ = true; return plain; }
        levelStarts_ = starts_;   // the levels read for the next centre are those of the scene counted now
        if (!pinned_) { tiles_.picture = in.luma; feed_.Next({int(w_), int(h_), tiles_.sample(), in.restart, in.guardCuts}); tiles_.picture = {}; }
        return whole && c.work == Work::Merge ? Before::Cleaned : plain;
    }
    // after Before::Cleaned: the picture's luma, waited for. False: it goes out as it came, and grain removal is off
    bool cleaned(Shown to) { broken_ = broken_ || !remover_->shown(to); return !broken_; }
    bool off() const { return broken_; }                          // it could not go on; why() says it
    const std::string& why() const { return remover_->why(); }
    double ms() const { return remover_->ms(); }
    std::string on() const { const std::string where = remover_->where(); return where.empty() ? "" : ", on " + where; }
    bool noLevels() const { return !pinned_ && feed_.NoLevels(); }   // any thread: the scene has no measured grain, its pictures stay as they are

private:
    Remover::Centre centre(uint64_t n)
    {
        double level[kBands] = {}, sd[kBands]; if (pinned_) std::copy_n(pin_, kBands, level); else feed_.Levels(level);
        MergeStrength(level, strength_, pinned_, sd);
        CutWords words; if (remover_->counted(words) && words.starts > starts_) { feed_.MergeCuts(words.starts - starts_); starts_ = words.starts; }
        auto place = [](uint64_t k) { return int(k % Remover::kPlaces); };
        Remover::Centre c{{place(n - 2), place(n - 1), place(n)}, MakeMergeConsts(sd, w_, h_, st), std::any_of(sd, sd + kBands, [](double v) { return v != 0; }) ? Work::Merge : Work::Quiet};
        c.merge.epHost = levelStarts_; c.merge.epOn = !pinned_; return c;   // a scene the card has counted and the levels do not know yet goes out as it came
    }

    uint32_t w_, h_; Storage st; std::unique_ptr<Remover> remover_;
    MemoryTiles tiles_; pushmpc::grainmeter::Feed feed_;   // in this order: the feed closes its buffers when it goes
    double strength_ = kStrengthDefault, pin_[kBands] = {}; bool pinned_ = false, broken_ = false;
    uint64_t count_ = 0; uint32_t starts_ = 0, levelStarts_ = 0;   // pictures since the restart; scene starts read back, and those the levels belong to
};

// The front as a stream has it: opened by its wish or off with the reason, and what is said of it. No front: nothing waits and nothing is taken out
class StreamFront {
public:
    using Card = std::function<std::unique_ptr<Remover>(std::string& why)>;
    void open(uint32_t w, uint32_t h, const Storage& store, Wish wish, const Card& card, std::function<void()> onStart = {})
    {
        *this = {}; wish_ = std::move(wish);
        if (!wish_.on) return;
        if (!wish_.levels && !pushmpc::grainmeter::LayoutOf(int(w), int(h), pushmpc::grainmeter::Sample::U16Codes).Measured()) {
            why_ = "the grain of a picture of " + std::to_string(w) + "x" + std::to_string(h) + " cannot be measured"; return; }
        auto remover = card(why_); if (!remover) return;
        front_ = std::make_unique<Front>(w, h, store, std::move(remover), [say = wish_.detail](const std::string& line) { if (say) say(line); }, std::move(onStart));
        front_->strength(wish_.strength);
        if (wish_.levels) { double sd[kBands]; std::copy(wish_.levels->begin(), wish_.levels->end(), sd); front_->pin(sd); }
    }
    int later() const { return front_ ? 1 : 0; }   // how many pictures later everything comes, for good: also once it could not go on
    Front::Before next(const Front::In& in)
    {
        const auto before = front_->next(in);
        if (wish_.log && front_->off() && !std::exchange(saidOff_, true)) wish_.log("grain removal: off from here on, " + front_->why());
        if (wish_.log && front_->noLevels() && !std::exchange(saidBare_, true)) wish_.log("grain removal: no grain levels measured, the grain stays");
        return before;
    }
    bool cleaned(Shown to) { return front_->cleaned(to); }
    const std::string& why() const { return front_ ? front_->why() : why_; }
    const Wish& wish() const { return wish_; }
    std::string line() const   // for the log and the status
    {
        if (!wish_.on) return "grain removal: off";
        if (!front_ || front_->off()) return "grain removal: off, " + why();
        const double ms = front_->ms();
        return pm::Fmt("grain removal: on, strength %.2f", StrengthOf(wish_.strength)) + front_->on() + (ms > 0 ? pm::Fmt(", %.2f ms a picture", ms) : "");
    }

private:
    Wish wish_; std::string why_; std::unique_ptr<Front> front_; bool saidOff_ = false, saidBare_ = false;
};

}  // namespace pm::grain

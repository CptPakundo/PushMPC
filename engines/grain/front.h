// engines/grain/front.h: grain removal for every engine but the Direct3D one: in front of an engine, luma pictures go in as they lie in memory and the one before
// each comes back without its grain; inside the Vulkan engine (engines/gpu/gpu_engine_grain.cpp) they lie on the card already. Here is what is the same everywhere:
// which picture is the centre, what work it needs and the film's levels (the meter's feed, feed.h). What takes the grain out is a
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
#include "../../logic/settings/settings_table.h"   // the setting's name
#include "back.h"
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
    virtual bool took(ShareWords&) { return false; }   // what went of the grain of the picture shown() gave last, where the plan counts it. False: nobody knows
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
    struct In { Raw luma{}; bool restart = false, other = false; };   // restart: it does not follow the one before (a seek); other: it may be of another film
    // the picture before the one that came in: there is none; it goes out as it came; cleaned() has it without its grain
    enum class Before { None, AsIs, Cleaned };
    // log: the meter's lines, also from its thread; onStart runs first on that thread (its priority)
    Front(uint32_t w, uint32_t h, const Storage& store, std::unique_ptr<Remover> remover, pushmpc::grainmeter::Worker::Log log, std::function<void()> onStart = {})
        : w_(w), h_(h), st(store), remover_(std::move(remover)), tiles_(store), feed_(remover_->tiles() ? *remover_->tiles() : tiles_, std::move(log), std::move(onStart)) {}
    void strength(double setting) { strength_ = setting; }                                          // the user's, from the next picture on
    void pin(const double (&sd)[kBands], double across = 0, double down = 0) { pinned_ = true; std::copy_n(sd, kBands, pin_); pinLikes_.across1 = across; pinLikes_.down1 = down; }   // a test's strengths as they are, instead of the meter's levels, and its grain's likeness

    // A picture comes in (no luma: the Remover has it). What it says of the one before holds until the next call. The last picture, and the last before a restart, have none after them: the caller
    // lets them out as they came
    Before next(const In& in)
    {
        if (in.restart) count_ = 0;
        const uint64_t n = count_++; const Before plain = n ? Before::AsIs : Before::None;
        if (off()) return plain;
        Remover::Centre c{}; const bool whole = n >= 2; if (whole) c = centre(n);
        if (!remover_->take(int(n % Remover::kPlaces), in.luma, whole ? &c : nullptr)) { broken_ = true; return plain; }
        if (!pinned_) { tiles_.picture = in.luma; feed_.Next({int(w_), int(h_), tiles_.sample(), in.restart, in.other}); tiles_.picture = {}; }
        return whole && c.work == Work::Merge ? Before::Cleaned : plain;
    }
    // after Before::Cleaned: the picture's luma, waited for. False: it goes out as it came, and grain removal is off
    bool cleaned(Shown to) { broken_ = broken_ || !remover_->shown(to); return !broken_; }
    // what that picture lost, for who puts it back: but for its count (lost), and with it (back)
    const Lost& lost() const { return lost_; }
    Back back() { ShareWords s; return remover_->took(s) ? lost_.with(s) : Back{}; }
    bool off() const { return broken_; }                          // it could not go on; why() says it
    bool takes(const Raw& p) const { return !p.data || (p.w == w_ && p.h == h_); }   // no luma: the Remover has the picture
    std::string size() const { return std::to_string(w_) + "x" + std::to_string(h_); }
    const std::string& why() const { return remover_->why(); }
    double ms() const { return remover_->ms(); }
    std::string on() const { const std::string where = remover_->where(); return where.empty() ? "" : ", on " + where; }
    using Word = pushmpc::grainmeter::Film::Word;
    Word knows() const { return pinned_ ? Word::Grain : feed_.Knows(); }   // any thread: what is known of the film's grain; but for Grain its pictures stay as they are

private:
    Remover::Centre centre(uint64_t n)
    {
        double level[kBands], sd[kBands]; pushmpc::grainmeter::ref::Likes likes = pinLikes_; if (pinned_) std::copy_n(pin_, kBands, level); else { const auto film = feed_.Now(); std::copy_n(film.level, kBands, level); likes = film.likes; }
        MergeStrength(level, strength_, pinned_, sd);
        lost_ = { {}, st.toCode, { {}, likes.across1, likes.down1, w_, h_ } }; std::copy_n(sd, kBands, lost_.sD);
        auto place = [](uint64_t k) { return int(k % Remover::kPlaces); };
        return {{place(n - 2), place(n - 1), place(n)}, MakeMergeConsts(sd, w_, h_, st), std::any_of(sd, sd + kBands, [](double v) { return v != 0; }) ? Work::Merge : Work::Quiet};
    }

    uint32_t w_, h_; Storage st; std::unique_ptr<Remover> remover_;
    MemoryTiles tiles_; pushmpc::grainmeter::Feed feed_;   // in this order: the feed closes its buffers when it goes
    double strength_ = kStrengthDefault, pin_[kBands] = {}; bool pinned_ = false, broken_ = false; pushmpc::grainmeter::ref::Likes pinLikes_; Lost lost_;
    uint64_t count_ = 0;   // pictures since the restart
};

// The front as a stream has it: opened by its wish or off with the reason, and what is said of it. No front: nothing waits and nothing is taken out
class StreamFront {
public:
    using Card = std::function<std::unique_ptr<Remover>(std::string& why)>;
    void open(uint32_t w, uint32_t h, const Storage& store, Wish wish, const Card& card, std::function<void()> onStart = {})
    {
        *this = {}; wish_ = std::move(wish);
        if (!wish_.on) return lack({});
        if (const Why no = never(wish_, w, h, why_); *no.kind) return lack(no);
        auto remover = card(why_); if (!remover) return lack({ "other" });
        front_ = std::make_unique<Front>(w, h, store, std::move(remover), [say = wish_.detail](const std::string& line) { if (say) say(line); }, std::move(onStart));
        front_->strength(wish_.strength);
        if (wish_.levels) { double sd[kBands]; std::copy(wish_.levels->begin(), wish_.levels->end(), sd); front_->pin(sd, wish_.across, wish_.down); }
        lack({});
    }
    // why it does not run, as the app hears it (logic/status/lack.h); the opener knows more of it than this. none: it runs, or nobody asked for it
    struct Why { const char* kind = ""; double takes = 0, left = 0; };
    // off whoever could take it out: the host cannot give a picture for it, or one is too small for the meter
    static Why never(const Wish& wish, uint32_t w, uint32_t h, std::string& why)
    {
        if (*wish.cannot.kind) { why = wish.cannot.why; return { wish.cannot.kind }; }
        if (wish.levels || pushmpc::grainmeter::LayoutOf(int(w), int(h), pushmpc::grainmeter::Sample::U16Codes).Measured()) return {};
        why = "the grain of a picture of " + std::to_string(w) + "x" + std::to_string(h) + " cannot be measured"; return { "size", double(w), double(h) };
    }
    static pm::live::Lack LackFor(Why w) { return { kRow, w.kind, w.takes, w.left }; }
    void lack(Why w) { lack_ = LackFor(w); if (wish_.lacks) wish_.lacks(lack_); }
    const pm::live::Lack& lack() const { return lack_; }
    // what lays the grain again over the stream's finished pictures (none: an engine behind this does it from what back() says), or why nobody does
    void putBack(std::unique_ptr<LaysBack> lays, std::string whyNot) { lays_ = std::move(lays); notBack_ = std::move(whyNot); }
    bool putsBack() const { return front_ && wish_.back && notBack_.empty(); }
    const std::string& notBack() const { return notBack_; }   // why nobody does
    Back back() { return putsBack() ? front_->back() : Back{}; }   // after cleaned(): what that picture gets back
    const Lost& lost() const { return front_->lost(); }
    LaysBack* lays() const { return lays_.get(); }
    int later() const { return front_ ? 1 : 0; }   // how many pictures later everything comes, for good: also once it could not go on
    // where the film's rate is seen only while it plays: a picture may take so many ms from here on (cost.h MayTake). What takes longer goes off, and comes back with a film that leaves it the time
    void may(double ms)
    {
        may_ = ms; if (slow_ <= 0 || slow_ > may_) return;
        slow_ = 0; judged_ = 0; lack({}); if (wish_.log) wish_.log("grain removal: on again, this film leaves it the time");
    }
    Front::Before next(Front::In in)
    {
        // a picture of another size than this was opened for is never read, its rows end elsewhere. It goes on as it came, the one before it too, and the next one that fits begins anew
        if (!front_->takes(in.luma)) {
            behind_ = true; if (!std::exchange(saidSize_, true) && wish_.log) wish_.log("grain removal: a picture of " + std::to_string(in.luma.w) + "x" + std::to_string(in.luma.h) + " goes on as it came, this began with " + front_->size());
            return Front::Before::AsIs;
        }
        constexpr int kJudged = 24;   // cleaned pictures, a second of a film, before their time says anything
        if (slow_ <= 0 && may_ > 0 && judged_ >= kJudged && front_->ms() > may_) { slow_ = front_->ms(); lack({ "slow", slow_, may_ }); if (wish_.log) wish_.log("grain removal: off while this film plays, " + TooSlow(slow_, may_)); }
        if (slow_ > 0) { behind_ = true; return Front::Before::AsIs; }
        in.restart = std::exchange(behind_, false) || in.restart; in.other = in.restart && wish_.anyFilm;
        const auto before = front_->next(in); judged_ += before == Front::Before::Cleaned;
        if (front_->off() && !std::exchange(saidOff_, true)) { lack({ "failed" }); if (wish_.log) wish_.log("grain removal: off from here on, " + front_->why()); }
        if (const Word now = front_->knows(); !front_->off() && std::exchange(told_, now) != now && wish_.log) wish_.log(now == Word::Grain ? "grain removal: the film's grain is measured and goes out from here on" : std::string("grain removal:") + (bare(now) + 1));
        return before;
    }
    bool cleaned(Shown to) { return front_->cleaned(to); }
    const std::string& why() const { return front_ ? front_->why() : why_; }
    const Wish& wish() const { return wish_; }
    std::string line() const   // for the log and the status
    {
        if (!wish_.on) return "grain removal: off";
        if (!front_ || front_->off()) return "grain removal: off, " + why();
        if (slow_ > 0) return "grain removal: off, " + TooSlow(slow_, may_);
        const double ms = front_->ms();
        return pm::Fmt("grain removal: on, strength %.2f", StrengthOf(wish_.strength)) + front_->on() + bare(front_->knows()) + (ms > 0 ? pm::Fmt(", %.2f ms a picture", ms) : "")
             + (putsBack() ? ", as much grain put back" : notBack_.empty() ? "" : ", not put back, " + notBack_);
    }

private:
    using Word = Front::Word; static constexpr const char* kRow = pm::settings::kTable[pm::settings::kRow_grainRemoval].key;
    static const char* bare(Word w)   // why nothing goes out though it is on
    { return w == Word::Measuring ? ", still measuring the film's grain" : w == Word::Clean ? ", this film has none, its picture stays as it is" : w == Word::Unsure ? ", no grain levels measured, the grain stays" : ""; }
    Wish wish_; std::string why_, notBack_; std::unique_ptr<Front> front_; std::unique_ptr<LaysBack> lays_; bool saidOff_ = false, saidSize_ = false; Word told_ = Word::Measuring;
    double may_ = 0, slow_ = 0; int judged_ = 0; bool behind_ = false; pm::live::Lack lack_{ kRow };   // slow: what it took when it went off, 0: it runs; judged: cleaned since it runs; behind: pictures went by meanwhile
};

}  // namespace pm::grain

// gpu_timers.h: GPU timestamps around a pass, on the host's D3D11 immediate context (GpuTimer11) and on the graph's D3D12 direct
// queue (GpuTimer12). Both hand out the same record, raw ticks and what the CPU knows about them, and read without a wait.
#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <d3d11.h>
#include <d3d12.h>
#include <wrl/client.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <iterator>
#include <utility>
#include <vector>

namespace pushmpc::core {

// QPC time in 100 ns: the one time every span is told in (the standard library's steady clock is QPC on Windows)
using Qpc100 = std::chrono::duration<int64_t, std::ratio<1, 10000000>>;
inline int64_t At100(std::chrono::steady_clock::time_point t) { return std::chrono::duration_cast<Qpc100>(t.time_since_epoch()).count(); }
inline int64_t Now100() { return At100(std::chrono::steady_clock::now()); }

// one timed pass: its ticks (hz a second; mid 0 = no point marked inside), and the CPU's window around it: the GPU cannot begin before the
// begin was issued, nor end after the result was seen
struct TickSpan {
    uint64_t frame = 0;   // the source frame it belongs to
    uint32_t tag = 0;     // the owner's word
    uint64_t begin = 0, mid = 0, end = 0, hz = 0;
    int64_t issued = 0, seen = 0;
    double ms() const { return double(end - begin) * 1000.0 / double(hz); }
    double firstMs() const { return mid ? double(mid - begin) * 1000.0 / double(hz) : -1.0; }   // begin to mid; < 0 = no mid point
};
inline constexpr uint64_t kNoFrame = UINT64_MAX;

// a ring of queries in flight; a pass that finds every query busy is not timed (never a wait for it), and counted
class GpuTimer11 {
public:
    static constexpr int kSlots = 16;
    bool init(ID3D11Device* dev) {
        ready_ = false;
        for (auto& q : q_) {
            q = {};
            D3D11_QUERY_DESC qd{ D3D11_QUERY_TIMESTAMP_DISJOINT, 0 };
            if (FAILED(dev->CreateQuery(&qd, &q.disjoint))) return false;
            qd.Query = D3D11_QUERY_TIMESTAMP;
            if (FAILED(dev->CreateQuery(&qd, &q.begin)) || FAILED(dev->CreateQuery(&qd, &q.end)) || FAILED(dev->CreateQuery(&qd, &q.mid))) return false;
        }
        ready_ = true;
        return true;
    }
    bool ready() const { return ready_; }
    void timed(bool on) { on_ = on; }   // whether the passes from here on are to be timed (the account's budget: Account::timed)
    uint64_t takeMissed() { return std::exchange(missed_, 0); }   // passes since the last call that found no free query
    // starts a span of source frame `frame` on `imm`; -1 = not timed (not initialised, not to be, every query in flight)
    int begin(ID3D11DeviceContext* imm, uint64_t frame) {
        if (!ready_ || !on_) return -1;
        for (int k = 0; k < kSlots; ++k) {
            const int i = (next_ + k) % kSlots;
            if (q_[i].pending || q_[i].open) continue;
            next_ = (i + 1) % kSlots;
            q_[i].span = { .frame = frame, .issued = Now100() };
            imm->Begin(q_[i].disjoint.Get());
            imm->End(q_[i].begin.Get());
            q_[i].open = true; q_[i].hasMid = false;
            return i;
        }
        ++missed_;
        return -1;
    }
    // a point inside the open span i (the last call counts)
    void mid(ID3D11DeviceContext* imm, int i) {
        if (i < 0 || i >= kSlots || !q_[i].open) return;
        imm->End(q_[i].mid.Get());
        q_[i].hasMid = true;
    }
    void end(ID3D11DeviceContext* imm, int i, uint32_t tag = 0) {
        if (i < 0 || i >= kSlots || !q_[i].open) return;
        imm->End(q_[i].end.Get());
        imm->End(q_[i].disjoint.Get());
        q_[i].span.tag = tag; q_[i].open = false; q_[i].pending = true;
    }
    // the spans the GPU has finished: sink(const TickSpan&)
    template <class Sink> void collect(ID3D11DeviceContext* imm, Sink&& sink) {
        for (auto& q : q_) {
            if (!q.pending) continue;
            D3D11_QUERY_DATA_TIMESTAMP_DISJOINT dj{};
            UINT64 a = 0, b = 0, m = 0;
            if (imm->GetData(q.disjoint.Get(), &dj, sizeof(dj), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK) continue;
            if (imm->GetData(q.begin.Get(), &a, sizeof(a), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK ||
                imm->GetData(q.end.Get(), &b, sizeof(b), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK) continue;
            if (q.hasMid && imm->GetData(q.mid.Get(), &m, sizeof(m), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK) continue;
            q.pending = false;
            if (dj.Disjoint || !dj.Frequency || b < a) continue;
            TickSpan s = q.span;
            s.begin = a; s.mid = q.hasMid && m >= a && m <= b ? m : 0; s.end = b; s.hz = dj.Frequency; s.seen = Now100();
            sink(s);
        }
    }
    void reset() { for (auto& q : q_) q.pending = q.open = q.hasMid = false; }
    uint64_t oldest() const {   // the oldest source frame with a span not collected yet
        uint64_t f = kNoFrame;
        for (const auto& q : q_) if (q.pending || q.open) f = std::min(f, q.span.frame);
        return f;
    }

private:
    struct Q { Microsoft::WRL::ComPtr<ID3D11Query> disjoint, begin, end, mid; TickSpan span; bool pending = false, open = false, hasMid = false; };
    std::array<Q, kSlots> q_{};
    int next_ = 0;
    uint64_t missed_ = 0;
    bool ready_ = false, on_ = true;
};

// slots of one timestamp pair each; the owner picks the slot and says which fence value covers it
class GpuTimer12 {
public:
    bool init(ID3D12Device* dev, ID3D12CommandQueue* queue, uint32_t slots) {
        *this = {};
        D3D12_QUERY_HEAP_DESC qh{}; qh.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP; qh.Count = 2 * slots;
        D3D12_HEAP_PROPERTIES hp{}; hp.Type = D3D12_HEAP_TYPE_READBACK;
        D3D12_RESOURCE_DESC bd{}; bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER; bd.Width = 16ull * slots; bd.Height = 1; bd.DepthOrArraySize = 1;
        bd.MipLevels = 1; bd.SampleDesc.Count = 1; bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        void* map = nullptr;
        if (FAILED(dev->CreateQueryHeap(&qh, IID_PPV_ARGS(&heap_))) || FAILED(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&buf_))) ||
            FAILED(queue->GetTimestampFrequency(&hz_)) || !hz_ || FAILED(buf_->Map(0, nullptr, &map))) { *this = {}; return false; }
        map_ = static_cast<const uint64_t*>(map);
        slot_.resize(slots);
        return true;
    }
    bool ready() const { return map_ != nullptr; }
    uint32_t slots() const { return uint32_t(slot_.size()); }
    void begin(ID3D12GraphicsCommandList* l, uint32_t i, uint64_t frame) {
        slot_[i] = { { .frame = frame, .hz = hz_, .issued = Now100() }, 0 };
        l->EndQuery(heap_.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 2 * i);
    }
    void end(ID3D12GraphicsCommandList* l, uint32_t i, uint32_t tag = 0) {
        l->EndQuery(heap_.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 2 * i + 1);
        l->ResolveQueryData(heap_.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 2 * i, 2, buf_.Get(), 16ull * i);
        slot_[i].span.tag = tag;
    }
    void submitted(uint32_t i, uint64_t fenceValue) { slot_[i].value = fenceValue; }   // the list with the end is on the queue
    // the spans whose fence value is done: sink(const TickSpan&)
    template <class Sink> void collect(uint64_t done, Sink&& sink) {
        for (size_t i = 0; i < slot_.size(); ++i) {
            if (!slot_[i].value || slot_[i].value > done) continue;
            slot_[i].value = 0;
            TickSpan s = slot_[i].span;
            s.begin = map_[2 * i]; s.end = map_[2 * i + 1]; s.seen = Now100();
            if (s.end > s.begin) sink(s);
        }
    }
    void reset() { for (auto& s : slot_) s.value = 0; }
    uint64_t oldest() const {
        uint64_t f = kNoFrame;
        for (const auto& s : slot_) if (s.value) f = std::min(f, s.span.frame);
        return f;
    }

private:
    struct Slot { TickSpan span; uint64_t value = 0; };   // value 0 = nothing on the queue
    Microsoft::WRL::ComPtr<ID3D12QueryHeap> heap_;
    Microsoft::WRL::ComPtr<ID3D12Resource> buf_;
    const uint64_t* map_ = nullptr;
    uint64_t hz_ = 0;
    std::vector<Slot> slot_;
};

// the queue's tick and the QPC time (100 ns) of one moment; false = the queue has no calibration
inline bool QueueNow(ID3D12CommandQueue* queue, uint64_t& tick, uint64_t& hz, int64_t& at) {
    UINT64 gpu = 0, cpu = 0, f = 0; LARGE_INTEGER q{};
    if (FAILED(queue->GetClockCalibration(&gpu, &cpu)) || FAILED(queue->GetTimestampFrequency(&f)) || !f || !QueryPerformanceFrequency(&q)) return false;
    const uint64_t c = uint64_t(q.QuadPart);
    tick = gpu; hz = f; at = int64_t(cpu / c * 10000000 + cpu % c * 10000000 / c);
    return true;
}

}  // namespace pushmpc::core

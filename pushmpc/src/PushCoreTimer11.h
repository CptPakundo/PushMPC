// pushcore: GPU time of D3D11 work on the immediate context (timestamp queries; the deband pass's pattern), for the
// held-frame route's own passes (the held-frame / flash test, the hold compose) that the graph's stage timings do not see.
// Results are read without a wait (D3D11_ASYNC_GETDATA_DONOTFLUSH) on a later call; a ring of queries in flight, a span
// that finds every query busy is not timed (never a wait for it). mid() marks one point inside an open span (the cost
// study: the held-frame test's own part of the test span); the span's total is the same with or without it.
#pragma once
#include <d3d11.h>
#include <wrl/client.h>
#include <array>
#include <cstdint>
#include <functional>

namespace pushmpc {

class GpuTimer11 {
public:
    static constexpr int kSlots = 16;
    bool init(ID3D11Device* dev)
    {
        ready_ = false;
        for (auto& q : q_) {
            q = {};
            D3D11_QUERY_DESC qd{D3D11_QUERY_TIMESTAMP_DISJOINT, 0};
            if (FAILED(dev->CreateQuery(&qd, &q.disjoint))) return false;
            qd.Query = D3D11_QUERY_TIMESTAMP;
            if (FAILED(dev->CreateQuery(&qd, &q.begin)) || FAILED(dev->CreateQuery(&qd, &q.end)) || FAILED(dev->CreateQuery(&qd, &q.mid))) return false;
        }
        ready_ = true;
        return true;
    }
    bool ready() const { return ready_; }
    // starts a span on `imm`; -1 = not timed (not initialised, every query in flight)
    int begin(ID3D11DeviceContext* imm)
    {
        if (!ready_) return -1;
        for (int k = 0; k < kSlots; ++k) {
            const int i = (next_ + k) % kSlots;
            if (q_[i].pending || q_[i].open) continue;
            next_ = (i + 1) % kSlots;
            imm->Begin(q_[i].disjoint.Get());
            imm->End(q_[i].begin.Get());
            q_[i].open = true; q_[i].hasMid = false;
            return i;
        }
        return -1;
    }
    // a point inside the open span i (the last call counts)
    void mid(ID3D11DeviceContext* imm, int i)
    {
        if (i < 0 || i >= kSlots || !q_[i].open) return;
        imm->End(q_[i].mid.Get());
        q_[i].hasMid = true;
    }
    void end(ID3D11DeviceContext* imm, int i)
    {
        if (i < 0 || i >= kSlots || !q_[i].open) return;
        imm->End(q_[i].end.Get());
        imm->End(q_[i].disjoint.Get());
        q_[i].open = false; q_[i].pending = true;
    }
    // the spans the GPU has finished: sink(span index begin() gave, ms)
    void collect(ID3D11DeviceContext* imm, const std::function<void(int, double)>& sink)
    {
        collectMid(imm, [&](int i, double ms, double) { sink(i, ms); });
    }
    // the same with the mid point: sink(index, ms, ms from the begin to mid(); < 0 = no mid point in this span)
    void collectMid(ID3D11DeviceContext* imm, const std::function<void(int, double, double)>& sink)
    {
        for (int i = 0; i < kSlots; ++i) {
            auto& q = q_[i];
            if (!q.pending) continue;
            D3D11_QUERY_DATA_TIMESTAMP_DISJOINT dj{};
            UINT64 a = 0, b = 0, m = 0;
            if (imm->GetData(q.disjoint.Get(), &dj, sizeof(dj), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK) continue;
            if (imm->GetData(q.begin.Get(), &a, sizeof(a), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK ||
                imm->GetData(q.end.Get(), &b, sizeof(b), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK) continue;
            if (q.hasMid && imm->GetData(q.mid.Get(), &m, sizeof(m), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK) continue;
            q.pending = false;
            if (dj.Disjoint || !dj.Frequency || b < a) continue;
            const double f = 1000.0 / double(dj.Frequency);
            sink(i, double(b - a) * f, q.hasMid && m >= a && m <= b ? double(m - a) * f : -1.0);
        }
    }
    void reset() { for (auto& q : q_) { q.pending = false; q.open = false; q.hasMid = false; } }

private:
    struct Q { Microsoft::WRL::ComPtr<ID3D11Query> disjoint, begin, end, mid; bool pending = false, open = false, hasMid = false; };
    std::array<Q, kSlots> q_{};
    int next_ = 0;
    bool ready_ = false;
};

}  // namespace pushmpc

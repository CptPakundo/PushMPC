// graph_view.h: the graph as the core's units (egress, outflow, XeFG route) see it, read live on every call (never cached: a live
// multiplier/HDR change re-describes the graph); the core's is GraphStateView, a test's a fake
#pragma once
#include "engine/src/core_device.h"
#include <vector>

namespace pushmpc::core {

struct GraphView {
    virtual bool on() const = 0;   // a graph is built
    virtual uint32_t width() const = 0;
    virtual uint32_t height() const = 0;
    virtual DXGI_FORMAT format() const = 0;
    virtual bool hdr10() const = 0;   // XeFG: the output is HDR10
    virtual void pool(std::vector<ID3D12Resource*>& r) const = 0;   // DIRECT: the graph's output textures
    virtual void presented(uint32_t parity, ID3D12Fence* f, uint64_t v) const = 0;   // DIRECT: the host drew a real frame
    virtual bool resolve(veyra::pipeline::EnhanceGraph::FrameOutputs& out, uint32_t i) const = 0;   // the batch's frame i is done
    virtual ID3D12Resource* motion(uint32_t parity) const = 0;   // XeFG: the present motion of the real frame's slot
    virtual bool motionFrom(uint32_t parity, uint64_t source) const = 0;   // XeFG: that motion is valid and from this source frame
protected:
    ~GraphView() = default;
};
struct GraphStateView final : GraphView {
    const GraphState* g = nullptr;
    bool on() const override { return g->graph != nullptr; }
    uint32_t width() const override { return g->graph->workWidth(); }
    uint32_t height() const override { return g->graph->workHeight(); }
    DXGI_FORMAT format() const override { return g->graph->outputFormat(); }
    bool hdr10() const override { return g->graph->hdr10Output(); }
    void pool(std::vector<ID3D12Resource*>& r) const override {
        r = {g->graph->videoFrameResource(0), g->graph->videoFrameResource(1)};
        for (uint32_t i = 0; i < veyra::pipeline::kGeneratedPoolSlots; ++i) r.push_back(g->graph->generatedFrameResource(i));
    }
    void presented(uint32_t parity, ID3D12Fence* f, uint64_t v) const override { g->graph->presentationSubmitted(parity, f, v); }
    bool resolve(veyra::pipeline::EnhanceGraph::FrameOutputs& out, uint32_t i) const override { return g->graph->resolveFrame(out, i); }
    ID3D12Resource* motion(uint32_t parity) const override { return g->graph->presentMotion(parity); }
    bool motionFrom(uint32_t parity, uint64_t source) const override {
        return g->graph->presentMotionValid(parity) && g->graph->motionPreviousSource(parity) == source;
    }
};

}  // namespace pushmpc::core

// upscaler.h: which temporal upscaler the graph's FSR slot (veyra::gfx::FsrSrBackend) opens. The graph feeds the slot the same things
// whoever runs in it: render-extent colour, the guidance motion ("previous = current + motion" in render pixels), constant depth, the
// reset rule and the frame time. Default: core-amd's FSR with AMD's FidelityFX files. Whoever builds a graph may name another one for it.
#pragma once
#include "pushmpc/method_host.h"
#include <filesystem>
#include <string>

namespace pushmpc::amd {

struct Upscaler {
    const parts::Part* part = nullptr;   // a part of the base's own (Intel XeSS); null = core-amd
    const char* method = "amd.fsr";
    uint32_t quality = 0;                // PmOpen.quality
    std::filesystem::path folder;        // of the maker's runtime files; empty = AMD's own (HLX FSR 4 names its own)
};
// for every slot opened on this thread while it lives; an open slot keeps the one it was opened with
class UseUpscaler {
public:
    explicit UseUpscaler(Upscaler u);
    ~UseUpscaler();
    UseUpscaler(const UseUpscaler&) = delete;
    UseUpscaler& operator=(const UseUpscaler&) = delete;
private:
    const Upscaler mine_;
    const Upscaler* before_;
};
std::filesystem::path fidelityFxFolder();   // AMD's FidelityFX files of this install (the one place that names it)

}  // namespace pushmpc::amd

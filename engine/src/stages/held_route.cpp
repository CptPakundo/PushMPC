// held_route.cpp: the core's side of held-frame re-timing (its state: held_state.h): the pictures its test reads, the drain (the queue, its pump and the disarmed
// route's test reads: the unit held_pump.h; the reads themselves: held_reads.h; the gate feed: route_feed.h). Out-of-line members of struct PushCore (core.h).
#include "engine/src/core.h"
    // keepSource keeps `src` (the decoder's slice, before the deband) as frame seq's test input; sourceCopies makes room for it, before the hold it is kept in
    void PushCore::sourceCopies() {
        if (srcW != inW || srcH != inH || srcFmt != inFormat || !srcTex[0]) {
            for (auto& t : srcTex) t.Reset();
            srcRing.Reset();
            D3D11_TEXTURE2D_DESC d{};
            d.Width = inW; d.Height = inH; d.MipLevels = 1; d.ArraySize = 1;
            d.Format = inFormat == DXGI_FORMAT_P016 ? DXGI_FORMAT_P010 : inFormat;
            d.SampleDesc = {1, 0}; d.Usage = D3D11_USAGE_DEFAULT; d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            for (auto& t : srcTex) if (FAILED(d11->CreateTexture2D(&d, nullptr, &t))) { for (auto& u : srcTex) u.Reset(); return; }
            srcW = inW; srcH = inH; srcFmt = inFormat;
            veyra::log::info("pushcore", std::format("held-frame test: it reads the source while the deband applies ({} source copies {}x{})", pushmpc::held::SourceRing::kSize, inW, inH));
        }
    }
    void PushCore::keepSource(const PlayerContext::Held& c, ID3D11Texture2D* src, UINT sub, uint64_t seq) {
        if (!srcTex[0]) return;
        const int i = srcRing.Put(seq);
        c->CopySubresourceRegion(srcTex[i].Get(), 0, 0, 0, 0, src, sub, nullptr);
    }
    // the picture the tests read for frame seq (ingress slot `slot`): its source copy when it was debanded, else the slot
    auto PushCore::testTex(uint64_t seq, int slot) -> ID3D11Texture2D* {
        const int i = srcRing.Find(seq);
        return i >= 0 && srcTex[i] ? srcTex[i].Get() : inSlots[slot].tex.Get();
    }
    auto PushCore::drain(bool on) -> int {
        using A = pushmpc::held::DrainGate::Answer;
        if (!graph) return fail("not open");
        if (!on) {
            if (drainGate.On()) veyra::log::info("pushcore", std::format("drain: ended without a reload after {:.0f} ms (source frames are taken again)", msSince(drainStart)));
            drainGate.End();
            return PUSHCORE_OK;
        }
        if (!drainGate.On()) {
            drainGate.Start(); drainStart = Clock::now(); drainFrom = pendingOut();
            veyra::log::info("pushcore", std::format("drain: {} source frame(s) queued and {} output(s) to hand out go out first; no new source frame until the reload",
                queuedFrames(), drainFrom - std::min<uint64_t>(drainFrom, queuedFrames())));
        }
        (void)gmHeldHandOn("drain", false);   // P423 TEST ONLY: the seamless swap's drain takes the held frame along (pendingOut counts it)
        // the queued frames go to the graph as they are (the graph takes them as its slots free; the polls go on with it)
        if (queuedFrames()) { PumpSiteScope site(pumpSite, kSiteDrain); const int r = pump.pump(true); if (r != PUSHCORE_OK) return r; }
        const A a = drainGate.Step(pendingOut());
        if (a == A::Done && drainFrom) { veyra::log::info("pushcore", std::format("drain: done in {:.0f} ms ({} frame(s) out)", msSince(drainStart), drainFrom)); drainFrom = 0; }
        return a == A::Busy ? PUSHCORE_BUSY : PUSHCORE_OK;
    }

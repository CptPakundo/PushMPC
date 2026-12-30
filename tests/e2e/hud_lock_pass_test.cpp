// module (hud_lock_pass) of the one test runner (tests/contract/logic_test.h): the engine's HUD Lock passes (veyra::pipeline::PushHudLock, the class pushcore runs by default) on
// WARP against the plain C++ rule (pushmpc/hud_lock.h), over the fixed sequence of pushmpc/hud_lock_golden.h whose hash
// every port's own test checks. The Auto gate is off while each real frame is learnt and on for the second of the two
// composed frames, so every frame also shows what Auto does before and after it finds a HUD.
// The compiled shaders are taken from shaders\ beside it. CI: intel-video.yml, job hud.
#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "../contract/logic_test.h"
#include "../support/pass_gpu.h"
#include "pushmpc/hud_lock_golden.h"
#include "veyra/pipeline/PushHudLock.h"

using namespace pass_gpu;
namespace gold = pushmpc::hud::golden;
using Bytes = std::vector<uint8_t>;

constexpr UINT W = gold::kW, H = gold::kH, kPitch = W * 4, kSize = kPitch * H;

// a rule that must hold on every frame it is asked about (and be asked at least once); keeps its first miss
struct Every {
    const char* name; int asked = 0, missed = 0; std::string first;
    void operator()(bool ok, int k, const std::string& what) { ++asked; if (!ok && !missed++) first = "frame " + std::to_string(k) + ": " + what; }
};

LOGIC_MODULE(hud_lock_pass) {
    Gpu g; veyra::pipeline::PushHudLock lock; veyra::pipeline::DescriptorStager stager;
    ComPtr<ID3D12Resource> tex[4];   // the two real frames by parity, then the composed frames: gate off, gate on
    Buffer real, made, off, on;
    bool ok = g.create();
    for (auto& t : tex) ok = ok && (t = veyra::pipeline::makeTexture(g.device.Get(), W, H, DXGI_FORMAT_R8G8B8A8_UNORM, true));
    ok = ok && real.create(g.device.Get(), W, H, true) && made.create(g.device.Get(), W, H, true) && off.create(g.device.Get(), W, H, false) && on.create(g.device.Get(), W, H, false) &&
         stager.initialize(g.device.Get(), 64) && lock.initialize(g.device.Get(), W, H, DXGI_FORMAT_R8G8B8A8_UNORM, 0) && lock.counting();
    if (!ok) { CHECK_MSG(ok, "WARP device, textures or HUD Lock's passes (the count included)"); return; }
    ID3D12Resource* reals[] = {tex[0].Get(), tex[1].Get()}; ID3D12Resource* gens[] = {tex[2].Get(), tex[3].Get()};
    lock.createViews(g.device.Get(), stager, reals, gens, 2);

    Every count{"the count and the proof are the rule's"}, bytes{"the composed frame is the rule's, byte for byte"},
        gate{"with the Auto gate off the generated frame is left as it was made"}, none{"nothing is locked without a HUD (still, starting to move, HUD gone) or after a reset"},
        around{"the picture around a HUD is never touched"}, held{"a HUD over a moving picture is held, and counted"};
    Every* const rules[] = {&count, &bytes, &gate, &none, &around, &held};
    Bytes cur, gen; int stuck = -1;
    for (const int left : {0, 1}) {   // the golden sequence, and one real frame less before its seek: there no count would fall on the same frames if it ran on over a seek
        auto script = gold::Script(); size_t seek = script.size(); while (!script[--seek].reset) {}
        script.erase(script.begin() + seek - left, script.begin() + seek);
        if (left && ok) { ok = lock.initialize(g.device.Get(), W, H, DXGI_FORMAT_R8G8B8A8_UNORM, 0) && lock.counting(); if (ok) lock.createViews(g.device.Get(), stager, reals, gens, 2); }
        int pan = 0;   // real frames in a row in which the picture moves under a HUD; the frame that did not run
        (void)gold::Run([&](int k, const pushmpc::hud::Lock& rule, const Bytes& want, const Bytes& older) {
            if (!ok) return;
            const auto& st = script[size_t(k)];
            const unsigned parity = unsigned(k) & 1u;
            gold::Picture(st.shift, st.hud, st.drift, cur); std::memcpy(real.mem, cur.data(), kSize);
            gold::Generated(k, gen); std::memcpy(made.mem, gen.data(), kSize);
            auto* list = g.list.Get();
            ok = g.begin();
            Copy(g, real, reals[parity], true); Copy(g, made, gens[0], true); Copy(g, made, gens[1], true);
            lock.setLockCompose(false);
            ok = ok && lock.update(list, g.states, parity, st.reset) && lock.compose(list, g.states, 0, 1 - parity);
            const std::array now{lock.lockedPixels(), lock.movingPixels(), lock.proofMode()};
            lock.harvest();   // a host that reads on every picture, before the card has run this one: no sample is lost and none is summed too early
            lock.setLockCompose(true);
            ok = ok && lock.compose(list, g.states, 1, 1 - parity);
            Copy(g, off, gens[0], false); Copy(g, on, gens[1], false);
            ok = ok && g.run();
            if (!ok) { stuck = k; return; }

            count(now == std::array{rule.LockedPixels(), rule.MovingPixels(), rule.ProofMode()}, k,
                  "locked " + std::to_string(now[0]) + " (rule " + std::to_string(rule.LockedPixels()) + "), moving " + std::to_string(now[1]) + " (" +
                  std::to_string(rule.MovingPixels()) + "), proof " + std::to_string(now[2]) + " (" + std::to_string(rule.ProofMode()) + ")");
            bytes(!std::memcmp(on.mem, want.data(), kSize), k, "differs");
            gate(!std::memcmp(off.mem, gen.data(), kSize), k, "changed");
            int inside = 0, outside = 0, kept = 0, hud = 0;   // pixels changed in the HUD (grown by the compose's one pixel) and around it; HUD pixels that are the older real frame's
            for (int y = 0; y < int(H); ++y)
                for (int x = 0; x < int(W); ++x) {
                    const size_t i = size_t(y) * kPitch + size_t(x) * 4;
                    const bool grown = st.hud && (gold::HudAt(x, y) || gold::HudAt(x - 1, y - 1) || gold::HudAt(x + 1, y + 1) || gold::HudAt(x - 1, y + 1) || gold::HudAt(x + 1, y - 1));
                    if (std::memcmp(on.mem + i, gen.data() + i, 4)) ++(grown ? inside : outside);
                    if (gold::HudAt(x, y)) { ++hud; kept += !std::memcmp(on.mem + i, older.data() + i, 3); }
                }
            if (!st.hud || st.reset) none(inside + outside == 0, k, std::to_string(inside + outside) + " pixels changed");
            else around(outside == 0, k, std::to_string(outside) + " pixels changed");
            auto moves = [&](size_t i) { return i && i < script.size() && script[i].hud && !script[i].reset && script[i].shift == script[i - 1].shift + 5; };
            pan = moves(size_t(k)) ? pan + 1 : 0;
            if (pan && !moves(size_t(k) + 1))   // the last frame of a pan under a HUD
                held(kept * 100 >= hud * 95 && int(lock.lockedPixels()) * 100 >= hud * 95, k,
                     std::to_string(kept) + " of " + std::to_string(hud) + " pixels held, " + std::to_string(lock.lockedPixels()) + " counted");
        }, script);
    }
    CHECK_MSG(ok, "frame %d did not run", stuck);
    for (const Every* r : rules) CHECK_MSG(r->asked && !r->missed, "%s (%d frames, %d missed; %s)", r->name, r->asked, r->missed, r->first.c_str());
}

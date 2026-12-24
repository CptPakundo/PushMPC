// overlay_state.h: the state of the overlay guards (subtitles, signs, line art, HUD)
#pragma once
#include "pushmpc/hud_lock.h"   // AutoGate, FoundGate
#include <atomic>
#include <cstdint>

namespace pushmpc::core {

// subtitle hold, sign hold, line-art protection and the live HUD lock: their gates
struct OverlayState {
    std::atomic<uint32_t> subtitleState{0}, subtitlePixels{0};   // PushFPS Subtitle Hold (PushCoreStats), read on the submit thread
    // Subtitle Hold Auto (settings.subtitleHold == 2): the pass detects on every frame, composes only while burned-in text is found. Two lines over a 1080p picture upscaled to 4K
    // hold 78-91 k pixels of the band; natural video without text held at most 6.4 k (study on four shows, eight segments, RTX 5090, 2026-11-25): from 0.4 % of the frame on, under 0.05 %
    pushmpc::hud::FoundGate subGate{ 0.004, 0.0005 };
    bool signsOn = false;       // anime round 5: the sign hold (the subtitle pass over the whole picture)
    bool lineNvofOn = false, lineNvofCompose = true;  // anime round 5: NVOF FG line-art protection (PushMpcLinePass)
    // Live HUD Lock (settings.hudLock; PushCoreStats.hudLock*), read on the submit thread. Auto (2): the lock learns and
    // counts on every real frame and composes only while a static overlay over a moving picture is found (the gate of every engine)
    std::atomic<uint32_t> hudState{0}, hudPixels{0}, hudMoving{0};
    pushmpc::hud::AutoGate hudGate{pushmpc::hud::kOff};
};

}  // namespace pushmpc::core

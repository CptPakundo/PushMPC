// overlay_state.h: the state of the overlay guards (subtitles, signs, line art, HUD)
#pragma once
#include "pushmpc/hud_lock.h"   // AutoGate
#include <atomic>
#include <cstdint>

namespace pushmpc::core {

// subtitle hold, sign hold, line-art protection and the live HUD lock: their gates
struct OverlayState {
    std::atomic<uint32_t> subtitleState{0}, subtitlePixels{0};   // PushFPS Subtitle Hold (PushCoreStats), read on the submit thread
    uint32_t subtitlePoll = 0;
    // Subtitle Hold Auto (settings.subtitleHold == 2): the pass detects on every frame, composes only while burned-in
    // text is found (gate below); counters of consecutive polls above / below the thresholds
    bool subCompose = false;
    bool signsOn = false;       // anime round 5: the sign hold (the subtitle pass over the whole picture)
    bool lineNvofOn = false, lineNvofCompose = true;  // anime round 5: NVOF FG line-art protection (PushMpcLinePass)
    uint32_t subOnRun = 0, subOffRun = 0;
    // Live HUD Lock (settings.hudLock; PushCoreStats.hudLock*), read on the submit thread. Auto (2): the lock learns and
    // counts on every real frame and composes only while a static overlay over a moving picture is found (the gate of every engine)
    std::atomic<uint32_t> hudState{0}, hudPixels{0}, hudMoving{0};
    pushmpc::hud::AutoGate hudGate{pushmpc::hud::kOff};
};

}  // namespace pushmpc::core

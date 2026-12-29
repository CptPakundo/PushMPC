// deband.h: the deband stage: PushMPC's own pass (PushCoreDeband.h) on 8-bit SDR sources, before the graph. The first stage in the
// form stage.h asks for.
#pragma once
#include "engine/src/core_state.h"
#include "engine/src/stages/stage.h"
#include "engine/src/PushCoreDeband.h"

namespace pushmpc::core {

class DebandStage {
public:
    static constexpr stagecost::Stage kStage = stagecost::Deband;
    bool open(Device11& device);   // on an 8-bit SDR stream only; false = not available here (logged)
    void close();
    bool ready() const { return pass_.ready(); }
    const std::string& why() const { return pass_.why(); }
    bool runs(const OpenConfig& c) const { return eligible_ && c.haveSettings && c.settings.deband != 0 && ready(); }
    bool sized(UINT width, UINT height) { return pass_.sized(width, height); }   // its pictures for a source of this size, made before the hold that run is in
    // src[subresource] of source frame `frame` debanded into out(), which is valid until the next call
    bool run(const PlayerContext::Held& player, const OpenConfig& c, ID3D11Texture2D* src, UINT subresource, UINT width, UINT height, uint64_t frame, int64_t pts);
    template <class Sink> void collect(const PlayerContext::Held& player, Sink&& sink) { pass_.collect(player, sink); }   // its finished spans, once per submit
    ID3D11Texture2D* out() const { return pass_.out(); }
    // what happened to this frame (runs = runs(c); applied = it was or will be debanded): a change is logged and starts the timings again
    void note(const OpenConfig& c, bool runs, bool applied, UINT width, UINT height);
    bool active(const OpenConfig& c) const { return runs(c) && logged_ > 0; }
    const Deband& pass() const { return pass_; }   // its measured times
    Deband& pass() { return pass_; }

private:
    Deband pass_;
    bool eligible_ = false;   // 8-bit SDR stream and the pass initialised on this device
    int logged_ = -1;         // last state logged (on/off/strength), to log changes only
};
static_assert(Stage<DebandStage>);

struct DebandState {
    DebandStage deband;
};

}  // namespace pushmpc::core

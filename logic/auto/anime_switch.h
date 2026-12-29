// logic/auto/anime_switch.h - Auto's anime upscaler switch for the routes that follow the measured class themselves (Kodi, VLC's
// output upscaler): which anime model runs for the class ContentDetect measures (its DrawnPolicy, pushmpc/content_detect.h,
// never names), and the one hold rule every such switch obeys: the first change at once, then at most one per gap. The gaps
// are data of the one parameter record (pm::step::kParams: animeModelGapS, pcClassGapS, pcDrawnGapS). Pure C++20: no OS, GPU or I/O.
#pragma once
#include <string>
#include "anime_sr.h"
#include "plan_types.h"   // DrawnPolicy (pushmpc/content_detect.h, through logic's one edge to it)
#include "step/window.h"

namespace pm {

// ---------------------------------------------------------------------------------------------------- models
// pmml's model ids (anime_sr.h): the denoise + sharpen variants end in "-ds"; which plain models have one is the table's
inline constexpr char kAnimeDsSuffix[] = "-ds";
inline constexpr size_t kAnimeDsLen = sizeof(kAnimeDsSuffix) - 1;
inline bool AnimeModelIsDs(const std::string& id) { return id.size() > kAnimeDsLen && id.compare(id.size() - kAnimeDsLen, kAnimeDsLen, kAnimeDsSuffix) == 0; }
inline std::string AnimeModelPlain(const std::string& id) { return AnimeModelIsDs(id) ? id.substr(0, id.size() - kAnimeDsLen) : id; }
inline bool AnimeModelHasDs(const std::string& plain)
{
    const int i = AnimeSrModelIndex(std::wstring(plain.begin(), plain.end()));
    const std::wstring id = i >= 0 ? AnimeSrModel(i).id : L"";
    return i >= 0 && std::string(id.begin(), id.end()) == plain && AnimeSrDsOf(i) >= 0;
}

// the model Auto runs for this measured picture: "" (the plain route) unless the policy turns the anime upscaler on;
// the _DS variant only where the policy allows it and the source is low bitrate (never today: kAnimeUpscalerDsAuto)
inline std::string AnimeModelFor(const std::string& autoModel, int cls, bool cg, bool lowBitrate)
{
    const pushmpc::content::DrawnPolicy& p = pushmpc::content::PolicyFor(cls, cg);
    if (!p.animeUpscaler || autoModel.empty()) return {};
    const std::string plain = AnimeModelPlain(autoModel);
    return p.animeUpscalerDs && lowBitrate && AnimeModelHasDs(plain) ? plain + kAnimeDsSuffix : plain;
}

// ---------------------------------------------------------------------------------------------------- the hold rule
// a change may go now: the first one at once, later ones once the last is at least gapS old
inline bool SwitchDue(bool first, double lastAtS, double nowS, double gapS) { return first || nowS - lastAtS >= gapS; }

// ---------------------------------------------------------------------------------------------------- the switch
// Follows the measured class: Update with every state ContentDetect reports; when it returns true the route should run
// Next() ("" = the plain route); then Commit (switched) or Disarm (could not: no more switches this stream). A switch
// waits by SwitchDue with kParams.animeModelGapS (the engine or pushcore's graph is rebuilt each time). While the class
// is still being measured nothing changes.
class AnimeAutoSwitch {
public:
    // the model prepared for this stream ("" = no automatic anime upscaler); lowBitrate: the source's measured bits per
    // pixel are low (the _DS variant may then run on hand-drawn pictures)
    void Arm(const std::string& autoModel, bool lowBitrate = false)
    {
        m_auto = m_orig = AnimeModelPlain(autoModel); m_low = lowBitrate; m_running.clear(); m_next.clear(); m_paused = m_stepped = false; m_switched = false;
    }
    void Disarm() { m_auto.clear(); m_next = m_running; m_orig.clear(); m_paused = m_stepped = false; }
    // the anime model stopped for the stream (nothing may run it here): nothing runs, nothing is armed
    void Stop() { m_auto.clear(); m_running.clear(); m_next.clear(); m_orig.clear(); m_paused = m_stepped = false; }
    // the plain route while the film does not keep up (step/film.h); Resume then arms the stream's own model again
    void Pause() { if (m_orig.empty()) return; m_auto.clear(); m_running.clear(); m_next.clear(); m_paused = true; m_stepped = false; }
    // a cheaper model (AnimeSrStepDown) runs for a while in place of the stream's own
    void StepDown(const std::string& model, double nowS)
    {
        if (m_orig.empty()) return;
        m_auto = AnimeModelPlain(model); m_running = m_next = model; m_switched = true; m_at = nowS; m_paused = false; m_stepped = true;
    }
    // paused or stepped down: until the film has kept up for a while
    bool Paused() const { return m_paused || m_stepped; }
    bool SteppedDown() const { return m_stepped; }
    // the stream's own model is armed again; the next measured state switches to it at once (from
    // the plain route or from the cheaper model), or to the plain route when the picture is not drawn now
    void Resume() { if (!Paused()) return; m_auto = m_orig; m_paused = m_stepped = false; m_switched = false; }
    // another graph took over, which runs the plain route: a model that gave way stays away, one that is armed may come at the next measured state
    void Reopened() { m_running.clear(); m_next.clear(); m_switched = false; }
    bool Armed() const { return !m_auto.empty(); }
    const std::string& Running() const { return m_running; }
    const std::string& Next() const { return m_next; }

    bool Update(int cls, bool cg, double nowS)
    {
        if (m_auto.empty() || cls == pushmpc::content::kUnknown) return false;
        const std::string want = AnimeModelFor(m_auto, cls, cg, m_low);
        if (want == m_running) { m_next = m_running; return false; }
        if (!SwitchDue(!m_switched, m_at, nowS, step::kParams.animeModelGapS)) return false;   // asked again by the next state
        m_next = want;
        return true;
    }
    void Commit(double nowS) { m_running = m_next; m_switched = true; m_at = nowS; }

private:
    std::string m_auto, m_running, m_next, m_orig;
    bool m_low = false, m_switched = false, m_paused = false, m_stepped = false;
    double m_at = 0;
};

}  // namespace pm

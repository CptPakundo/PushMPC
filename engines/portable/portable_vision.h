// engines/portable/portable_vision.h: Colour vision assist (logic/picture/vision_film.h) on the processor, behind an engine whose finished pictures lie in normal memory and that does not lay it itself:
// what it takes there and whether the film has the time, and the layer over the pictures. The step: vision_rows.h. The verdict is the one rule of film grain removal (engines/grain/cost.h): a figure
// of this machine at the open, until three films have measured it. It is the user's own choice: where not even the film's own pictures keep up with it, it stays on and the app says so. Beside grain removal: engines/gpu/film_around.h
#pragma once
#include <functional>
#include <memory>
#include <string>
#include "../../logic/auto/row_cost.h"   // ShownMs
#include "../../logic/picture/vision_film.h"
#include "../../logic/status/lack.h"
#include "../grain/cost.h"
#include "programs.h"   // kSeenRows
#include "vision_rows.h"

namespace pmvs::portable {

// one film's: w, h: of a finished picture; fps, preset, name: as grain removal's wish has them (wish.h); beside: ms of the processor that the user's own steps take for each of the film's pictures already
struct Seeing { pm::vision::Film film; int w = 0, h = 0; double fps = 0; std::string preset, name; int threads = 0; double beside = 0; };
// takes: for a shown picture, for the plan (ms 0: nobody asked for it); why: it is too slow here and stays all the same, for a log; lack: for the app
struct Seen { pm::ShownMs takes; std::string why; pm::live::Lack lack{ pm::settings::kTable[pm::settings::kRow_colourVision].key }; bool Runs() const { return takes.ms > 0; } std::string Words() const { return pm::vision::Words(film) + (why.empty() ? "" : "; " + pm::live::StaysWords(why)); } pm::vision::Film film; };
Seen SeenOn(const Seeing& s);

class SeenLayer {
public:
    SeenLayer(const Seeing& s, int bits, int shift = 0);   // shift: how far up a sample's bits lie (P010: 6)
    void over(const pm::vision::PlanesOf<uint8_t>& on, int w, int h);   // a finished picture, in its place
private:
    pm::vision::Wish wish_; pm::vision::Rows rows_; int w_, h_; std::shared_ptr<pm::grain::FilmTakes> film_;
};

}  // namespace pmvs::portable

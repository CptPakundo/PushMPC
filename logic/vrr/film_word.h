// What a screen host says of the film's screen in variable refresh (film.h), for the status text and the app's record. No row: nothing is asked of it,
// or no film plays. A word of its own, so that who shows it needs nothing of who switches.
#pragma once
#include "backends.h"

namespace pm::vrr {

struct FilmWord { const SwitchRow* row = nullptr; bool refused = false; bool operator==(const FilmWord&) const = default; };   // row: what switches it; refused: it could not be switched on, else it is on

}  // namespace pm::vrr

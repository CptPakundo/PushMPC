// What Linux and macOS share below platform.h: the one instance of a user (a lock the system takes back with the process, and the names
// table's socket beside it, on which a later start says it was turned away) and the settings file's folder, watched by each system's own
// notice. The window's loop does the waiting: no thread, no timer.
#pragma once
#include <string>

namespace pm { namespace app { namespace os {

int Listener();            // the socket to wait on; -1 = none (its folder cannot be written)
bool Told();               // takes what came in on it: a later start asks for the window
std::string SettingsFolder();   // made when it is not there: a folder to come cannot be watched
bool SettingsChanged();    // the settings file says something else than at the last call

} } }  // namespace pm::app::os

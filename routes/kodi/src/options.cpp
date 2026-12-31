// options.cpp: the add-on's settings (Kodi's add-on settings window)
#include "adapter.h"

namespace pmkodi {

Settings Settings::Read()
{
    Settings s;   // the Kodi defaults
    std::string bad;   // saved integers no word or range of their row names: logged once, their defaults run
    for (const ks::KodiRow* k : ks::kKodi) if (k != &ks::kKodi_enable) {
        const int v = std::string_view(ks::kTable[k->row].ctype) == "bool" ? kodi::addon::GetSettingBoolean(k->id, k->def != 0) : kodi::addon::GetSettingInt(k->id, k->def);
        if (!pm::wire::FromKodi(*k, v, s.saved[k->row])) bad += std::string(bad.empty() ? "" : ", ") + k->id + " " + std::to_string(v);
    }
    pm::wire::TellOnce(bad.empty(), [&] { Log(ADDON_LOG_WARNING, "saved settings not legal, their defaults run: %s", bad.c_str()); });
    bool on = ks::kKodi_enable.def != 0;
    s.readable = kodi::addon::CheckSettingBoolean(ks::kKodi_enable.id, on);
    // an unreadable switch is never taken as on; the stored Enable by the one gate too (ruling K8-1's interim: off in either is off)
    s.saved[ks::kKodi_enable.row] = on && s.readable && pmk::StoredEnabled();
    if (!pmk::StoredEnlarges()) s.saved[ks::kKodi_kodiUpscale.row] = Value(ks::kKodi_kodiUpscale, "Kodi");   // so for the app's Upscaling: Off there is no enlarging of ours here, whatever the add-on names
    return s;
}
void OptionsRead(InputSys* in)
{
    in->settings = Settings::Read();
    in->set.own.Start(in->settings);
    in->set.stored.emplace(pm::kRouteKodiPortable);
    in->set.changed = false;
}
bool OptionsChanged(InputSys* in)
{
    return in->set.changed = in->set.changed || in->set.own.Look(Settings::Read) || (in->set.stored && in->set.stored->Changed());
}
const Settings& Config(const InputSys* in) { return in->settings; }

} // namespace pmkodi

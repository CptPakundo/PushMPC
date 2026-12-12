// options.cpp: the add-on's settings (Kodi's add-on settings window)
#include "adapter.h"

namespace pmkodi {

Settings Settings::Read()
{
    Settings s;
    for (const ks::KodiRow* k : ks::kKodi) if (k != &ks::kKodi_enable)
        s.saved[k->row] = pm::wire::FromKodi(*k, std::string_view(ks::kTable[k->row].ctype) == "bool" ? kodi::addon::GetSettingBoolean(k->id, k->def != 0) : kodi::addon::GetSettingInt(k->id, k->def));
    bool on = ks::kKodi_enable.def != 0;
    s.readable = kodi::addon::CheckSettingBoolean(ks::kKodi_enable.id, on);
    s.saved[ks::kKodi_enable.row] = on && s.readable;   // an unreadable switch is never taken as on
    return s;
}
void OptionsRead(InputSys* in) { in->settings = Settings::Read(); }
const Settings& Config(const InputSys* in) { return in->settings; }

} // namespace pmkodi

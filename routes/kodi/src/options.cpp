// options.cpp: the add-on's settings (Kodi's add-on settings window)
#include "adapter.h"

namespace pmkodi {

Settings Settings::Read()
{
    Settings s;
    s.readable = kodi::addon::CheckSettingBoolean("enabled", s.enabled);
    s.enabled = s.enabled && s.readable;   // an unreadable switch is never taken as on
    s.smoother = kodi::addon::GetSettingInt("smoother", 0);
    s.quality = kodi::addon::GetSettingInt("quality", 1);
    s.hdr = kodi::addon::GetSettingBoolean("hdr", true);
    s.upscale = kodi::addon::GetSettingInt("upscale", 0);
    s.displayHz = kodi::addon::GetSettingInt("displayhz", 0);
    s.threads = kodi::addon::GetSettingInt("threads", 0);
    s.engine = kodi::addon::GetSettingInt("engine", 0);
    s.hdr21Sdr = kodi::addon::GetSettingBoolean("hdr21sdr", false);
    s.hudLock = kodi::addon::GetSettingInt("hudlock", 0);
    return s;
}
void OptionsRead(InputSys* in) { in->settings = Settings::Read(); }
const Settings& Config(const InputSys* in) { return in->settings; }

} // namespace pmkodi

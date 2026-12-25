// Does the PC run on its battery? Windows and Linux; macOS does not say without a framework of its own (false). Asked by the display's facts
// (platform/display/screen_look.h) and the time accounts of the engines. Contract: tests/contract/load.cpp
#pragma once
#include <filesystem>
#include <fstream>
#include <string>
#ifdef _WIN32
#include "win.h"
#endif

namespace pm::platform {

// Linux's power supplies, one folder each (Documentation/ABI/testing/sysfs-class-power). A laptop charged over USB-C may have no Mains, only a USB whose online is
// 1 or 2. Scope Device = the battery of a mouse or a headset, not the PC's. A USB port that is on while the battery runs down gives power away or takes too little of it
inline bool SuppliesOnBattery(const std::filesystem::path& supplies)
{
    bool battery = false, down = false, usb = false, off = false; std::error_code ec;
    for (const auto& d : std::filesystem::directory_iterator(supplies, ec)) {
        const auto word = [&](const char* file) { std::string s; std::ifstream(d.path() / file) >> s; return s; };
        const std::string type = word("type"), online = word("online");
        if (word("scope") == "Device") continue;
        if (type == "Battery") { if (word("present") != "0") { battery = true; down |= word("status") == "Discharging"; } }
        else if (type == "Mains" || type == "USB" || type == "Wireless") {
            const bool on = !online.empty() && online != "0";
            if (on && type == "Mains") return false;
            (on ? usb : off) = true;
        }
    }
    return battery && (down || (!usb && off));
}

#ifdef _WIN32
inline bool OnBattery() { SYSTEM_POWER_STATUS s{}; return GetSystemPowerStatus(&s) && s.ACLineStatus == 0; }
#else
inline bool OnBattery() { return SuppliesOnBattery("/sys/class/power_supply"); }
#endif

}  // namespace pm::platform

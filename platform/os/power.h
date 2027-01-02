// What does the PC run on? Windows and Linux; macOS does not say without a framework of its own, and Android mostly refuses its folder: Unknown, for who asks more than
// OnBattery, which is then false. Asked by the display's facts
// (platform/display/screen_look.h) and the time accounts of the engines. Contract: tests/contract/load.cpp
#pragma once
#include <filesystem>
#include <fstream>
#include <string>
#ifdef _WIN32
#include "win.h"
#endif

namespace pm::platform {

enum class Supply { Mains, Battery, Unknown };
// Linux's power supplies, one folder each (Documentation/ABI/testing/sysfs-class-power). A laptop charged over USB-C may have no Mains, only a USB whose online is
// 1 or 2. Scope Device = the battery of a mouse or a headset, not the PC's. A USB port that is on while the battery runs down gives power away or takes too little of it
inline Supply SupplyOf(const std::filesystem::path& supplies)
{
    bool battery = false, down = false, usb = false, off = false, unread = false; std::error_code ec;
    std::filesystem::directory_iterator at(supplies, ec), end;
    if (ec) return ec == std::errc::no_such_file_or_directory ? Supply::Mains : Supply::Unknown;   // no such folder: a system without supplies to tell of
    for (; at != end; at.increment(ec)) {
        const auto& d = *at;
        const auto word = [&](const char* file) { std::string s; std::ifstream(d.path() / file) >> s; return s; };
        const std::string type = word("type"), online = word("online");
        if (word("scope") == "Device") continue;
        unread |= type.empty();
        if (type == "Battery") { if (word("present") != "0") { battery = true; down |= word("status") == "Discharging"; } }
        else if (type == "Mains" || type == "USB" || type == "Wireless") {
            const bool on = !online.empty() && online != "0";
            if (on && type == "Mains") return Supply::Mains;
            (on ? usb : off) = true;
        }
    }
    return battery && (down || (!usb && off)) ? Supply::Battery : unread || ec ? Supply::Unknown : Supply::Mains;
}

#ifdef _WIN32
inline Supply SupplyNow() { SYSTEM_POWER_STATUS s{}; return !GetSystemPowerStatus(&s) || s.ACLineStatus > 1 ? Supply::Unknown : s.ACLineStatus ? Supply::Mains : Supply::Battery; }
#elif defined(__APPLE__)
inline Supply SupplyNow() { return Supply::Unknown; }
#else
inline Supply SupplyNow() { return SupplyOf("/sys/class/power_supply"); }
#endif
inline bool OnBattery() { return SupplyNow() == Supply::Battery; }
// has it power for seconds of work nobody asked for? Not where the system says it runs on its battery. Where the system does not say (Android, the Mac), the player knows at most how full the
// battery is, not whether it is charged: from kSpares on it may be running down all the same. percent 0 or less: the player knows of no battery, as on a TV box
inline constexpr int kSpares = 50;   // declared, not measured
inline bool Spares(Supply on, int percent) { return on == Supply::Mains || (on == Supply::Unknown && (percent <= 0 || percent >= kSpares)); }

}  // namespace pm::platform

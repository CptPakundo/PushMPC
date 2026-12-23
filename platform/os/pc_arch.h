// Windows: the PC's processor, whatever this program was built for (schema/components.json catalogue.arch). "" = Windows does not say.
#pragma once
#include "win.h"

namespace pm {
inline const char* PcArch()
{
    USHORT self = 0, host = 0;
    return !IsWow64Process2(GetCurrentProcess(), &self, &host) ? "" : host == IMAGE_FILE_MACHINE_ARM64 ? "arm64" : "x64";
}
}  // namespace pm

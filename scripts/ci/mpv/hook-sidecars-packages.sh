vulkaninfo --summary 2>/dev/null | grep -E "deviceName|driverInfo" | head -4 || true

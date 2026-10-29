#pragma once

#include "ClickEngine.h"

#include <cstdint>

// Everything the main window remembers between runs, kept in %APPDATA%\AKClicker\settings.ini.
struct Settings {
    uint32_t hours = 0;
    uint32_t minutes = 0;
    uint32_t seconds = 0;
    uint32_t milliseconds = 100;
    ak::MouseButton button = ak::MouseButton::Left;
    ak::ClickType clickType = ak::ClickType::Single;
    bool repeatForever = true;
    uint32_t repeatTimes = 1;
    bool fixedPosition = false;
    int x = 0;
    int y = 0;
    UINT hotkeyVk = VK_F6;
    UINT hotkeyMods = 0;  // MOD_ALT, MOD_CONTROL, MOD_SHIFT, MOD_WIN
    bool hasWindowPosition = false;
    int windowX = 0;
    int windowY = 0;

    uint64_t IntervalMs() const;
    ak::ClickConfig ToClickConfig() const;
};

Settings LoadSettings();
void SaveSettings(const Settings& settings);

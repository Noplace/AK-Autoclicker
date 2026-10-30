#pragma once

#include "ClickEngine.h"

#include <cstdint>

enum class RepeatMode { Times, UntilStopped, WhileHeld };

// Everything the main window remembers between runs, kept in %APPDATA%\AKClicker\settings.ini.
struct Settings {
    bool useCps = false;  // rate given as clicks per second instead of an interval
    uint32_t hours = 0;
    uint32_t minutes = 0;
    uint32_t seconds = 0;
    uint32_t milliseconds = 100;
    uint32_t cps = 20;
    bool randomTiming = false;
    uint32_t randomPercent = 20;
    ak::MouseButton button = ak::MouseButton::Left;
    ak::ClickType clickType = ak::ClickType::Single;
    bool holdPress = false;  // hold each press for holdMs, for games that check the button once per frame
    uint32_t holdMs = 20;
    RepeatMode repeatMode = RepeatMode::UntilStopped;
    uint32_t repeatTimes = 1;
    bool fixedPosition = false;
    int x = 0;
    int y = 0;
    UINT hotkeyVk = VK_F6;
    UINT hotkeyMods = 0;  // MOD_ALT, MOD_CONTROL, MOD_SHIFT, MOD_WIN
    bool alwaysOnTop = false;
    bool hideInTray = false;
    uint32_t measuredMaxCps = 0;  // result of the last speed test, 0 = never measured
    bool hasWindowPosition = false;
    int windowX = 0;
    int windowY = 0;

    uint64_t IntervalMs() const;
    ak::ClickConfig ToClickConfig() const;
};

Settings LoadSettings();
void SaveSettings(const Settings& settings);

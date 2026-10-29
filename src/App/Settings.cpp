#include "Settings.h"

#include <climits>
#include <cwchar>
#include <string>

namespace {

constexpr wchar_t kSection[] = L"AKClicker";

std::wstring SettingsPath(bool createFolder) {
    wchar_t appData[MAX_PATH];
    const DWORD length = GetEnvironmentVariableW(L"APPDATA", appData, MAX_PATH);
    if (length == 0 || length >= MAX_PATH) return {};
    const std::wstring folder = std::wstring(appData) + L"\\AKClicker";
    if (createFolder) CreateDirectoryW(folder.c_str(), nullptr);
    return folder + L"\\settings.ini";
}

// GetPrivateProfileInt can't read negative numbers, which window and click positions need.
long long ReadNumber(const std::wstring& path, const wchar_t* key, long long fallback, long long min, long long max) {
    wchar_t text[32];
    GetPrivateProfileStringW(kSection, key, L"", text, 32, path.c_str());
    wchar_t* end = nullptr;
    const long long value = std::wcstoll(text, &end, 10);
    if (end == text || *end != L'\0' || value < min || value > max) return fallback;
    return value;
}

void WriteNumber(const std::wstring& path, const wchar_t* key, long long value) {
    WritePrivateProfileStringW(kSection, key, std::to_wstring(value).c_str(), path.c_str());
}

}  // namespace

uint64_t Settings::IntervalMs() const {
    return ((uint64_t(hours) * 60 + minutes) * 60 + seconds) * 1000 + milliseconds;
}

ak::ClickConfig Settings::ToClickConfig() const {
    ak::ClickConfig config;
    config.intervalUs = double(IntervalMs()) * 1000.0;
    config.button = button;
    config.type = clickType;
    config.repeatCount = repeatForever ? 0 : repeatTimes;
    config.useFixedPosition = fixedPosition;
    config.position = POINT{x, y};
    return config;
}

Settings LoadSettings() {
    Settings s;
    const std::wstring path = SettingsPath(false);
    if (path.empty() || GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) return s;

    constexpr long long kMaxField = 999999;
    s.hours = uint32_t(ReadNumber(path, L"Hours", s.hours, 0, kMaxField));
    s.minutes = uint32_t(ReadNumber(path, L"Minutes", s.minutes, 0, kMaxField));
    s.seconds = uint32_t(ReadNumber(path, L"Seconds", s.seconds, 0, kMaxField));
    s.milliseconds = uint32_t(ReadNumber(path, L"Milliseconds", s.milliseconds, 0, kMaxField));
    s.button = ak::MouseButton(ReadNumber(path, L"Button", int(s.button), 0, 2));
    s.clickType = ak::ClickType(ReadNumber(path, L"ClickType", int(s.clickType), 0, 1));
    s.repeatForever = ReadNumber(path, L"RepeatForever", s.repeatForever, 0, 1) != 0;
    s.repeatTimes = uint32_t(ReadNumber(path, L"RepeatTimes", s.repeatTimes, 1, 999999999));
    s.fixedPosition = ReadNumber(path, L"FixedPosition", s.fixedPosition, 0, 1) != 0;
    s.x = int(ReadNumber(path, L"X", s.x, -100000, 100000));
    s.y = int(ReadNumber(path, L"Y", s.y, -100000, 100000));
    s.hotkeyVk = UINT(ReadNumber(path, L"HotkeyKey", s.hotkeyVk, 1, 254));
    s.hotkeyMods = UINT(ReadNumber(path, L"HotkeyModifiers", s.hotkeyMods, 0, MOD_ALT | MOD_CONTROL | MOD_SHIFT | MOD_WIN));
    const long long windowX = ReadNumber(path, L"WindowX", LLONG_MIN, -100000, 100000);
    const long long windowY = ReadNumber(path, L"WindowY", LLONG_MIN, -100000, 100000);
    s.hasWindowPosition = windowX != LLONG_MIN && windowY != LLONG_MIN;
    if (s.hasWindowPosition) {
        s.windowX = int(windowX);
        s.windowY = int(windowY);
    }
    return s;
}

void SaveSettings(const Settings& s) {
    const std::wstring path = SettingsPath(true);
    if (path.empty()) return;
    WriteNumber(path, L"Hours", s.hours);
    WriteNumber(path, L"Minutes", s.minutes);
    WriteNumber(path, L"Seconds", s.seconds);
    WriteNumber(path, L"Milliseconds", s.milliseconds);
    WriteNumber(path, L"Button", int(s.button));
    WriteNumber(path, L"ClickType", int(s.clickType));
    WriteNumber(path, L"RepeatForever", s.repeatForever);
    WriteNumber(path, L"RepeatTimes", s.repeatTimes);
    WriteNumber(path, L"FixedPosition", s.fixedPosition);
    WriteNumber(path, L"X", s.x);
    WriteNumber(path, L"Y", s.y);
    WriteNumber(path, L"HotkeyKey", s.hotkeyVk);
    WriteNumber(path, L"HotkeyModifiers", s.hotkeyMods);
    if (s.hasWindowPosition) {
        WriteNumber(path, L"WindowX", s.windowX);
        WriteNumber(path, L"WindowY", s.windowY);
    }
}

// AK Autoclicker: the main window.

#include "ClickEngine.h"
#include "Settings.h"
#include "SpeedTest.h"
#include "resource.h"
#include "version.h"

#include <commctrl.h>
#include <shellapi.h>

#include <cstdio>
#include <string>

#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "shell32.lib")

namespace {

constexpr wchar_t kWindowTitle[] = L"AK Autoclicker";
constexpr int kStartStopHotkeyId = 1;
constexpr int kCancelPickHotkeyId = 2;
constexpr UINT_PTR kStatusTimerId = 1;
constexpr UINT kTrayIconId = 1;
constexpr UINT WM_APP_PICKED = WM_APP + 1;     // wParam = x, lParam = y
constexpr UINT WM_APP_PICK_DONE = WM_APP + 2;
constexpr UINT WM_APP_HOLD_RELEASED = WM_APP + 3;
constexpr UINT WM_APP_TRAY = WM_APP + 4;

enum class PickState { Off, WaitingForDown, WaitingForUp };

HINSTANCE g_instance = nullptr;
HWND g_dialog = nullptr;
ak::ClickEngine g_engine;
Settings g_settings;
bool g_hotkeyRegistered = false;
bool g_wasRunning = false;

HHOOK g_pickHook = nullptr;
PickState g_pickState = PickState::Off;
Settings g_beforePick;

HHOOK g_holdHook = nullptr;  // watches for the hotkey being released in "while held" mode

bool g_inTray = false;
UINT g_taskbarCreated = 0;
HICON g_trayIcon = nullptr;
HICON g_smallIcon = nullptr;
HICON g_bigIcon = nullptr;
std::wstring g_status;

// Clicks per second over the last full second while running; negative until one second has passed.
double g_currentRate = -1.0;
uint64_t g_rateSampleClicks = 0;
double g_rateSampleSeconds = 0.0;

// --- small helpers ---------------------------------------------------------------------------

bool IsChecked(int id) {
    return IsDlgButtonChecked(g_dialog, id) == BST_CHECKED;
}

bool IsBusy() {
    return g_engine.IsRunning() || g_pickHook != nullptr || speedtest::IsRunning();
}

std::wstring HotkeyName(UINT vk, UINT mods) {
    std::wstring name;
    if (mods & MOD_CONTROL) name += L"Ctrl+";
    if (mods & MOD_ALT) name += L"Alt+";
    if (mods & MOD_SHIFT) name += L"Shift+";
    if (mods & MOD_WIN) name += L"Win+";
    if (vk >= VK_F1 && vk <= VK_F24) return name + L"F" + std::to_wstring(vk - VK_F1 + 1);

    LONG scanCode = LONG(MapVirtualKeyW(vk, MAPVK_VK_TO_VSC)) << 16;
    switch (vk) {  // keys that share a scan code with the number pad need the extended bit
    case VK_INSERT: case VK_DELETE: case VK_HOME: case VK_END: case VK_PRIOR: case VK_NEXT:
    case VK_LEFT: case VK_RIGHT: case VK_UP: case VK_DOWN: case VK_DIVIDE: case VK_NUMLOCK:
        scanCode |= 1 << 24;
        break;
    }
    wchar_t keyName[64];
    if (GetKeyNameTextW(scanCode, keyName, 64) > 0) return name + keyName;
    return name + L"Key " + std::to_wstring(vk);
}

std::wstring CurrentHotkeyName() {
    return HotkeyName(g_settings.hotkeyVk, g_settings.hotkeyMods);
}

// The hotkey control uses HOTKEYF_* flags, RegisterHotKey uses MOD_* flags.
UINT HotkeyFlagsToMods(BYTE flags) {
    return (flags & HOTKEYF_ALT ? MOD_ALT : 0) | (flags & HOTKEYF_CONTROL ? MOD_CONTROL : 0) |
           (flags & HOTKEYF_SHIFT ? MOD_SHIFT : 0);
}

BYTE ModsToHotkeyFlags(UINT mods) {
    return BYTE((mods & MOD_ALT ? HOTKEYF_ALT : 0) | (mods & MOD_CONTROL ? HOTKEYF_CONTROL : 0) |
                (mods & MOD_SHIFT ? HOTKEYF_SHIFT : 0));
}

std::wstring ClickCount(uint64_t clicks) {
    return std::to_wstring(clicks) + (clicks == 1 ? L" click" : L" clicks");
}

// --- tray icon -------------------------------------------------------------------------------

NOTIFYICONDATAW TrayData() {
    NOTIFYICONDATAW data{sizeof(data)};
    data.hWnd = g_dialog;
    data.uID = kTrayIconId;
    return data;
}

void SetTrayTip(NOTIFYICONDATAW& data) {
    data.uFlags |= NIF_TIP;
    swprintf_s(data.szTip, L"%s - %s", kWindowTitle, g_status.c_str());
}

void AddTrayIcon() {
    NOTIFYICONDATAW data = TrayData();
    data.uFlags = NIF_ICON | NIF_MESSAGE;
    data.uCallbackMessage = WM_APP_TRAY;
    if (!g_trayIcon) LoadIconMetric(g_instance, MAKEINTRESOURCEW(IDI_APP), LIM_SMALL, &g_trayIcon);
    data.hIcon = g_trayIcon;
    SetTrayTip(data);
    Shell_NotifyIconW(NIM_ADD, &data);
}

void RemoveTrayIcon() {
    NOTIFYICONDATAW data = TrayData();
    Shell_NotifyIconW(NIM_DELETE, &data);
}

void HideToTray() {
    AddTrayIcon();
    ShowWindow(g_dialog, SW_HIDE);
    g_inTray = true;
}

void RestoreFromTray() {
    if (!g_inTray) return;
    g_inTray = false;
    RemoveTrayIcon();
    ShowWindow(g_dialog, SW_SHOW);
    ShowWindow(g_dialog, SW_RESTORE);
    SetForegroundWindow(g_dialog);
}

void ShowTrayMenu() {
    POINT point;
    GetCursorPos(&point);
    const HMENU menu = CreatePopupMenu();
    AppendMenuW(menu, MF_STRING, IDM_TRAY_TOGGLE, g_engine.IsRunning() ? L"Stop" : L"Start");
    AppendMenuW(menu, MF_STRING, IDM_TRAY_SHOW, L"Show");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, IDM_TRAY_EXIT, L"Exit");
    SetForegroundWindow(g_dialog);  // without this the menu doesn't close when clicking elsewhere
    TrackPopupMenu(menu, TPM_RIGHTBUTTON, point.x, point.y, 0, g_dialog, nullptr);
    PostMessageW(g_dialog, WM_NULL, 0, 0);
    DestroyMenu(menu);
}

void SetStatus(const std::wstring& text) {
    if (text == g_status) return;
    g_status = text;
    SetDlgItemTextW(g_dialog, IDC_STATUS, text.c_str());
    if (g_inTray) {
        NOTIFYICONDATAW data = TrayData();
        SetTrayTip(data);
        Shell_NotifyIconW(NIM_MODIFY, &data);
    }
}

std::wstring ReadyText() {
    if (g_settings.repeatMode == RepeatMode::WhileHeld) return L"Hold " + CurrentHotkeyName() + L" to click";
    return L"Ready";
}

// --- settings <-> controls -------------------------------------------------------------------

void UpdateMeasuredLabel() {
    std::wstring text;
    if (g_settings.measuredMaxCps) text = L"Max " + std::to_wstring(g_settings.measuredMaxCps) + L"/s";
    SetDlgItemTextW(g_dialog, IDC_MEASURED, text.c_str());
}

void WriteControls(const Settings& s) {
    CheckRadioButton(g_dialog, IDC_MODE_INTERVAL, IDC_MODE_CPS, s.useCps ? IDC_MODE_CPS : IDC_MODE_INTERVAL);
    SetDlgItemInt(g_dialog, IDC_HOURS, s.hours, FALSE);
    SetDlgItemInt(g_dialog, IDC_MINUTES, s.minutes, FALSE);
    SetDlgItemInt(g_dialog, IDC_SECONDS, s.seconds, FALSE);
    SetDlgItemInt(g_dialog, IDC_MILLISECONDS, s.milliseconds, FALSE);
    SetDlgItemInt(g_dialog, IDC_CPS, s.cps, FALSE);
    CheckDlgButton(g_dialog, IDC_RANDOM, s.randomTiming ? BST_CHECKED : BST_UNCHECKED);
    SetDlgItemInt(g_dialog, IDC_RANDOM_PERCENT, s.randomPercent, FALSE);
    SendDlgItemMessageW(g_dialog, IDC_BUTTON, CB_SETCURSEL, WPARAM(s.button), 0);
    SendDlgItemMessageW(g_dialog, IDC_CLICK_TYPE, CB_SETCURSEL, WPARAM(s.clickType), 0);
    CheckDlgButton(g_dialog, IDC_HOLD, s.holdPress ? BST_CHECKED : BST_UNCHECKED);
    SetDlgItemInt(g_dialog, IDC_HOLD_MS, s.holdMs, FALSE);
    const int repeatIds[] = {IDC_REPEAT_TIMES_RADIO, IDC_REPEAT_FOREVER, IDC_REPEAT_HOLD};
    for (int i = 0; i < 3; ++i) {
        CheckDlgButton(g_dialog, repeatIds[i], int(s.repeatMode) == i ? BST_CHECKED : BST_UNCHECKED);
    }
    SetDlgItemInt(g_dialog, IDC_REPEAT_TIMES, s.repeatTimes, FALSE);
    CheckRadioButton(g_dialog, IDC_POS_CURRENT, IDC_POS_FIXED, s.fixedPosition ? IDC_POS_FIXED : IDC_POS_CURRENT);
    SetDlgItemInt(g_dialog, IDC_X, UINT(s.x), TRUE);
    SetDlgItemInt(g_dialog, IDC_Y, UINT(s.y), TRUE);
    CheckDlgButton(g_dialog, IDC_TOPMOST, s.alwaysOnTop ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(g_dialog, IDC_TRAY, s.hideInTray ? BST_CHECKED : BST_UNCHECKED);
    UpdateMeasuredLabel();
}

bool ReadUnsigned(int id, uint32_t& value) {
    wchar_t text[16];
    GetDlgItemTextW(g_dialog, id, text, 16);
    if (!text[0]) {  // an empty interval field means 0, like OP Auto Clicker
        value = 0;
        return true;
    }
    BOOL ok = FALSE;
    value = GetDlgItemInt(g_dialog, id, &ok, FALSE);
    return ok != FALSE;
}

// Reads every control into `out`; on a bad value leaves `out` untouched and explains in `error`.
// Fields that belong to an option that isn't selected are kept if valid but never cause an error.
bool ReadControls(Settings& out, std::wstring& error) {
    Settings s = out;
    s.useCps = IsChecked(IDC_MODE_CPS);
    Settings interval = s;
    const bool intervalOk = ReadUnsigned(IDC_HOURS, interval.hours) && ReadUnsigned(IDC_MINUTES, interval.minutes) &&
                            ReadUnsigned(IDC_SECONDS, interval.seconds) &&
                            ReadUnsigned(IDC_MILLISECONDS, interval.milliseconds);
    if (intervalOk) {
        s.hours = interval.hours;
        s.minutes = interval.minutes;
        s.seconds = interval.seconds;
        s.milliseconds = interval.milliseconds;
    }
    uint32_t cps = 0;
    const bool cpsOk = ReadUnsigned(IDC_CPS, cps) && cps >= 1 && cps <= 1000000;
    if (cpsOk) s.cps = cps;

    if (s.useCps && !cpsOk) {
        error = L"Clicks per second must be from 1 to 1000000";
        return false;
    }
    if (!s.useCps && !intervalOk) {
        error = L"The click interval must be whole numbers";
        return false;
    }
    if (!s.useCps && interval.IntervalMs() == 0) {
        error = L"The click interval must be at least 1 ms";
        return false;
    }

    s.randomTiming = IsChecked(IDC_RANDOM);
    uint32_t percent = 0;
    const bool percentOk = ReadUnsigned(IDC_RANDOM_PERCENT, percent) && percent >= 1 && percent <= 90;
    if (percentOk) s.randomPercent = percent;
    if (s.randomTiming && !percentOk) {
        error = L"Randomize timing needs a percentage from 1 to 90";
        return false;
    }

    s.button = ak::MouseButton(SendDlgItemMessageW(g_dialog, IDC_BUTTON, CB_GETCURSEL, 0, 0));
    s.clickType = ak::ClickType(SendDlgItemMessageW(g_dialog, IDC_CLICK_TYPE, CB_GETCURSEL, 0, 0));

    s.holdPress = IsChecked(IDC_HOLD);
    uint32_t holdMs = 0;
    const bool holdOk = ReadUnsigned(IDC_HOLD_MS, holdMs) && holdMs >= 1 && holdMs <= 1000;
    if (holdOk) s.holdMs = holdMs;
    if (s.holdPress && !holdOk) {
        error = L"Hold each click needs 1 to 1000 ms";
        return false;
    }

    s.repeatMode = IsChecked(IDC_REPEAT_TIMES_RADIO) ? RepeatMode::Times
                   : IsChecked(IDC_REPEAT_HOLD)      ? RepeatMode::WhileHeld
                                                     : RepeatMode::UntilStopped;
    uint32_t times = 0;
    const bool timesOk = ReadUnsigned(IDC_REPEAT_TIMES, times) && times >= 1;
    if (timesOk) s.repeatTimes = times;
    if (s.repeatMode == RepeatMode::Times && !timesOk) {
        error = L"Repeat needs a number of times, 1 or more";
        return false;
    }

    s.fixedPosition = IsChecked(IDC_POS_FIXED);
    BOOL okX = FALSE, okY = FALSE;
    const int x = int(GetDlgItemInt(g_dialog, IDC_X, &okX, TRUE));
    const int y = int(GetDlgItemInt(g_dialog, IDC_Y, &okY, TRUE));
    if (okX && okY) {
        s.x = x;
        s.y = y;
    } else if (s.fixedPosition) {
        error = L"Enter X and Y, or use Pick location";
        return false;
    }

    out = s;
    return true;
}

// --- enabling and status ---------------------------------------------------------------------

void UpdateControls() {
    const bool running = g_engine.IsRunning();
    const bool editable = !IsBusy();
    for (int id : {IDC_MODE_INTERVAL, IDC_MODE_CPS, IDC_MEASURE, IDC_RANDOM, IDC_BUTTON, IDC_CLICK_TYPE, IDC_HOLD,
                   IDC_REPEAT_TIMES_RADIO, IDC_REPEAT_FOREVER, IDC_REPEAT_HOLD, IDC_POS_CURRENT, IDC_POS_FIXED,
                   IDC_PICK, IDC_START, IDC_HOTKEY_SETTING}) {
        EnableWindow(GetDlgItem(g_dialog, id), editable);
    }
    const bool cps = IsChecked(IDC_MODE_CPS);
    for (int id : {IDC_HOURS, IDC_MINUTES, IDC_SECONDS, IDC_MILLISECONDS}) {
        EnableWindow(GetDlgItem(g_dialog, id), editable && !cps);
    }
    EnableWindow(GetDlgItem(g_dialog, IDC_CPS), editable && cps);
    EnableWindow(GetDlgItem(g_dialog, IDC_RANDOM_PERCENT), editable && IsChecked(IDC_RANDOM));
    EnableWindow(GetDlgItem(g_dialog, IDC_HOLD_MS), editable && IsChecked(IDC_HOLD));
    EnableWindow(GetDlgItem(g_dialog, IDC_REPEAT_TIMES), editable && IsChecked(IDC_REPEAT_TIMES_RADIO));
    EnableWindow(GetDlgItem(g_dialog, IDC_X), editable && IsChecked(IDC_POS_FIXED));
    EnableWindow(GetDlgItem(g_dialog, IDC_Y), editable && IsChecked(IDC_POS_FIXED));
    EnableWindow(GetDlgItem(g_dialog, IDC_STOP), running && !speedtest::IsRunning());

    // A disabled control can't keep keyboard focus; hand it to whichever of Start/Stop is usable.
    const HWND focus = GetFocus();
    if (!focus || !IsWindowEnabled(focus)) {
        const HWND target = GetDlgItem(g_dialog, running ? IDC_STOP : IDC_START);
        if (IsWindowEnabled(target)) SendMessageW(g_dialog, WM_NEXTDLGCTL, WPARAM(target), TRUE);
    }
}

void UpdateHotkeyLabels() {
    const std::wstring name = CurrentHotkeyName();
    SetDlgItemTextW(g_dialog, IDC_START, (L"Start (" + name + L")").c_str());
    SetDlgItemTextW(g_dialog, IDC_STOP, (L"Stop (" + name + L")").c_str());
}

void RegisterStartStopHotkey() {
    if (g_hotkeyRegistered) UnregisterHotKey(g_dialog, kStartStopHotkeyId);
    g_hotkeyRegistered =
        RegisterHotKey(g_dialog, kStartStopHotkeyId, g_settings.hotkeyMods | MOD_NOREPEAT, g_settings.hotkeyVk) != FALSE;
    UpdateHotkeyLabels();
    if (!g_hotkeyRegistered) SetStatus(CurrentHotkeyName() + L" is used by another program");
}

void UnregisterStartStopHotkey() {
    if (g_hotkeyRegistered) UnregisterHotKey(g_dialog, kStartStopHotkeyId);
    g_hotkeyRegistered = false;
}

void StopHoldWatch() {
    if (g_holdHook) UnhookWindowsHookEx(g_holdHook);
    g_holdHook = nullptr;
}

void OnStatusTimer() {
    if (g_pickHook) {  // show where the click would land while the user is choosing
        POINT point;
        if (GetCursorPos(&point)) {
            SetDlgItemInt(g_dialog, IDC_X, UINT(point.x), TRUE);
            SetDlgItemInt(g_dialog, IDC_Y, UINT(point.y), TRUE);
        }
        return;
    }
    if (speedtest::IsRunning()) return;

    const ak::ClickStats stats = g_engine.Stats();
    if (g_engine.IsRunning()) {
        if (stats.elapsedSeconds - g_rateSampleSeconds >= 1.0) {
            g_currentRate = double(stats.clicks - g_rateSampleClicks) / (stats.elapsedSeconds - g_rateSampleSeconds);
            g_rateSampleClicks = stats.clicks;
            g_rateSampleSeconds = stats.elapsedSeconds;
        }
        std::wstring text = L"Clicking: " + ClickCount(stats.clicks);
        const double rate = g_currentRate >= 0 ? g_currentRate
                            : stats.elapsedSeconds >= 0.3 ? double(stats.clicks) / stats.elapsedSeconds
                                                          : -1.0;
        if (rate >= 0) {
            wchar_t rateText[32];
            swprintf_s(rateText, L", %.0f/s", rate);
            text += rateText;
        }
        SetStatus(text);
    } else if (g_wasRunning) {
        g_wasRunning = false;
        StopHoldWatch();
        UpdateControls();
        switch (g_engine.LastStopReason()) {
        case ak::StopReason::RepeatDone: SetStatus(L"Done: " + ClickCount(stats.clicks)); break;
        case ak::StopReason::InputBlocked: SetStatus(L"Blocked: run as administrator to click that window"); break;
        default: SetStatus(L"Stopped after " + ClickCount(stats.clicks)); break;
        }
    }
}

// --- start / stop ----------------------------------------------------------------------------

// Watches for the hotkey's key being let go while clicking in "while hotkey is held" mode.
LRESULT CALLBACK HoldKeyboardProc(int code, WPARAM wParam, LPARAM lParam) {
    if (code == HC_ACTION && (wParam == WM_KEYUP || wParam == WM_SYSKEYUP)) {
        const auto* info = reinterpret_cast<const KBDLLHOOKSTRUCT*>(lParam);
        if (info->vkCode == g_settings.hotkeyVk) PostMessageW(g_dialog, WM_APP_HOLD_RELEASED, 0, 0);
    }
    return CallNextHookEx(nullptr, code, wParam, lParam);
}

void StopClicking() {
    g_engine.Stop();
    StopHoldWatch();
    OnStatusTimer();
}

void StartClicking(bool fromHotkey) {
    if (IsBusy()) return;
    std::wstring error;
    if (!ReadControls(g_settings, error)) {
        SetStatus(error);
        MessageBeep(MB_ICONWARNING);
        return;
    }
    const bool hold = g_settings.repeatMode == RepeatMode::WhileHeld;
    if (hold && !fromHotkey) {
        SetStatus(ReadyText());
        return;
    }
    SaveSettings(g_settings);

    if (hold) g_holdHook = SetWindowsHookExW(WH_KEYBOARD_LL, HoldKeyboardProc, g_instance, 0);
    if (!g_engine.Start(g_settings.ToClickConfig())) {
        StopHoldWatch();
        SetStatus(L"Could not start clicking");
        return;
    }
    g_wasRunning = true;
    g_currentRate = -1.0;
    g_rateSampleClicks = 0;
    g_rateSampleSeconds = 0.0;
    UpdateControls();
    SetStatus(L"Clicking...");

    // A very quick tap can be over before the release watch was in place.
    if (hold && !(GetAsyncKeyState(int(g_settings.hotkeyVk)) & 0x8000)) StopClicking();
}

// --- pick location ---------------------------------------------------------------------------

// Swallows the next real left click anywhere on screen (both the press and the release, so the
// window underneath never sees half a click) and reports where it happened.
LRESULT CALLBACK PickMouseProc(int code, WPARAM wParam, LPARAM lParam) {
    if (code == HC_ACTION) {
        const auto* info = reinterpret_cast<const MSLLHOOKSTRUCT*>(lParam);
        if (!(info->flags & LLMHF_INJECTED)) {
            if (wParam == WM_LBUTTONDOWN && g_pickState == PickState::WaitingForDown) {
                g_pickState = PickState::WaitingForUp;
                PostMessageW(g_dialog, WM_APP_PICKED, WPARAM(LONG_PTR(info->pt.x)), LPARAM(info->pt.y));
                return 1;
            }
            if (wParam == WM_LBUTTONUP && g_pickState == PickState::WaitingForUp) {
                g_pickState = PickState::Off;
                PostMessageW(g_dialog, WM_APP_PICK_DONE, 0, 0);
                return 1;
            }
        }
    }
    return CallNextHookEx(nullptr, code, wParam, lParam);
}

void EndPick(bool cancelled) {
    if (!g_pickHook) return;
    UnhookWindowsHookEx(g_pickHook);
    g_pickHook = nullptr;
    g_pickState = PickState::Off;
    UnregisterHotKey(g_dialog, kCancelPickHotkeyId);
    if (cancelled) {
        WriteControls(g_beforePick);
        SetStatus(L"Pick cancelled");
    }
    UpdateControls();
}

void BeginPick() {
    if (IsBusy()) return;
    std::wstring ignored;
    ReadControls(g_settings, ignored);
    g_beforePick = g_settings;

    g_pickHook = SetWindowsHookExW(WH_MOUSE_LL, PickMouseProc, g_instance, 0);
    if (!g_pickHook) {
        SetStatus(L"Could not watch the mouse");
        return;
    }
    g_pickState = PickState::WaitingForDown;
    RegisterHotKey(g_dialog, kCancelPickHotkeyId, MOD_NOREPEAT, VK_ESCAPE);
    CheckRadioButton(g_dialog, IDC_POS_CURRENT, IDC_POS_FIXED, IDC_POS_FIXED);
    UpdateControls();
    SetStatus(L"Click anywhere to pick. Esc cancels");
}

void OnPicked(int x, int y) {
    g_settings.fixedPosition = true;
    g_settings.x = x;
    g_settings.y = y;
    CheckRadioButton(g_dialog, IDC_POS_CURRENT, IDC_POS_FIXED, IDC_POS_FIXED);
    SetDlgItemInt(g_dialog, IDC_X, UINT(x), TRUE);
    SetDlgItemInt(g_dialog, IDC_Y, UINT(y), TRUE);
    SetStatus(L"Picked " + std::to_wstring(x) + L", " + std::to_wstring(y));
    SaveSettings(g_settings);
}

// --- speed test ------------------------------------------------------------------------------

void BeginSpeedTest() {
    if (IsBusy()) return;
    if (MessageBoxW(g_dialog,
                    L"The speed test clicks a small test window for a few seconds to find the fastest rate this PC "
                    L"delivers without losing clicks. Your mouse is moved there while it runs.\n\nPress Esc to cancel at any time.",
                    L"Find max speed", MB_OKCANCEL | MB_ICONINFORMATION) != IDOK) {
        return;
    }
    std::wstring ignored;
    ReadControls(g_settings, ignored);
    if (!speedtest::Begin(g_instance, g_dialog, g_engine)) {
        SetStatus(L"Could not start the speed test");
        return;
    }
    UpdateControls();
    SetStatus(L"Testing click speed... Esc cancels");
}

void OnSpeedTestDone(uint32_t best, SpeedTestResult result) {
    UpdateControls();
    switch (result) {
    case SpeedTestResult::Cancelled: SetStatus(L"Speed test cancelled"); return;
    case SpeedTestResult::Covered: SetStatus(L"Speed test stopped: something covered the test window"); return;
    case SpeedTestResult::Blocked: SetStatus(L"Speed test stopped: Windows blocked the clicks"); return;
    case SpeedTestResult::Finished: break;
    }
    if (!best) {
        SetStatus(L"Clicks were lost even at 1000/s");
        return;
    }
    g_settings.measuredMaxCps = best;
    g_settings.useCps = true;
    g_settings.cps = best;
    CheckRadioButton(g_dialog, IDC_MODE_INTERVAL, IDC_MODE_CPS, IDC_MODE_CPS);
    SetDlgItemInt(g_dialog, IDC_CPS, best, FALSE);
    UpdateMeasuredLabel();
    UpdateControls();
    SaveSettings(g_settings);
    SetStatus(L"Max without losing clicks: " + std::to_wstring(best) + L"/s (now selected)");
}

// --- hotkey setting dialog -------------------------------------------------------------------

INT_PTR CALLBACK HotkeyDialogProc(HWND dialog, UINT message, WPARAM wParam, LPARAM) {
    switch (message) {
    case WM_INITDIALOG:
        SendDlgItemMessageW(dialog, IDC_HOTKEY_EDIT, HKM_SETHOTKEY,
                            MAKEWORD(g_settings.hotkeyVk, ModsToHotkeyFlags(g_settings.hotkeyMods)), 0);
        return TRUE;
    case WM_COMMAND:
        if (LOWORD(wParam) == IDOK) {
            const WORD hotkey = WORD(SendDlgItemMessageW(dialog, IDC_HOTKEY_EDIT, HKM_GETHOTKEY, 0, 0));
            if (LOBYTE(hotkey) == 0) {
                MessageBeep(MB_ICONWARNING);
                return TRUE;
            }
            g_settings.hotkeyVk = LOBYTE(hotkey);
            g_settings.hotkeyMods = HotkeyFlagsToMods(HIBYTE(hotkey));
            EndDialog(dialog, IDOK);
            return TRUE;
        }
        if (LOWORD(wParam) == IDCANCEL) {
            EndDialog(dialog, IDCANCEL);
            return TRUE;
        }
        break;
    }
    return FALSE;
}

void ShowHotkeySetting() {
    // While the dialog is open the current hotkey must not be registered, or pressing it there
    // would toggle clicking instead of reaching the hotkey box.
    UnregisterStartStopHotkey();
    if (DialogBoxParamW(g_instance, MAKEINTRESOURCEW(IDD_HOTKEY), g_dialog, HotkeyDialogProc, 0) == IDOK) {
        SaveSettings(g_settings);
    }
    RegisterStartStopHotkey();
    if (g_hotkeyRegistered) SetStatus(L"Hotkey: " + CurrentHotkeyName());
}

// --- main dialog -----------------------------------------------------------------------------

// Title bar and taskbar icons at the size the window's current monitor wants.
void SetWindowIcons() {
    const UINT dpi = GetDpiForWindow(g_dialog);
    HICON small = nullptr, big = nullptr;
    LoadIconWithScaleDown(g_instance, MAKEINTRESOURCEW(IDI_APP), GetSystemMetricsForDpi(SM_CXSMICON, dpi),
                          GetSystemMetricsForDpi(SM_CYSMICON, dpi), &small);
    LoadIconWithScaleDown(g_instance, MAKEINTRESOURCEW(IDI_APP), GetSystemMetricsForDpi(SM_CXICON, dpi),
                          GetSystemMetricsForDpi(SM_CYICON, dpi), &big);
    SendMessageW(g_dialog, WM_SETICON, ICON_SMALL, LPARAM(small));
    SendMessageW(g_dialog, WM_SETICON, ICON_BIG, LPARAM(big));
    if (g_smallIcon) DestroyIcon(g_smallIcon);
    if (g_bigIcon) DestroyIcon(g_bigIcon);
    g_smallIcon = small;
    g_bigIcon = big;
}

void ApplyAlwaysOnTop() {
    SetWindowPos(g_dialog, g_settings.alwaysOnTop ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
}

void InitDialog(HWND dialog) {
    g_dialog = dialog;
    SetWindowIcons();
    for (const wchar_t* item : {L"Left", L"Right", L"Middle"}) {
        SendDlgItemMessageW(dialog, IDC_BUTTON, CB_ADDSTRING, 0, LPARAM(item));
    }
    for (const wchar_t* item : {L"Single", L"Double"}) {
        SendDlgItemMessageW(dialog, IDC_CLICK_TYPE, CB_ADDSTRING, 0, LPARAM(item));
    }
    for (int id : {IDC_HOURS, IDC_MINUTES, IDC_SECONDS, IDC_MILLISECONDS}) {
        SendDlgItemMessageW(dialog, id, EM_LIMITTEXT, 6, 0);
    }
    SendDlgItemMessageW(dialog, IDC_CPS, EM_LIMITTEXT, 7, 0);
    SendDlgItemMessageW(dialog, IDC_RANDOM_PERCENT, EM_LIMITTEXT, 2, 0);
    SendDlgItemMessageW(dialog, IDC_HOLD_MS, EM_LIMITTEXT, 4, 0);
    SendDlgItemMessageW(dialog, IDC_REPEAT_TIMES, EM_LIMITTEXT, 9, 0);
    SendDlgItemMessageW(dialog, IDC_X, EM_LIMITTEXT, 7, 0);
    SendDlgItemMessageW(dialog, IDC_Y, EM_LIMITTEXT, 7, 0);
    WriteControls(g_settings);

    // Only restore the saved position if it is still on a connected monitor.
    if (g_settings.hasWindowPosition &&
        MonitorFromPoint(POINT{g_settings.windowX + 40, g_settings.windowY + 10}, MONITOR_DEFAULTTONULL)) {
        SetWindowPos(dialog, nullptr, g_settings.windowX, g_settings.windowY, 0, 0, SWP_NOSIZE | SWP_NOZORDER);
    }
    ApplyAlwaysOnTop();

    g_taskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
    SetStatus(ReadyText());
    RegisterStartStopHotkey();
    SetTimer(dialog, kStatusTimerId, 100, nullptr);
    UpdateControls();
}

void CloseDialog() {
    speedtest::Cancel();
    g_engine.Stop();
    StopHoldWatch();
    EndPick(true);
    std::wstring ignored;
    ReadControls(g_settings, ignored);  // keeps the last valid values if a field is bad
    RECT rect;
    if (!g_inTray && !IsIconic(g_dialog) && GetWindowRect(g_dialog, &rect)) {
        g_settings.hasWindowPosition = true;
        g_settings.windowX = rect.left;
        g_settings.windowY = rect.top;
    }
    SaveSettings(g_settings);
    UnregisterStartStopHotkey();
    if (g_inTray) RemoveTrayIcon();
    EndDialog(g_dialog, 0);
}

void OnCheckbox(int id) {
    if (id == IDC_TOPMOST) {
        g_settings.alwaysOnTop = IsChecked(IDC_TOPMOST);
        ApplyAlwaysOnTop();
    } else if (id == IDC_TRAY) {
        g_settings.hideInTray = IsChecked(IDC_TRAY);
    }
    SaveSettings(g_settings);
}

INT_PTR CALLBACK MainDialogProc(HWND dialog, UINT message, WPARAM wParam, LPARAM lParam) {
    if (message == g_taskbarCreated && g_taskbarCreated) {  // Explorer restarted: put the tray icon back
        if (g_inTray) AddTrayIcon();
        return TRUE;
    }

    switch (message) {
    case WM_INITDIALOG:
        InitDialog(dialog);
        return FALSE;  // focus was set by UpdateControls
    case WM_COMMAND:
        switch (LOWORD(wParam)) {
        case IDC_START: StartClicking(false); return TRUE;
        case IDC_STOP: StopClicking(); return TRUE;
        case IDC_PICK: BeginPick(); return TRUE;
        case IDC_MEASURE: BeginSpeedTest(); return TRUE;
        case IDC_HOTKEY_SETTING: ShowHotkeySetting(); return TRUE;
        case IDC_TOPMOST:
        case IDC_TRAY:
            if (HIWORD(wParam) == BN_CLICKED) OnCheckbox(LOWORD(wParam));
            return TRUE;
        case IDC_REPEAT_TIMES_RADIO:
        case IDC_REPEAT_FOREVER:
        case IDC_REPEAT_HOLD:
            if (HIWORD(wParam) == BN_CLICKED) {
                g_settings.repeatMode = IsChecked(IDC_REPEAT_TIMES_RADIO) ? RepeatMode::Times
                                        : IsChecked(IDC_REPEAT_HOLD)      ? RepeatMode::WhileHeld
                                                                          : RepeatMode::UntilStopped;
                UpdateControls();
                SetStatus(ReadyText());
            }
            return TRUE;
        case IDC_MODE_INTERVAL:
        case IDC_MODE_CPS:
        case IDC_RANDOM:
        case IDC_HOLD:
        case IDC_POS_CURRENT:
        case IDC_POS_FIXED:
            if (HIWORD(wParam) == BN_CLICKED) UpdateControls();
            return TRUE;
        case IDM_TRAY_TOGGLE:
            if (g_engine.IsRunning()) StopClicking();
            else StartClicking(false);
            return TRUE;
        case IDM_TRAY_SHOW: RestoreFromTray(); return TRUE;
        case IDM_TRAY_EXIT: CloseDialog(); return TRUE;
        case IDCANCEL: return TRUE;  // Esc must not close the window; the close button sends WM_CLOSE
        }
        break;
    case WM_DPICHANGED:
        SetWindowIcons();
        break;  // the dialog manager still rescales the layout
    case WM_SYSCOMMAND:
        if ((wParam & 0xFFF0) == SC_MINIMIZE && g_settings.hideInTray) {
            HideToTray();
            SetWindowLongPtrW(dialog, DWLP_MSGRESULT, 0);
            return TRUE;
        }
        break;
    case WM_APP_TRAY:
        if (LOWORD(lParam) == WM_LBUTTONUP) RestoreFromTray();
        else if (LOWORD(lParam) == WM_RBUTTONUP) ShowTrayMenu();
        return TRUE;
    case WM_HOTKEY:
        if (wParam == kStartStopHotkeyId) {
            if (g_engine.IsRunning() && !speedtest::IsRunning()) StopClicking();
            else StartClicking(true);
        } else if (wParam == kCancelPickHotkeyId) {
            EndPick(true);
        }
        return TRUE;
    case WM_APP_HOLD_RELEASED:
        if (g_holdHook) StopClicking();
        return TRUE;
    case WM_APP_PICKED:
        OnPicked(int(LONG_PTR(wParam)), int(lParam));
        return TRUE;
    case WM_APP_PICK_DONE:
        EndPick(false);
        return TRUE;
    case WM_APP_SPEED_TEST_DONE:
        OnSpeedTestDone(uint32_t(wParam), SpeedTestResult(lParam));
        return TRUE;
    case WM_TIMER:
        if (wParam == kStatusTimerId) OnStatusTimer();
        return TRUE;
    case WM_CLOSE:
        CloseDialog();
        return TRUE;
    }
    return FALSE;
}

}  // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int) {
    // One copy at a time: a second one couldn't register the hotkey anyway.
    const HANDLE mutex = CreateMutexW(nullptr, FALSE, L"AKClicker.SingleInstance");
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        if (const HWND existing = FindWindowW(L"#32770", kWindowTitle)) {
            ShowWindow(existing, SW_SHOW);
            ShowWindow(existing, SW_RESTORE);
            SetForegroundWindow(existing);
        }
        return 0;
    }

    g_instance = instance;
    INITCOMMONCONTROLSEX controls{sizeof(controls), ICC_STANDARD_CLASSES | ICC_HOTKEY_CLASS};
    InitCommonControlsEx(&controls);
    g_settings = LoadSettings();
    DialogBoxParamW(instance, MAKEINTRESOURCEW(IDD_MAIN), nullptr, MainDialogProc, 0);
    if (mutex) CloseHandle(mutex);
    return 0;
}

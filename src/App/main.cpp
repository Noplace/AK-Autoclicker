// AK Autoclicker: the main window.

#include "ClickEngine.h"
#include "Settings.h"
#include "resource.h"

#include <commctrl.h>

#include <cstdio>
#include <string>

#pragma comment(lib, "comctl32.lib")

namespace {

constexpr wchar_t kWindowTitle[] = L"AK Autoclicker";
constexpr int kStartStopHotkeyId = 1;
constexpr int kCancelPickHotkeyId = 2;
constexpr UINT_PTR kStatusTimerId = 1;
constexpr UINT WM_APP_PICKED = WM_APP + 1;     // wParam = x, lParam = y
constexpr UINT WM_APP_PICK_DONE = WM_APP + 2;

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

// --- small helpers ---------------------------------------------------------------------------

void SetStatus(const std::wstring& text) {
    SetDlgItemTextW(g_dialog, IDC_STATUS, text.c_str());
}

bool IsChecked(int id) {
    return IsDlgButtonChecked(g_dialog, id) == BST_CHECKED;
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

// The hotkey control uses HOTKEYF_* flags, RegisterHotKey uses MOD_* flags.
UINT HotkeyFlagsToMods(BYTE flags) {
    return (flags & HOTKEYF_ALT ? MOD_ALT : 0) | (flags & HOTKEYF_CONTROL ? MOD_CONTROL : 0) |
           (flags & HOTKEYF_SHIFT ? MOD_SHIFT : 0);
}

BYTE ModsToHotkeyFlags(UINT mods) {
    return BYTE((mods & MOD_ALT ? HOTKEYF_ALT : 0) | (mods & MOD_CONTROL ? HOTKEYF_CONTROL : 0) |
                (mods & MOD_SHIFT ? HOTKEYF_SHIFT : 0));
}

// --- settings <-> controls -------------------------------------------------------------------

void WriteControls(const Settings& s) {
    SetDlgItemInt(g_dialog, IDC_HOURS, s.hours, FALSE);
    SetDlgItemInt(g_dialog, IDC_MINUTES, s.minutes, FALSE);
    SetDlgItemInt(g_dialog, IDC_SECONDS, s.seconds, FALSE);
    SetDlgItemInt(g_dialog, IDC_MILLISECONDS, s.milliseconds, FALSE);
    SendDlgItemMessageW(g_dialog, IDC_BUTTON, CB_SETCURSEL, WPARAM(s.button), 0);
    SendDlgItemMessageW(g_dialog, IDC_CLICK_TYPE, CB_SETCURSEL, WPARAM(s.clickType), 0);
    CheckRadioButton(g_dialog, IDC_REPEAT_TIMES_RADIO, IDC_REPEAT_FOREVER,
                     s.repeatForever ? IDC_REPEAT_FOREVER : IDC_REPEAT_TIMES_RADIO);
    SetDlgItemInt(g_dialog, IDC_REPEAT_TIMES, s.repeatTimes, FALSE);
    CheckRadioButton(g_dialog, IDC_POS_CURRENT, IDC_POS_FIXED, s.fixedPosition ? IDC_POS_FIXED : IDC_POS_CURRENT);
    SetDlgItemInt(g_dialog, IDC_X, UINT(s.x), TRUE);
    SetDlgItemInt(g_dialog, IDC_Y, UINT(s.y), TRUE);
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
bool ReadControls(Settings& out, std::wstring& error) {
    Settings s = out;
    if (!ReadUnsigned(IDC_HOURS, s.hours) || !ReadUnsigned(IDC_MINUTES, s.minutes) ||
        !ReadUnsigned(IDC_SECONDS, s.seconds) || !ReadUnsigned(IDC_MILLISECONDS, s.milliseconds)) {
        error = L"The click interval must be whole numbers";
        return false;
    }
    if (s.IntervalMs() == 0) {
        error = L"The click interval must be at least 1 ms";
        return false;
    }

    s.button = ak::MouseButton(SendDlgItemMessageW(g_dialog, IDC_BUTTON, CB_GETCURSEL, 0, 0));
    s.clickType = ak::ClickType(SendDlgItemMessageW(g_dialog, IDC_CLICK_TYPE, CB_GETCURSEL, 0, 0));

    s.repeatForever = IsChecked(IDC_REPEAT_FOREVER);
    if (!s.repeatForever && (!ReadUnsigned(IDC_REPEAT_TIMES, s.repeatTimes) || s.repeatTimes == 0)) {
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
    const bool editable = !running && g_pickHook == nullptr;
    for (int id : {IDC_HOURS, IDC_MINUTES, IDC_SECONDS, IDC_MILLISECONDS, IDC_BUTTON, IDC_CLICK_TYPE,
                   IDC_REPEAT_TIMES_RADIO, IDC_REPEAT_FOREVER, IDC_POS_CURRENT, IDC_POS_FIXED, IDC_PICK,
                   IDC_START, IDC_HOTKEY_SETTING}) {
        EnableWindow(GetDlgItem(g_dialog, id), editable);
    }
    EnableWindow(GetDlgItem(g_dialog, IDC_REPEAT_TIMES), editable && IsChecked(IDC_REPEAT_TIMES_RADIO));
    EnableWindow(GetDlgItem(g_dialog, IDC_X), editable && IsChecked(IDC_POS_FIXED));
    EnableWindow(GetDlgItem(g_dialog, IDC_Y), editable && IsChecked(IDC_POS_FIXED));
    EnableWindow(GetDlgItem(g_dialog, IDC_STOP), running);

    // A disabled control can't keep keyboard focus; hand it to whichever of Start/Stop is usable.
    const HWND focus = GetFocus();
    if (!focus || !IsWindowEnabled(focus)) {
        const HWND target = GetDlgItem(g_dialog, running ? IDC_STOP : IDC_START);
        if (IsWindowEnabled(target)) SendMessageW(g_dialog, WM_NEXTDLGCTL, WPARAM(target), TRUE);
    }
}

void UpdateHotkeyLabels() {
    const std::wstring name = HotkeyName(g_settings.hotkeyVk, g_settings.hotkeyMods);
    SetDlgItemTextW(g_dialog, IDC_START, (L"Start (" + name + L")").c_str());
    SetDlgItemTextW(g_dialog, IDC_STOP, (L"Stop (" + name + L")").c_str());
}

void RegisterStartStopHotkey() {
    if (g_hotkeyRegistered) UnregisterHotKey(g_dialog, kStartStopHotkeyId);
    g_hotkeyRegistered =
        RegisterHotKey(g_dialog, kStartStopHotkeyId, g_settings.hotkeyMods | MOD_NOREPEAT, g_settings.hotkeyVk) != FALSE;
    UpdateHotkeyLabels();
    if (!g_hotkeyRegistered) {
        SetStatus(HotkeyName(g_settings.hotkeyVk, g_settings.hotkeyMods) + L" is used by another program");
    }
}

void UnregisterStartStopHotkey() {
    if (g_hotkeyRegistered) UnregisterHotKey(g_dialog, kStartStopHotkeyId);
    g_hotkeyRegistered = false;
}

std::wstring ClickCount(uint64_t clicks) {
    return std::to_wstring(clicks) + (clicks == 1 ? L" click" : L" clicks");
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

    const ak::ClickStats stats = g_engine.Stats();
    if (g_engine.IsRunning()) {
        std::wstring text = L"Clicking: " + ClickCount(stats.clicks);
        if (stats.elapsedSeconds >= 0.5) {
            wchar_t rate[32];
            swprintf_s(rate, L" (%.0f/s)", double(stats.clicks) / stats.elapsedSeconds);
            text += rate;
        }
        SetStatus(text);
    } else if (g_wasRunning) {
        g_wasRunning = false;
        UpdateControls();
        switch (g_engine.LastStopReason()) {
        case ak::StopReason::RepeatDone: SetStatus(L"Done: " + ClickCount(stats.clicks)); break;
        case ak::StopReason::InputBlocked: SetStatus(L"Blocked: run as administrator to click that window"); break;
        default: SetStatus(L"Stopped after " + ClickCount(stats.clicks)); break;
        }
    }
}

// --- start / stop ----------------------------------------------------------------------------

void StartClicking() {
    if (g_engine.IsRunning() || g_pickHook) return;
    std::wstring error;
    if (!ReadControls(g_settings, error)) {
        SetStatus(error);
        MessageBeep(MB_ICONWARNING);
        return;
    }
    SaveSettings(g_settings);
    if (!g_engine.Start(g_settings.ToClickConfig())) {
        SetStatus(L"Could not start clicking");
        return;
    }
    g_wasRunning = true;
    UpdateControls();
    SetStatus(L"Clicking...");
}

void StopClicking() {
    g_engine.Stop();
    OnStatusTimer();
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
    if (g_pickHook || g_engine.IsRunning()) return;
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
    if (g_hotkeyRegistered) SetStatus(L"Hotkey: " + HotkeyName(g_settings.hotkeyVk, g_settings.hotkeyMods));
}

// --- main dialog -----------------------------------------------------------------------------

void InitDialog(HWND dialog) {
    g_dialog = dialog;
    for (const wchar_t* item : {L"Left", L"Right", L"Middle"}) {
        SendDlgItemMessageW(dialog, IDC_BUTTON, CB_ADDSTRING, 0, LPARAM(item));
    }
    for (const wchar_t* item : {L"Single", L"Double"}) {
        SendDlgItemMessageW(dialog, IDC_CLICK_TYPE, CB_ADDSTRING, 0, LPARAM(item));
    }
    for (int id : {IDC_HOURS, IDC_MINUTES, IDC_SECONDS, IDC_MILLISECONDS}) {
        SendDlgItemMessageW(dialog, id, EM_LIMITTEXT, 6, 0);
    }
    SendDlgItemMessageW(dialog, IDC_REPEAT_TIMES, EM_LIMITTEXT, 9, 0);
    SendDlgItemMessageW(dialog, IDC_X, EM_LIMITTEXT, 7, 0);
    SendDlgItemMessageW(dialog, IDC_Y, EM_LIMITTEXT, 7, 0);
    WriteControls(g_settings);

    // Only restore the saved position if it is still on a connected monitor.
    if (g_settings.hasWindowPosition &&
        MonitorFromPoint(POINT{g_settings.windowX + 40, g_settings.windowY + 10}, MONITOR_DEFAULTTONULL)) {
        SetWindowPos(dialog, nullptr, g_settings.windowX, g_settings.windowY, 0, 0, SWP_NOSIZE | SWP_NOZORDER);
    }

    RegisterStartStopHotkey();
    SetTimer(dialog, kStatusTimerId, 100, nullptr);
    UpdateControls();
}

void CloseDialog() {
    g_engine.Stop();
    EndPick(true);
    std::wstring ignored;
    ReadControls(g_settings, ignored);  // keeps the last valid values if a field is bad
    RECT rect;
    if (!IsIconic(g_dialog) && GetWindowRect(g_dialog, &rect)) {
        g_settings.hasWindowPosition = true;
        g_settings.windowX = rect.left;
        g_settings.windowY = rect.top;
    }
    SaveSettings(g_settings);
    UnregisterStartStopHotkey();
    EndDialog(g_dialog, 0);
}

INT_PTR CALLBACK MainDialogProc(HWND dialog, UINT message, WPARAM wParam, LPARAM lParam) {
    switch (message) {
    case WM_INITDIALOG:
        InitDialog(dialog);
        return FALSE;  // focus was set by UpdateControls
    case WM_COMMAND:
        switch (LOWORD(wParam)) {
        case IDC_START: StartClicking(); return TRUE;
        case IDC_STOP: StopClicking(); return TRUE;
        case IDC_PICK: BeginPick(); return TRUE;
        case IDC_HOTKEY_SETTING: ShowHotkeySetting(); return TRUE;
        case IDC_REPEAT_TIMES_RADIO:
        case IDC_REPEAT_FOREVER:
        case IDC_POS_CURRENT:
        case IDC_POS_FIXED:
            if (HIWORD(wParam) == BN_CLICKED) UpdateControls();
            return TRUE;
        case IDCANCEL: return TRUE;  // Esc must not close the window; the close button sends WM_CLOSE
        }
        break;
    case WM_HOTKEY:
        if (wParam == kStartStopHotkeyId) {
            if (g_engine.IsRunning()) StopClicking();
            else StartClicking();
        } else if (wParam == kCancelPickHotkeyId) {
            EndPick(true);
        }
        return TRUE;
    case WM_APP_PICKED:
        OnPicked(int(LONG_PTR(wParam)), int(lParam));
        return TRUE;
    case WM_APP_PICK_DONE:
        EndPick(false);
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

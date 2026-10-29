#include "SpeedTest.h"

#include <algorithm>
#include <cwchar>
#include <iterator>

namespace speedtest {
namespace {

constexpr wchar_t kClassName[] = L"AKSpeedTestWindow";
constexpr uint32_t kRates[] = {1000, 1500, 2000, 2500, 3000, 4000, 5000, 6500, 8000, 10000, 13000, 16000, 20000};
// Long enough for a rate the PC can't sustain to build a visible backlog (0.3 s let 2500/s pass on
// a PC that falls behind at that rate within a few seconds).
constexpr double kStepSeconds = 0.6;
constexpr double kMaxLateMs = 25.0;  // clicks still arriving this long after sending stopped = a backlog
constexpr double kQuietMs = 100.0;   // no clicks for this long ends a step
constexpr double kStepTimeoutMs = 3000.0;
constexpr UINT_PTR kTimerId = 1;
constexpr int kEscapeHotkeyId = 1;

enum class Phase { Off, Clicking, Settling };

struct State {
    HWND owner = nullptr;
    HWND window = nullptr;
    ak::ClickEngine* engine = nullptr;
    Phase phase = Phase::Off;
    size_t step = 0;
    uint32_t best = 0;
    uint64_t received = 0;
    uint64_t receivedAtStepStart = 0;
    int64_t lastClickQpc = 0;
    int64_t stepStartQpc = 0;
    int64_t frequency = 1;
    POINT savedCursor{};
    HFONT font = nullptr;
};

State g;

int64_t QpcNow() {
    LARGE_INTEGER value;
    QueryPerformanceCounter(&value);
    return value.QuadPart;
}

double MsBetween(int64_t from, int64_t to) {
    return double(to - from) * 1000.0 / double(g.frequency);
}

void Finish(SpeedTestResult result) {
    if (g.phase == Phase::Off) return;
    g.phase = Phase::Off;
    g.engine->Stop();
    KillTimer(g.window, kTimerId);
    UnregisterHotKey(g.window, kEscapeHotkeyId);
    DestroyWindow(g.window);
    g.window = nullptr;
    if (g.font) DeleteObject(g.font);
    g.font = nullptr;
    SetCursorPos(g.savedCursor.x, g.savedCursor.y);
    PostMessageW(g.owner, WM_APP_SPEED_TEST_DONE, WPARAM(g.best), LPARAM(result));
}

void StartStep() {
    const uint32_t rate = kRates[g.step];
    RECT client;
    GetClientRect(g.window, &client);
    POINT center{client.right / 2, client.bottom / 2};
    ClientToScreen(g.window, &center);

    ak::ClickConfig config;
    config.intervalUs = 1e6 / rate;
    config.repeatCount = std::max<uint64_t>(200, uint64_t(rate * kStepSeconds));
    config.useFixedPosition = true;
    config.position = center;
    config.lockWindow = g.window;

    InvalidateRect(g.window, nullptr, TRUE);
    UpdateWindow(g.window);
    g.receivedAtStepStart = g.received;
    g.stepStartQpc = QpcNow();
    g.phase = Phase::Clicking;
    if (!g.engine->Start(config)) Finish(SpeedTestResult::Blocked);
}

// Runs whenever the test window's queue is empty; while clicks are flooding in it simply waits.
void OnTimer() {
    const int64_t now = QpcNow();
    if (g.phase == Phase::Clicking) {
        if (g.engine->IsRunning()) {
            if (MsBetween(g.stepStartQpc, now) > kStepTimeoutMs) g.engine->Stop();
            return;
        }
        switch (g.engine->LastStopReason()) {
        case ak::StopReason::LockLost: Finish(SpeedTestResult::Covered); return;
        case ak::StopReason::InputBlocked: Finish(SpeedTestResult::Blocked); return;
        default: break;
        }
        g.phase = Phase::Settling;
        return;
    }

    if (g.phase != Phase::Settling) return;
    const ak::ClickStats stats = g.engine->Stats();
    const int64_t lastActivity = std::max(g.lastClickQpc, stats.finishedQpc);
    if (MsBetween(lastActivity, now) < kQuietMs && MsBetween(stats.finishedQpc, now) < kStepTimeoutMs) return;

    const uint64_t received = g.received - g.receivedAtStepStart;
    const double lateMs = g.lastClickQpc > stats.finishedQpc ? MsBetween(stats.finishedQpc, g.lastClickQpc) : 0.0;
    if (received < stats.clicks || lateMs > kMaxLateMs) {
        Finish(SpeedTestResult::Finished);
        return;
    }
    g.best = kRates[g.step];
    if (++g.step == std::size(kRates)) {
        Finish(SpeedTestResult::Finished);
        return;
    }
    StartStep();
}

void Paint(HWND hwnd) {
    PAINTSTRUCT ps;
    const HDC dc = BeginPaint(hwnd, &ps);
    RECT client;
    GetClientRect(hwnd, &client);
    FillRect(dc, &client, GetSysColorBrush(COLOR_WINDOW));
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, GetSysColor(COLOR_WINDOWTEXT));
    const HGDIOBJ oldFont = SelectObject(dc, g.font);

    wchar_t text[256];
    swprintf_s(text, L"Finding the max click speed\n\nTesting %u clicks/s\nBest so far: %u clicks/s\n\nKeep the mouse still. Esc cancels.",
               g.step < std::size(kRates) ? kRates[g.step] : 0, g.best);
    const int pad = MulDiv(14, int(GetDpiForWindow(hwnd)), 96);
    RECT area{pad, pad, client.right - pad, client.bottom - pad};
    DrawTextW(dc, text, -1, &area, DT_LEFT | DT_TOP | DT_WORDBREAK | DT_NOPREFIX);

    SelectObject(dc, oldFont);
    EndPaint(hwnd, &ps);
}

LRESULT CALLBACK WndProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    switch (message) {
    case WM_LBUTTONDOWN:
        ++g.received;
        g.lastClickQpc = QpcNow();
        return 0;
    case WM_MOUSEACTIVATE:
        return MA_NOACTIVATE;  // being clicked must not pull focus around
    case WM_TIMER:
        OnTimer();
        return 0;
    case WM_HOTKEY:
        if (wParam == kEscapeHotkeyId) Finish(SpeedTestResult::Cancelled);
        return 0;
    case WM_PAINT:
        Paint(hwnd);
        return 0;
    }
    return DefWindowProcW(hwnd, message, wParam, lParam);
}

}  // namespace

bool Begin(HINSTANCE instance, HWND owner, ak::ClickEngine& engine) {
    if (g.phase != Phase::Off || engine.IsRunning()) return false;

    static bool registered = false;
    if (!registered) {
        WNDCLASSEXW wc{sizeof(wc)};
        wc.lpfnWndProc = WndProc;
        wc.hInstance = instance;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = kClassName;
        registered = RegisterClassExW(&wc) != 0;
        if (!registered) return false;
    }

    LARGE_INTEGER frequency;
    QueryPerformanceFrequency(&frequency);
    g = State{};
    g.owner = owner;
    g.engine = &engine;
    g.frequency = frequency.QuadPart;
    GetCursorPos(&g.savedCursor);

    // Centre the test window on the monitor the main window is on.
    const int dpi = int(GetDpiForWindow(owner));
    const int width = MulDiv(340, dpi, 96);
    const int height = MulDiv(170, dpi, 96);
    MONITORINFO monitor{sizeof(monitor)};
    GetMonitorInfoW(MonitorFromWindow(owner, MONITOR_DEFAULTTONEAREST), &monitor);
    const RECT& work = monitor.rcWork;
    g.window = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, kClassName, L"AK Speed Test",
                               WS_POPUP | WS_BORDER, work.left + (work.right - work.left - width) / 2,
                               work.top + (work.bottom - work.top - height) / 2, width, height, owner, nullptr,
                               instance, nullptr);
    if (!g.window) return false;
    g.font = CreateFontW(-MulDiv(11, dpi, 72), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                         OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
    ShowWindow(g.window, SW_SHOWNOACTIVATE);
    RegisterHotKey(g.window, kEscapeHotkeyId, MOD_NOREPEAT, VK_ESCAPE);
    SetTimer(g.window, kTimerId, 15, nullptr);
    StartStep();
    return g.phase != Phase::Off;
}

bool IsRunning() {
    return g.phase != Phase::Off;
}

void Cancel() {
    Finish(SpeedTestResult::Cancelled);
}

}  // namespace speedtest

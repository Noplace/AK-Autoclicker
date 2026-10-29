// AK Bench: a window that counts the mouse clicks it actually receives, to measure any autoclicker.
// Options: --pos <x>,<y>  --size <w>,<h>  --topmost  --report <file> (keeps the latest numbers in a text file)

#include "../Common/version.h"

#include <windows.h>
#include <shellapi.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <string>

#pragma comment(lib, "shell32.lib")

namespace {

constexpr wchar_t kTitle[] = L"AK Bench";
constexpr int kBuckets = 11;  // ten finished 100 ms buckets plus the one being filled

int64_t QpcNow() {
    LARGE_INTEGER value;
    QueryPerformanceCounter(&value);
    return value.QuadPart;
}

// Clicks per second over the last full second, counted in 100 ms buckets.
struct Meter {
    int64_t frequency = 0;
    int64_t bucketTicks = 0;
    int64_t current = 0;  // index of the bucket being filled
    uint32_t counts[kBuckets]{};
    uint32_t rolling = 0;
    uint32_t peak = 0;
    uint64_t total = 0;
    uint64_t perButton[3]{};
    int64_t first = 0;
    int64_t last = 0;

    void Reset() {
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        *this = Meter{};
        frequency = f.QuadPart;
        bucketTicks = frequency / 10;
        current = QpcNow() / bucketTicks;
    }

    void Advance(int64_t now) {
        const int64_t bucket = now / bucketTicks;
        if (bucket == current) return;
        for (int64_t i = current + 1; i <= bucket && i <= current + kBuckets; ++i) counts[i % kBuckets] = 0;
        current = bucket;
        uint32_t sum = 0;
        for (int i = 1; i < kBuckets; ++i) sum += counts[(current - i) % kBuckets];
        rolling = sum;
        peak = std::max(peak, sum);
    }

    void Add(int button, int64_t now) {
        Advance(now);
        ++counts[current % kBuckets];
        ++total;
        ++perButton[button];
        if (!first) first = now;
        last = now;
    }

    double Average() const {
        return last > first ? double(total - 1) * double(frequency) / double(last - first) : 0.0;
    }
};

Meter g_meter;
std::wstring g_reportPath;
int64_t g_lastRefresh = 0;
HFONT g_bigFont = nullptr;
HFONT g_font = nullptr;

void CreateFonts(HWND hwnd) {
    if (g_bigFont) DeleteObject(g_bigFont);
    if (g_font) DeleteObject(g_font);
    const int dpi = int(GetDpiForWindow(hwnd));
    g_bigFont = CreateFontW(-MulDiv(40, dpi, 72), 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                            CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
    g_font = CreateFontW(-MulDiv(12, dpi, 72), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                         CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
}

void WriteReport() {
    if (g_reportPath.empty()) return;
    FILE* file = nullptr;
    if (_wfopen_s(&file, g_reportPath.c_str(), L"w") != 0 || !file) return;
    std::fwprintf(file, L"total=%llu\nleft=%llu\nright=%llu\nmiddle=%llu\nlast_second=%u\npeak_second=%u\naverage=%.1f\n",
                  g_meter.total, g_meter.perButton[0], g_meter.perButton[1], g_meter.perButton[2], g_meter.rolling,
                  g_meter.peak, g_meter.Average());
    std::fclose(file);
}

void Paint(HWND hwnd) {
    PAINTSTRUCT ps;
    const HDC target = BeginPaint(hwnd, &ps);
    RECT client;
    GetClientRect(hwnd, &client);

    // Draw off-screen first so the numbers don't flicker while they update.
    const HDC dc = CreateCompatibleDC(target);
    const HBITMAP bitmap = CreateCompatibleBitmap(target, client.right, client.bottom);
    const HGDIOBJ oldBitmap = SelectObject(dc, bitmap);
    FillRect(dc, &client, static_cast<HBRUSH>(GetStockObject(WHITE_BRUSH)));
    SetBkMode(dc, TRANSPARENT);

    const int pad = MulDiv(16, int(GetDpiForWindow(hwnd)), 96);
    RECT area{client.left + pad, client.top + pad, client.right - pad, client.bottom - pad};
    wchar_t text[256];

    const HGDIOBJ oldFont = SelectObject(dc, g_bigFont);
    swprintf_s(text, L"%u clicks/s", g_meter.rolling);
    area.top += DrawTextW(dc, text, -1, &area, DT_LEFT | DT_TOP | DT_SINGLELINE);

    SelectObject(dc, g_font);
    swprintf_s(text,
               L"over the last second\n\n"
               L"Peak: %u clicks/s\nAverage: %.0f clicks/s\nTotal: %llu  (left %llu, right %llu, middle %llu)\n\n"
               L"Point an autoclicker at this window. Space or R resets, Esc closes.",
               g_meter.peak, g_meter.Average(), g_meter.total, g_meter.perButton[0], g_meter.perButton[1],
               g_meter.perButton[2]);
    DrawTextW(dc, text, -1, &area, DT_LEFT | DT_TOP | DT_WORDBREAK);

    BitBlt(target, 0, 0, client.right, client.bottom, dc, 0, 0, SRCCOPY);
    SelectObject(dc, oldFont);
    SelectObject(dc, oldBitmap);
    DeleteObject(bitmap);
    DeleteDC(dc);
    EndPaint(hwnd, &ps);
}

// Called from the click handlers as well as the timer: during a flood of clicks the message queue
// is never empty, so WM_TIMER and WM_PAINT alone would never arrive.
void Refresh(HWND hwnd, int64_t now) {
    if (now - g_lastRefresh < g_meter.frequency / 10) return;
    g_lastRefresh = now;
    g_meter.Advance(now);
    InvalidateRect(hwnd, nullptr, FALSE);
    UpdateWindow(hwnd);
    WriteReport();
}

void OnClick(HWND hwnd, int button) {
    const int64_t now = QpcNow();
    g_meter.Add(button, now);
    Refresh(hwnd, now);
}

LRESULT CALLBACK WndProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    switch (message) {
    case WM_CREATE:
        CreateFonts(hwnd);
        SetTimer(hwnd, 1, 100, nullptr);
        return 0;
    case WM_DPICHANGED: {
        CreateFonts(hwnd);
        const RECT* suggested = reinterpret_cast<const RECT*>(lParam);
        SetWindowPos(hwnd, nullptr, suggested->left, suggested->top, suggested->right - suggested->left,
                     suggested->bottom - suggested->top, SWP_NOZORDER | SWP_NOACTIVATE);
        return 0;
    }
    case WM_LBUTTONDOWN: OnClick(hwnd, 0); return 0;
    case WM_RBUTTONDOWN: OnClick(hwnd, 1); return 0;
    case WM_MBUTTONDOWN: OnClick(hwnd, 2); return 0;
    case WM_TIMER: Refresh(hwnd, QpcNow()); return 0;
    case WM_KEYDOWN:
        if (wParam == VK_SPACE || wParam == 'R') {
            g_meter.Reset();
            InvalidateRect(hwnd, nullptr, FALSE);
            WriteReport();
        } else if (wParam == VK_ESCAPE) {
            DestroyWindow(hwnd);
        }
        return 0;
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: Paint(hwnd); return 0;
    case WM_DESTROY:
        g_meter.Advance(QpcNow());
        WriteReport();
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, message, wParam, lParam);
}

}  // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int showCommand) {
    int x = CW_USEDEFAULT, y = CW_USEDEFAULT, width = 640, height = 420;
    DWORD exStyle = 0;
    int argc = 0;
    wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    for (int i = 1; argv && i < argc; ++i) {
        const std::wstring arg = argv[i];
        const wchar_t* value = i + 1 < argc ? argv[i + 1] : L"";
        if (arg == L"--pos" && swscanf_s(value, L"%d,%d", &x, &y) == 2) ++i;
        else if (arg == L"--size" && swscanf_s(value, L"%d,%d", &width, &height) == 2) ++i;
        else if (arg == L"--report" && *value) g_reportPath = argv[++i];
        else if (arg == L"--topmost") exStyle |= WS_EX_TOPMOST;
    }
    LocalFree(argv);

    g_meter.Reset();

    // No CS_DBLCLKS: a double click then arrives as two separate button-down messages.
    WNDCLASSEXW wc{sizeof(wc)};
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = WndProc;
    wc.hInstance = instance;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(IDI_APP));
    wc.hIconSm = static_cast<HICON>(LoadImageW(instance, MAKEINTRESOURCEW(IDI_APP), IMAGE_ICON,
                                               GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0));
    wc.lpszClassName = L"AKBenchWindow";
    RegisterClassExW(&wc);

    const HWND hwnd = CreateWindowExW(exStyle, wc.lpszClassName, kTitle, WS_OVERLAPPEDWINDOW, x, y, width, height,
                                      nullptr, nullptr, instance, nullptr);
    if (!hwnd) return 1;
    ShowWindow(hwnd, showCommand);

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return 0;
}

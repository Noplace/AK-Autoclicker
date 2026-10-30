// Console front end for the click engine: used to try settings and measure speed before the GUI exists.

#include "ClickEngine.h"

#include <cstdio>
#include <cwchar>
#include <cwctype>
#include <string>

namespace {

DWORD g_mainThreadId = 0;

struct Options {
    ak::ClickConfig click;
    double durationSeconds = 0.0;  // 0 = interactive, started and stopped with the hotkey
    UINT hotkey = VK_F6;
    std::wstring lockTitle;
};

void PrintUsage() {
    std::fputws(
        L"Usage: AKClickerCli [options]\n"
        L"  --cps <n>          clicks per second (default 10)\n"
        L"  --interval <ms>    milliseconds between clicks, fractions allowed (e.g. 0.25)\n"
        L"  --button <b>       left, right or middle (default left)\n"
        L"  --double           double click each time\n"
        L"  --hold <ms>        hold each press this long, for games that check the button once per frame\n"
        L"  --count <n>        stop after n clicks (default: until stopped)\n"
        L"  --at <x>,<y>       click at this screen position instead of at the cursor\n"
        L"  --lock <title>     stop as soon as the window with this title is not under the click point\n"
        L"  --precise          exact spacing between clicks (uses more CPU)\n"
        L"  --random <pct>     make each interval randomly up to pct percent shorter or longer (1-90)\n"
        L"  --batch <n>        most clicks per SendInput call, 1-4096 (default 8)\n"
        L"  --duration <s>     start right away, stop after s seconds and print a summary\n"
        L"  --hotkey <key>     start/stop hotkey, F1-F24 (default F6)\n",
        stdout);
}

bool ParseDouble(const wchar_t* text, double& out) {
    wchar_t* end = nullptr;
    out = std::wcstod(text, &end);
    return end != text && *end == L'\0' && out > 0.0;
}

bool ParseCount(const wchar_t* text, uint64_t& out) {
    if (!std::iswdigit(text[0])) return false;
    wchar_t* end = nullptr;
    out = std::wcstoull(text, &end, 10);
    return *end == L'\0';
}

bool ParseHotkey(const wchar_t* text, UINT& vk) {
    if (text[0] != L'F' && text[0] != L'f') return false;
    uint64_t n = 0;
    if (!ParseCount(text + 1, n) || n < 1 || n > 24) return false;
    vk = VK_F1 + UINT(n) - 1;
    return true;
}

bool ParseArgs(int argc, wchar_t** argv, Options& options) {
    ak::ClickConfig& click = options.click;
    click.intervalUs = 1e6 / 10;

    for (int i = 1; i < argc; ++i) {
        const std::wstring arg = argv[i];
        const wchar_t* value = i + 1 < argc ? argv[i + 1] : nullptr;
        bool ok = true;
        bool usedValue = true;
        double number = 0.0;
        uint64_t count = 0;

        if (arg == L"--cps") {
            ok = value && ParseDouble(value, number);
            click.intervalUs = 1e6 / number;
        } else if (arg == L"--interval") {
            ok = value && ParseDouble(value, number);
            click.intervalUs = number * 1000.0;
        } else if (arg == L"--button") {
            const std::wstring b = value ? value : L"";
            if (b == L"left") click.button = ak::MouseButton::Left;
            else if (b == L"right") click.button = ak::MouseButton::Right;
            else if (b == L"middle") click.button = ak::MouseButton::Middle;
            else ok = false;
        } else if (arg == L"--count") {
            ok = value && ParseCount(value, count) && count > 0;
            click.repeatCount = count;
        } else if (arg == L"--at") {
            ok = value && swscanf_s(value, L"%ld,%ld", &click.position.x, &click.position.y) == 2;
            click.useFixedPosition = true;
        } else if (arg == L"--lock") {
            ok = value != nullptr;
            if (ok) options.lockTitle = value;
        } else if (arg == L"--batch") {
            ok = value && ParseCount(value, count) && count >= 1 && count <= 4096;
            click.maxBatch = uint32_t(count);
        } else if (arg == L"--hold") {
            ok = value && ParseDouble(value, number) && number <= 1000.0;
            click.holdUs = uint32_t(number * 1000.0);
        } else if (arg == L"--random") {
            ok = value && ParseCount(value, count) && count >= 1 && count <= 90;
            click.jitterPercent = uint32_t(count);
        } else if (arg == L"--duration") {
            ok = value && ParseDouble(value, options.durationSeconds);
        } else if (arg == L"--hotkey") {
            ok = value && ParseHotkey(value, options.hotkey);
        } else if (arg == L"--double") {
            click.type = ak::ClickType::Double;
            usedValue = false;
        } else if (arg == L"--precise") {
            click.preciseTiming = true;
            usedValue = false;
        } else if (arg == L"--help" || arg == L"-h" || arg == L"/?") {
            PrintUsage();
            return false;
        } else {
            std::fwprintf(stderr, L"Unknown option: %s\n\n", arg.c_str());
            PrintUsage();
            return false;
        }

        if (!ok) {
            std::fwprintf(stderr, L"Bad or missing value for %s\n", arg.c_str());
            return false;
        }
        if (usedValue) ++i;
    }

    if (click.intervalUs < 1.0) {
        std::fputws(L"The fastest supported rate is 1,000,000 clicks per second (1 microsecond).\n", stderr);
        return false;
    }
    return true;
}

const wchar_t* ReasonText(ak::StopReason reason) {
    switch (reason) {
    case ak::StopReason::RepeatDone: return L"Finished";
    case ak::StopReason::LockLost: return L"Stopped (locked window is no longer under the click point)";
    case ak::StopReason::InputBlocked: return L"Stopped (Windows blocked the clicks; is the target running as administrator?)";
    default: return L"Stopped";
    }
}

void PrintSummary(const ak::ClickEngine& engine) {
    const ak::ClickStats stats = engine.Stats();
    const double rate = stats.elapsedSeconds > 0 ? double(stats.clicks) / stats.elapsedSeconds : 0.0;
    const double perCall = stats.sendCalls ? double(stats.clicks) / double(stats.sendCalls) : 0.0;
    std::wprintf(L"\n%s: %llu clicks in %.3f s = %.0f clicks/s (%llu SendInput calls, %.1f clicks each)\n",
                 ReasonText(engine.LastStopReason()), stats.clicks, stats.elapsedSeconds, rate, stats.sendCalls, perCall);
}

BOOL WINAPI OnConsoleCtrl(DWORD) {
    PostThreadMessageW(g_mainThreadId, WM_QUIT, 0, 0);
    return TRUE;
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
    Options options;
    if (!ParseArgs(argc, argv, options)) return 1;

    if (!options.lockTitle.empty()) {
        options.click.lockWindow = FindWindowW(nullptr, options.lockTitle.c_str());
        if (!options.click.lockWindow) {
            std::fwprintf(stderr, L"No window titled \"%s\" was found.\n", options.lockTitle.c_str());
            return 1;
        }
    }

    g_mainThreadId = GetCurrentThreadId();
    MSG msg;
    PeekMessageW(&msg, nullptr, WM_USER, WM_USER, PM_NOREMOVE);  // create the message queue before anything posts to it
    SetConsoleCtrlHandler(OnConsoleCtrl, TRUE);
    SetPriorityClass(GetCurrentProcess(), HIGH_PRIORITY_CLASS);

    ak::ClickEngine engine;
    const ak::ClickConfig& click = options.click;
    std::wprintf(L"Interval %.3f ms (%.0f clicks/s), %s %s click, %s%s, batch up to %u, %s timer\n",
                 click.intervalUs / 1000.0, 1e6 / click.intervalUs,
                 click.button == ak::MouseButton::Left ? L"left" : click.button == ak::MouseButton::Right ? L"right" : L"middle",
                 click.type == ak::ClickType::Double ? L"double" : L"single",
                 click.useFixedPosition ? L"at a fixed position" : L"at the cursor",
                 click.preciseTiming ? L", precise" : L"", click.maxBatch,
                 engine.UsesHighResolutionTimer() ? L"high-resolution" : L"standard");

    const bool timed = options.durationSeconds > 0;
    if (timed) {
        if (!engine.Start(click)) {
            std::fputws(L"Could not start clicking.\n", stderr);
            return 1;
        }
    } else {
        if (!RegisterHotKey(nullptr, 1, MOD_NOREPEAT, options.hotkey)) {
            std::fwprintf(stderr, L"Hotkey F%u is already in use by another program.\n", options.hotkey - VK_F1 + 1);
            return 1;
        }
        std::wprintf(L"Press F%u to start/stop, Ctrl+C to quit.\n", options.hotkey - VK_F1 + 1);
    }

    SetTimer(nullptr, 0, timed ? 50 : 500, nullptr);
    bool wasRunning = engine.IsRunning();
    uint64_t lastClicks = 0;
    double lastElapsed = 0.0;

    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (msg.message == WM_HOTKEY) {
            if (engine.IsRunning()) {
                engine.Stop();
            } else if (engine.Start(click)) {
                std::fputws(L"Started\n", stdout);
                lastClicks = 0;
                lastElapsed = 0.0;
            }
        } else if (msg.message != WM_TIMER) {
            continue;
        }

        const bool running = engine.IsRunning();
        if (wasRunning && !running) {
            PrintSummary(engine);
            if (timed) break;
        } else if (running) {
            const ak::ClickStats stats = engine.Stats();
            if (timed && stats.elapsedSeconds >= options.durationSeconds) {
                engine.Stop();
                PrintSummary(engine);
                break;
            }
            if (!timed && stats.elapsedSeconds - lastElapsed >= 0.5) {
                const double now = double(stats.clicks - lastClicks) / (stats.elapsedSeconds - lastElapsed);
                std::wprintf(L"\r%llu clicks, now %.0f clicks/s, average %.0f clicks/s      ",
                             stats.clicks, now, double(stats.clicks) / stats.elapsedSeconds);
                lastClicks = stats.clicks;
                lastElapsed = stats.elapsedSeconds;
            }
        }
        wasRunning = running;
    }

    if (engine.IsRunning()) {
        engine.Stop();
        PrintSummary(engine);
    }
    return 0;
}

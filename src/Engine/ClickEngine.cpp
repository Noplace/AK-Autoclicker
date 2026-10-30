#include "ClickEngine.h"

#include <algorithm>
#include <cmath>
#include <random>

#include <timeapi.h>

#pragma comment(lib, "winmm.lib")

#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif
#ifndef PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION
#define PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION 0x4
#endif

namespace ak {
namespace {

int64_t QpcNow() {
    LARGE_INTEGER value;
    QueryPerformanceCounter(&value);
    return value.QuadPart;
}

int64_t QpcFrequency() {
    LARGE_INTEGER value;
    QueryPerformanceFrequency(&value);
    return value.QuadPart;
}

// Stop Windows from slowing the process down (EcoQoS, ignored timer requests) when its window is
// hidden or minimised, which is exactly when an autoclicker is usually running.
void DisablePowerThrottling() {
    PROCESS_POWER_THROTTLING_STATE state{};
    state.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
    state.ControlMask = PROCESS_POWER_THROTTLING_EXECUTION_SPEED | PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION;
    state.StateMask = 0;
    SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &state, sizeof(state));
}

void ButtonFlags(MouseButton button, DWORD& down, DWORD& up) {
    switch (button) {
    case MouseButton::Right:
        down = MOUSEEVENTF_RIGHTDOWN;
        up = MOUSEEVENTF_RIGHTUP;
        break;
    case MouseButton::Middle:
        down = MOUSEEVENTF_MIDDLEDOWN;
        up = MOUSEEVENTF_MIDDLEUP;
        break;
    default:
        down = MOUSEEVENTF_LEFTDOWN;
        up = MOUSEEVENTF_LEFTUP;
        break;
    }
}

}  // namespace

ClickEngine::ClickEngine() {
    qpcFrequency_ = QpcFrequency();
    // High-resolution waitable timers (Windows 10 1803+) wake within a fraction of a millisecond
    // without raising the system-wide timer resolution.
    timer_ = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    highResTimer_ = timer_ != nullptr;
    if (!timer_) {
        timer_ = CreateWaitableTimerW(nullptr, FALSE, nullptr);
    }
    stopEvent_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    DisablePowerThrottling();
}

ClickEngine::~ClickEngine() {
    Stop();
    if (timer_) CloseHandle(timer_);
    if (stopEvent_) CloseHandle(stopEvent_);
}

bool ClickEngine::Start(const ClickConfig& config) {
    if (IsRunning() || !timer_ || !stopEvent_) return false;
    if (!(config.intervalUs >= 1.0) || config.maxBatch == 0 || config.maxBatch > 4096 || config.jitterPercent > 90 ||
        config.holdUs > 1000000) {
        return false;
    }
    if (worker_.joinable()) worker_.join();

    config_ = config;
    BuildInputs();
    clicks_.store(0);
    sendCalls_.store(0);
    endQpc_.store(0);
    startQpc_.store(QpcNow());
    stopReason_.store(StopReason::None);
    stopRequested_.store(false);
    ResetEvent(stopEvent_);
    running_.store(true, std::memory_order_release);
    worker_ = std::thread(&ClickEngine::Run, this);
    return true;
}

void ClickEngine::Stop() {
    if (!worker_.joinable()) return;
    stopRequested_.store(true, std::memory_order_release);
    SetEvent(stopEvent_);
    worker_.join();
}

ClickStats ClickEngine::Stats() const {
    ClickStats stats;
    stats.clicks = clicks_.load(std::memory_order_relaxed);
    stats.sendCalls = sendCalls_.load(std::memory_order_relaxed);
    const int64_t end = endQpc_.load();
    stats.finishedQpc = end;
    stats.elapsedSeconds = double((end ? end : QpcNow()) - startQpc_.load()) / double(qpcFrequency_);
    return stats;
}

// Every click is identical, so the whole batch is prepared once and the click loop only chooses
// how many events of it to send.
void ClickEngine::BuildInputs() {
    eventsPerClick_ = config_.type == ClickType::Double ? 4u : 2u;
    inputs_.assign(size_t(config_.maxBatch) * eventsPerClick_, INPUT{});

    DWORD down = 0, up = 0;
    ButtonFlags(config_.button, down, up);

    DWORD moveFlags = 0;
    LONG x = 0, y = 0;
    if (config_.useFixedPosition) {
        // Absolute coordinates are normalised to 0..65535 across the whole virtual desktop.
        const int left = GetSystemMetrics(SM_XVIRTUALSCREEN);
        const int top = GetSystemMetrics(SM_YVIRTUALSCREEN);
        const int width = std::max(GetSystemMetrics(SM_CXVIRTUALSCREEN) - 1, 1);
        const int height = std::max(GetSystemMetrics(SM_CYVIRTUALSCREEN) - 1, 1);
        x = LONG(std::lround((config_.position.x - left) * 65535.0 / width));
        y = LONG(std::lround((config_.position.y - top) * 65535.0 / height));
        moveFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK;
    }

    for (size_t i = 0; i < inputs_.size(); ++i) {
        INPUT& input = inputs_[i];
        input.type = INPUT_MOUSE;
        input.mi.dwExtraInfo = kInjectedTag;
        if (i == 0) {
            // Moving once per batch keeps the cursor pinned; moving on every click costs far more.
            input.mi.dwFlags = down | moveFlags;
            input.mi.dx = x;
            input.mi.dy = y;
        } else if (i % 2 == 0) {
            input.mi.dwFlags = down;
        } else {
            input.mi.dwFlags = up;
        }
    }
}

bool ClickEngine::ClickPointInLockWindow() const {
    POINT point = config_.position;
    if (!config_.useFixedPosition && !GetCursorPos(&point)) return false;
    const HWND hit = WindowFromPoint(point);
    return hit && GetAncestor(hit, GA_ROOT) == config_.lockWindow;
}

// Sleeps until the QPC deadline; returns false if a stop was requested first. In precise mode the
// last stretch is spent spinning, because even a high-resolution timer can wake a little late.
bool ClickEngine::WaitUntil(int64_t deadline) {
    const int64_t spinTicks = config_.preciseTiming ? qpcFrequency_ / (highResTimer_ ? 1000 : 500) : 0;
    for (;;) {
        if (stopRequested_.load(std::memory_order_acquire)) return false;
        const int64_t remaining = deadline - QpcNow();
        if (remaining <= 0) return true;
        if (remaining <= spinTicks) {
            YieldProcessor();
            continue;
        }

        LARGE_INTEGER due;
        due.QuadPart = -std::max<int64_t>(int64_t(double(remaining - spinTicks) * 1e7 / double(qpcFrequency_)), 1);
        SetWaitableTimer(timer_, &due, 0, nullptr, nullptr, FALSE);
        const HANDLE handles[] = {stopEvent_, timer_};
        if (WaitForMultipleObjects(2, handles, FALSE, INFINITE) == WAIT_OBJECT_0) return false;
    }
}

// Sends one click with every press held for holdUs, and the button left up as long between the two
// presses of a double click. Games that read the button state once per frame never notice a press
// that is released in the same instant. A stop during the click still sends the pending release.
UINT ClickEngine::SendHeldClick(int64_t start, bool& stopped) {
    const int64_t holdTicks = int64_t(double(config_.holdUs) * double(qpcFrequency_) / 1e6);
    UINT inserted = 0;
    int64_t eventTime = start;
    for (uint32_t i = 0; i < eventsPerClick_; ++i) {
        if (i > 0 && !stopped) {
            eventTime += holdTicks;
            stopped = !WaitUntil(eventTime);
        }
        if (stopped && i % 2 == 0) break;  // no new press after a stop
        inserted += SendInput(1, &inputs_[i], sizeof(INPUT));
        sendCalls_.fetch_add(1, std::memory_order_relaxed);
    }
    return inserted;
}

void ClickEngine::Run() {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
    if (!highResTimer_) timeBeginPeriod(1);

    // With a hold time, the button also needs to stay up that long between presses, so one click
    // takes at least two holds (four for a double click) whatever interval was asked for.
    const double holdUs = double(config_.holdUs);
    const double periodTicks = std::max(config_.intervalUs, holdUs * eventsPerClick_) * double(qpcFrequency_) / 1e6;
    // Falling further behind than this (a system stall, or a rate the machine can't reach)
    // restarts the schedule instead of firing every missed click in one burst.
    const int64_t maxLagTicks = qpcFrequency_ / 20;
    const int64_t lockCheckTicks = qpcFrequency_ / 100;
    const uint64_t target = config_.repeatCount;

    StopReason reason = StopReason::Requested;
    int64_t origin = QpcNow();
    int64_t nextLockCheck = origin;
    uint64_t scheduled = 0;  // clicks scheduled since origin
    uint64_t sent = 0;

    // Random timing: every interval is stretched or shrunk independently, so clicks don't sit on a
    // fixed grid, while the average rate stays what was asked for.
    const bool jittered = config_.jitterPercent > 0;
    const double jitter = double(config_.jitterPercent) / 100.0;
    std::mt19937 random{uint32_t(origin)};
    std::uniform_real_distribution<double> spread{-jitter, jitter};
    double jitteredDeadline = double(origin);

    for (;;) {
        const int64_t deadline =
            jittered ? int64_t(jitteredDeadline) : origin + int64_t(double(scheduled) * periodTicks);
        if (!WaitUntil(deadline)) break;

        const int64_t now = QpcNow();
        if (now - deadline > maxLagTicks) {
            origin = now;
            scheduled = 0;
            jitteredDeadline = double(now);
        }

        uint64_t due = 1;
        if (!jittered && config_.holdUs == 0) {
            due = uint64_t(double(now - origin) / periodTicks) + 1 - scheduled;
            due = std::clamp<uint64_t>(due, 1, config_.maxBatch);
        }
        if (target) due = std::min(due, target - sent);

        if (config_.lockWindow && now >= nextLockCheck) {
            if (!ClickPointInLockWindow()) {
                reason = StopReason::LockLost;
                break;
            }
            nextLockCheck = now + lockCheckTicks;
        }

        bool stoppedDuringHold = false;
        UINT inserted = 0;
        if (config_.holdUs > 0) {
            inserted = SendHeldClick(now, stoppedDuringHold);
        } else {
            inserted = SendInput(UINT(due * eventsPerClick_), inputs_.data(), sizeof(INPUT));
            sendCalls_.fetch_add(1, std::memory_order_relaxed);
            if (inserted % 2) {
                // Never leave the button held down if only part of the batch got through.
                SendInput(1, &inputs_[1], sizeof(INPUT));
            }
        }
        sent += inserted / eventsPerClick_;
        clicks_.store(sent, std::memory_order_relaxed);
        if (inserted == 0) {
            // Blocked, typically because the window under the cursor belongs to an elevated program.
            reason = StopReason::InputBlocked;
            break;
        }
        if (stoppedDuringHold) break;

        scheduled += due;
        if (jittered) jitteredDeadline += periodTicks * (1.0 + spread(random));
        if (target && sent >= target) {
            reason = StopReason::RepeatDone;
            break;
        }
    }

    endQpc_.store(QpcNow());
    stopReason_.store(reason, std::memory_order_release);
    if (!highResTimer_) timeEndPeriod(1);
    running_.store(false, std::memory_order_release);
}

}  // namespace ak

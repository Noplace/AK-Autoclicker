#pragma once

#include <atomic>
#include <cstdint>
#include <thread>
#include <vector>

#include <windows.h>

namespace ak {

enum class MouseButton { Left, Right, Middle };
enum class ClickType { Single, Double };

// Written into dwExtraInfo of every injected event so our own hooks can recognise our clicks.
inline constexpr ULONG_PTR kInjectedTag = 0x414B434Cu;  // "AKCL"

struct ClickConfig {
    double intervalUs = 100000.0;   // time between clicks in microseconds; a double click counts as one
    MouseButton button = MouseButton::Left;
    ClickType type = ClickType::Single;
    uint64_t repeatCount = 0;       // 0 = until stopped
    bool useFixedPosition = false;
    POINT position{};               // screen pixels, used when useFixedPosition is set
    bool preciseTiming = false;     // spin through the end of each wait: exact spacing, more CPU
    uint32_t jitterPercent = 0;     // 0-90: each interval is randomly up to this much shorter or longer
    // How long each press is held before release, in microseconds; 0 = release at once. Games that
    // check the button once per frame need about a frame (16 ms at 60 FPS) to see a click. The
    // button then stays up just as long, so this also caps the rate at 1 / (2 x hold).
    uint32_t holdUs = 0;
    // Most clicks sent in one SendInput call when the interval is shorter than a wakeup. Measured:
    // 4-8 delivers the most clicks/s; very large batches are slower and make Stop less responsive.
    uint32_t maxBatch = 8;
    HWND lockWindow = nullptr;      // when set, stop as soon as the click point is no longer over this window
};

enum class StopReason { None, Requested, RepeatDone, LockLost, InputBlocked };

struct ClickStats {
    uint64_t clicks = 0;
    uint64_t sendCalls = 0;
    double elapsedSeconds = 0.0;
    int64_t finishedQpc = 0;  // QueryPerformanceCounter value when clicking ended, 0 while running
};

// Sends mouse clicks from a dedicated high-priority thread. Clicks are scheduled against a fixed
// timeline (no drift), and when the interval is shorter than the thread can wake up, all clicks
// that are due go out together in one SendInput call.
class ClickEngine {
public:
    ClickEngine();
    ~ClickEngine();
    ClickEngine(const ClickEngine&) = delete;
    ClickEngine& operator=(const ClickEngine&) = delete;

    bool Start(const ClickConfig& config);  // false if already running or the config is invalid
    void Stop();                            // returns once the click thread has exited
    bool IsRunning() const { return running_.load(std::memory_order_acquire); }
    ClickStats Stats() const;
    StopReason LastStopReason() const { return stopReason_.load(std::memory_order_acquire); }
    bool UsesHighResolutionTimer() const { return highResTimer_; }

private:
    void Run();
    bool WaitUntil(int64_t deadline);
    UINT SendHeldClick(int64_t start, bool& stopped);
    bool ClickPointInLockWindow() const;
    void BuildInputs();

    ClickConfig config_;
    std::vector<INPUT> inputs_;
    uint32_t eventsPerClick_ = 2;

    int64_t qpcFrequency_ = 0;
    HANDLE timer_ = nullptr;
    HANDLE stopEvent_ = nullptr;
    bool highResTimer_ = false;

    std::thread worker_;
    std::atomic<bool> running_{false};
    std::atomic<bool> stopRequested_{false};
    std::atomic<StopReason> stopReason_{StopReason::None};
    std::atomic<uint64_t> clicks_{0};
    std::atomic<uint64_t> sendCalls_{0};
    std::atomic<int64_t> startQpc_{0};
    std::atomic<int64_t> endQpc_{0};
};

}  // namespace ak

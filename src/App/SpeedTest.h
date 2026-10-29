#pragma once

#include "ClickEngine.h"

#include <cstdint>

// Finds the fastest rate at which this PC delivers clicks to a window without losing or delaying
// any. A small test window is clicked at rising rates; the last rate where every click arrived on
// time is the result. The owner then gets WM_APP_SPEED_TEST_DONE with wParam = that rate in clicks
// per second (0 if even the slowest rate failed) and lParam = a SpeedTestResult.

constexpr UINT WM_APP_SPEED_TEST_DONE = WM_APP + 10;

enum class SpeedTestResult { Finished, Cancelled, Covered, Blocked };

namespace speedtest {

bool Begin(HINSTANCE instance, HWND owner, ak::ClickEngine& engine);
bool IsRunning();
void Cancel();

}  // namespace speedtest

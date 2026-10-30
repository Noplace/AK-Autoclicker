# AK Autoclicker

A fast Windows autoclicker written in C++ and Win32 with no runtime dependencies.

## Projects

| Project | Output | What it is |
| --- | --- | --- |
| `AKClicker.App` | `AKClicker.exe` | The autoclicker window (startup project) |
| `AKClicker.Engine` | static library | The click engine: a high-priority thread, a high-resolution timer, drift-free scheduling, batched `SendInput` |
| `AKClicker.Cli` | `AKClickerCli.exe` | Console front end for trying settings and measuring speed |
| `AKClicker.Bench` | `AKBench.exe` | A window that counts the clicks it actually receives, for measuring any autoclicker |

## Build

Open `AK-Autoclicker.sln` in Visual Studio 2026 (toolset v145) and build `Release|x64`, or from a terminal:

```bash
MSBuild AK-Autoclicker.sln /p:Configuration=Release /p:Platform=x64
```

The executables are written to `bin\x64\Release\`. They use the static C runtime, so they run on any Windows 10 or 11 PC without installing anything.

### Release package

```bash
powershell -ExecutionPolicy Bypass -File tools\build-release.ps1
```

This rebuilds Release and writes `dist\AK-Autoclicker-<version>-win-x64.zip` with the three programs, this README, the license and an empty `settings.ini`. The version number lives in `src\Common\version.h`. The app icon is drawn by `tools\make-icon.ps1`; run it again after changing the design.

## Using the app

`AKClicker.exe` works like OP Auto Clicker, plus a few extras:

- **Click interval**: hours, minutes, seconds and milliseconds (1 ms minimum), or a rate in **clicks per second**.
- **Find max speed**: clicks a small test window at rising rates (about 3 seconds) and selects the fastest rate this PC delivers without losing or delaying any clicks.
- **Randomize timing**: makes each interval up to N% shorter or longer while keeping the average rate.
- **Click options**: left, right or middle button; single or double click.
- **Hold each click (for games)**: holds every press for N ms (20 by default) and leaves the button up just as long. Many games, including Minecraft Bedrock Edition, check the button once per frame and never see an instant click; with the hold they see every one. This caps the rate at 1000 / (2 × N) clicks per second, for example 25/s at 20 ms. Use about 1.2 frames: 20 ms at 60 FPS, 10 ms at 120 FPS.
- **Click repeat**: a set number of times, until stopped, or **while the hotkey is held**.
- **Cursor position**: wherever the cursor is, or a fixed X/Y. **Pick location** captures the next click anywhere on screen; Esc cancels.
- **Hotkey**: F6 starts and stops by default; **Hotkey setting** changes it.
- **Always on top** and **Hide in tray** (minimizing hides the window; click the tray icon to bring it back, right-click for Start/Stop and Exit).

Settings are saved to `%APPDATA%\AKClicker\settings.ini`. **Portable mode**: if a `settings.ini` file sits next to `AKClicker.exe` (the release zip includes an empty one), settings are kept there instead, so the folder can be carried on a USB stick. Only one copy runs at a time.

## Measuring speed

Start `AKBench.exe`, then point the clicker at it:

```bash
AKClickerCli --cps 2000 --at 520,420 --lock "AK Bench" --duration 3
```

`--lock` stops clicking as soon as the bench window is no longer under the click point. Run `AKClickerCli --help` to see every option.

## Measured results (first test machine)

| Requested rate | Sent | Received by the bench |
| --- | --- | --- |
| 1,000/s (OP Auto Clicker's 1 ms minimum) | 1,000/s | all of them, on time |
| 2,000/s | 2,000/s | all of them, on time |
| 2,500/s | 2,500/s | all of them, but some arrive late |
| unlimited | ~3,000/s | about 16% are dropped by Windows |

When clicks go into a real window, Windows' input pipeline is the limit, not the sender. With no target window, `SendInput` handles 20k–40k events/s. A rate the target can't keep up with makes clicks queue up, so they keep landing after you stop, and at extreme rates Windows drops them.

# Patch Ribbon

Patch Ribbon is a native Windows 11 desktop audio router built around a C++20 multi-route WASAPI graph engine (`48 kHz` 32-bit float, MMCSS `Pro Audio` priority) and a hardware-inspired VFD desktop interface hosted in native Microsoft Edge WebView2.

## What the current Windows build does

- **Multi-route audio graph:** Route multiple applications (`VIRTUAL_AUDIO_DEVICE_PROCESS_LOOPBACK`) and hardware inputs/microphones (`eCapture`) simultaneously, including 1-to-many splits, many-to-1 summing with soft limiting, and multichannel destination pairs.
- **Simple View + Channel Matrix:** Switch live between horizontal route strips (with 60 FPS `<canvas>` VFD peak/RMS meters, gain faders, smooth 15 ms Mute/Solo/Safe-Mute ramping, L↔R swap, and Mono sum) and an Omnibus-style crosspoint matrix.
- **Live discovery & recovery:** Automatically tracks apps, icons, pre-route levels, and device hot-plugs via `IMMNotificationClient` without manual refresh; auto-reattaches when a routed app relaunches and auto-reconnects when an output returns.
- **Actionable Signal Trace & Double-Monitoring protection:** Flags double-monitoring with a 1-click **Mute Original** toggle (`ISimpleAudioVolume`), and keeps live audio running in the system tray when the window is closed.
- **6 Scene Snapshots:** Save and recall routing presets persisted to `%APPDATA%\PatchRibbon\state.json`.

## Build and run on Windows 11 x64

Requires CMake 3.24+, Visual Studio 2022 Build Tools (C++ workload + Windows SDK with `audioclientactivationparams.h`), Node.js 20+, and the `Microsoft.Web.WebView2` NuGet native SDK.

```powershell
# 1. Build the React + TypeScript VFD frontend
cd ui
npm install
npm run build
cd ..

# 2. Configure and build the C++20 engine + WebView2 desktop app
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release

# 3. Launch Patch Ribbon
.\build\Release\PatchRibbon.exe
```

## Console utility & automated DFT audio verification

```powershell
.\build\Release\patch-ribbon.exe outputs
.\build\Release\patch-ribbon.exe apps
.\build\Release\patch-ribbon.exe engine <app PID> "<output ID>" [seconds]
```

Verify stereo identity and ≥30 dB app isolation across two separate stereo playback endpoints:

```powershell
node tests/verify-route.cjs "<original output ID>" "<destination output ID>" build/Release build/verification-engine engine
```

See the [Windows acceptance record](WINDOWS-FIRST-ROUTE.md), the [installed Omnibus test ledger](OMNIBUS-3.1-VERIFICATION.md), and the [Windows and macOS release checklist](HANDOFF.md#omnibus-parity-checklist-for-the-finished-release).

# Patch Ribbon

<p align="center">
  <img src="assets/patch-ribbon-hero.jpg" alt="Patch Ribbon brushed basalt audio patchbay faceplate with Aqua Splash VFD meter and patch ribbon" width="100%" />
</p>

Patch Ribbon is a native Windows 11 (with macOS native build in progress) desktop audio router built around a C++20 multi-route WASAPI graph engine (`48 kHz` 32-bit float, MMCSS `Pro Audio` priority) and a hardware-inspired VFD desktop interface hosted in native Microsoft Edge WebView2.

<p align="center">
  <img src="reports/patch-ribbon-v03-live.png" alt="Patch Ribbon v0.3 live desktop workspace" width="100%" />
</p>

## What the current Windows build does

- **Multi-route lock-free audio graph:** Route multiple applications (`VIRTUAL_AUDIO_DEVICE_PROCESS_LOOPBACK`), **System Audio** (`EXCLUDE_TARGET_PROCESS_TREE`), and hardware inputs/microphones (`eCapture`, with `Stereo / Mono L / Mono R` input modes) simultaneously — including 1-to-many splits, many-to-1 summing with soft limiting, epoch-reclaimed lock-free fan-out, 16-tap Blackman-windowed polyphase sinc resampling for cross-clock drift, and multichannel destination pairs.
- **Simple View + Channel Matrix:** Switch live between horizontal route strips (with 60 FPS `<canvas>` VFD RMS+peak meters, audio-taper gain faders, smooth 15 ms Mute/Solo/Safe-Mute ramping, per-destination Solo, L↔R swap, Mono sum, and 1-click Empty Recipes) and an Omnibus-style crosspoint matrix with hover crosshairs, grouped multichannel headers, and a docked crosspoint inspector.
- **Live discovery, identity grouping & recovery:** Groups multi-process apps (Chrome, Discord, Electron/Squirrel/MSIX) via creation-time-validated root-PID resolution, tracks icons and pre-route levels, handles device hot-plugs via lock-free `IMMNotificationClient`, auto-reattaches relaunched apps, and auto-recovers returning outputs.
- **Honest Windows App Volume guidance & Feedback Guard:** Flags Windows-muted apps with a 1-click **Unmute in Windows** rescue (since muting an app in Windows Volume Mixer silences Process Loopback too), opens Windows **App volume and device preferences** (`ms-settings:apps-volume`) for true double-monitoring isolation, and auto-mutes feedback-loop routes on creation.
- **6 Named Scene Snapshots, Undo & Global Safe Mute:** Atomic crash-safe persistence to `%LOCALAPPDATA%\PatchRibbon\state.json` (with `.bak` fallback), `Ctrl+Z` engine-authoritative undo, tray background operation with `Ctrl+Alt+Shift+M` global Safe Mute toggle, and hardened Microsoft Edge WebView2 hosting (strict CSP, navigation/drop/CORS lockdown, single-instance handoff).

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

## Unit tests, console utility & automated DFT audio verification

```powershell
# Run deterministic DSP, persistence, undo, feedback-guard & JSON unit tests
.\build\Release\patch-ribbon-unit.exe

# Console inspection and routing
.\build\Release\patch-ribbon.exe outputs
.\build\Release\patch-ribbon.exe apps
.\build\Release\patch-ribbon.exe engine <app PID> "<output ID>" [seconds]
.\build\Release\patch-ribbon.exe sum <pid1> <pid2> "<output ID>" [seconds]
```

Verify stereo identity, ≥30 dB app isolation, and many-to-1 bus summing across two separate stereo playback endpoints:

```powershell
node tests/verify-route.cjs "<original output ID>" "<destination output ID>" build/Release build/verification-engine engine
node tests/verify-route.cjs "<original output ID>" "<destination output ID>" build/Release build/verification-sum sum
```

See the [Windows acceptance record](WINDOWS-FIRST-ROUTE.md), the [installed Omnibus test ledger](OMNIBUS-3.1-VERIFICATION.md), and the [Windows and macOS release checklist](HANDOFF.md#omnibus-parity-checklist-for-the-finished-release).

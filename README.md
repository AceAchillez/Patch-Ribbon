# Patch Ribbon

<p align="center">
  <img src="assets/patch-ribbon-hero.jpg" alt="Patch Ribbon brushed basalt audio patchbay faceplate with Aqua Splash VFD meter and patch ribbon" width="100%" />
</p>

Patch Ribbon is a native desktop audio router for Windows 11 and macOS. Its hardware-inspired VFD interface uses WebView2 on Windows and WKWebView on macOS. The two hosts share the React interface, routing protocol, brand assets, and C++20 stereo DSP.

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

## Build and run on macOS

<p align="center">
  <img src="reports/patch-ribbon-macos-live.jpg" alt="Patch Ribbon running on macOS with the Simple view and live Core Audio devices" width="100%" />
</p>

The build targets macOS 14.2 or later and uses the host architecture. Live verification was on an Apple silicon Mac mini running macOS 27.2.1. Build with Xcode or Command Line Tools and Node.js 20 or later.

```sh
npm ci --prefix ui
./macos/build.sh
open "build/macos/Patch Ribbon.app"
```

Route a running app or System Audio with Core Audio process taps, or select a hardware capture input. Process taps keep original playback active. Choose a separate destination to avoid double monitoring. macOS asks for audio recording or microphone access when you first use a source that needs it.

The app restores saved routes in Safe Mute, with state saved under `~/Library/Application Support/PatchRibbon/state.json`. A disconnected output stays selected until you choose a replacement. Capture and System Audio routes start muted. Feedback protection covers device paths Patch Ribbon can identify, including Core Audio aggregate members. Close the window to keep routes running in the menu bar. Press **Control+Option+Shift+M** to toggle Safe Mute globally or use the menu-bar item.

Run deterministic state and audio callback tests with `./macos/verify.sh`. Use `./macos/verify.sh output "Mac mini Speakers"` to confirm the device renders silent frames with Safe Mute engaged. Close Patch Ribbon before running the live verifier. It needs two stereo outputs and macOS recording permission for Patch Ribbon Verify. Opening a duplex device such as Omnibus A can also require microphone permission. It plays short stereo test tones on the donor and samples Patch Ribbon’s destination render callback immediately before it returns the mixed PCM to Core Audio.

```sh
open -n -W -a "$PWD/build/macos/Patch Ribbon Verify.app" \
  --stdout "$PWD/build/macos/live.log" --stderr "$PWD/build/macos/live-error.log" \
  --args live "Mac mini Speakers" "Omnibus A"
```

The `live` mode uses distinct application bundle identities. Run with `live-pid` for the process-ID control. The [Mac verification log](reports/patch-ribbon-macos-dft.log) records stereo isolation, summing, continuity through route edits, and Safe Mute at the destination render callback. Independent receiving-app capture, physical playback, and sleep/wake recovery are outside these results.

By default the build is signed ad hoc for local testing. Set `PATCH_RIBBON_SIGN_IDENTITY` to an available Developer ID Application identity to enable hardened-runtime signing for the app bundle.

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

# Patch Ribbon

<p align="center">
  <img src="assets/patch-ribbon-hero.jpg" alt="Patch Ribbon brushed basalt audio patchbay faceplate with Aqua Splash VFD meter and patch ribbon" width="100%" />
</p>

<p align="center">
  <strong>Free, native desktop audio patchbay for Windows 11 and macOS.</strong><br />
  Route individual apps, microphones, and system audio to any headphones, speakers, studio interface, or virtual audio cable — with hardware-style VFD metering, 6 scene snapshots, and automatic hot-plug recovery.
</p>

<p align="center">
  <a href="https://github.com/AceAchillez/Patch-Ribbon/releases/download/v0.5.2/PatchRibbon-0.5.2-Windows-11-Installer.exe"><strong>⬇ Download for Windows 11 (.exe)</strong></a>
  &nbsp;·&nbsp;
  <a href="https://github.com/AceAchillez/Patch-Ribbon/releases/download/v0.5.2/PatchRibbon-0.5.2-macOS-Apple-Silicon.dmg"><strong>⬇ Download for macOS (.dmg)</strong></a>
  &nbsp;·&nbsp;
  <a href="https://github.com/AceAchillez/Patch-Ribbon/releases/latest/download/Patch-Ribbon-User-Manual.pdf"><strong>📖 5-Page User Manual (PDF)</strong></a>
  &nbsp;·&nbsp;
  <a href="docs/USER-MANUAL.md"><strong>Read Manual Online</strong></a>
</p>

---

## 1. Download & Install (Under 30 Seconds)

Pick **one** download below for your computer:

| Platform | Direct Download | Details |
|---|---|---|
| **Windows 11** *(Recommended)* | [**PatchRibbon-0.5.2-Windows-11-Installer.exe**](https://github.com/AceAchillez/Patch-Ribbon/releases/download/v0.5.2/PatchRibbon-0.5.2-Windows-11-Installer.exe) | One-click setup for 64-bit Windows 11. No admin password or VC++ Redistributable needed. Adds **Desktop** & **Start Menu** shortcuts, includes the PDF manual, and uninstalls cleanly. |
| **macOS 14.2+** *(Apple Silicon)* | [**PatchRibbon-0.5.2-macOS-Apple-Silicon.dmg**](https://github.com/AceAchillez/Patch-Ribbon/releases/download/v0.5.2/PatchRibbon-0.5.2-macOS-Apple-Silicon.dmg) | For **Apple Silicon** Macs on macOS 14.2 Sonoma or newer. **Apple Notarized** (includes optional built-in **Patch Ribbon Cable** HAL add-on) — open the `.dmg` and drag **Patch Ribbon** to **Applications**. |
| **User Manual (PDF)** *(5 Pages)* | [**Patch-Ribbon-User-Manual.pdf**](https://github.com/AceAchillez/Patch-Ribbon/releases/latest/download/Patch-Ribbon-User-Manual.pdf) | Illustrated guide covering installation, how Patch Ribbon works, OBS/Discord virtual cables, XLR mic mono-channel fixing, and shortcuts. *(Also viewable inline at [`docs/USER-MANUAL.md`](docs/USER-MANUAL.md).)* |
| **Windows 11 Portable** *(Optional)* | [**PatchRibbon-0.5.2-Windows-11-Portable.zip**](https://github.com/AceAchillez/Patch-Ribbon/releases/download/v0.5.2/PatchRibbon-0.5.2-Windows-11-Portable.zip) | No-install archive. Right-click → **Extract All…** and run **`PatchRibbon.exe`** (keep all extracted files and folders together). |

> [!IMPORTANT]
> **New to GitHub?** Do **not** click the green **`<> Code → Download ZIP`** button at the top of this page — that only downloads uncompiled C++ source code for developers (there is no `.exe` or `.app` inside it). Always use the direct links in the table above!

### First-Launch Setup Guide

<p align="center">
  <img src="docs/images/install-flow.svg" alt="Visual Installation Guide: Windows 11 SmartScreen and macOS Drag to Applications" width="100%" />
</p>

- **Windows SmartScreen** may warn about this unsigned installer. Confirm you downloaded it from this release and compare its SHA-256 hash with `SHA256SUMS.txt` before running it.
- **macOS Audio Permission:** Drag **`Patch Ribbon.app`** into **`Applications`** before opening. When you create your first app route, click **`Allow`** on macOS's *System Audio Recording* prompt (uses Core Audio Process Taps; no screen video is captured). macOS also asks for *Microphone* access the first time you route to any device that has inputs, such as a virtual cable or an audio interface, even if you only play to it. Until you answer, the route shows **Answer the macOS microphone prompt**.
- **Safe Mute Protection:** Saved workspaces, microphones, and System Audio routes start with **`SAFE MUTED`** lit in amber so speakers never blast unexpectedly on startup. Check your input meters, then click **`SAFE MUTED`** in the top-right corner (or press `Ctrl+Alt+Shift+M` on Windows / `Control+Option+Shift+M` on macOS) to unmute.
- **Sending Audio into Discord, OBS, or Zoom:** Routing directly to headphones, speakers, DACs, or audio interfaces works out of the box. To send routed audio *into another application* as a virtual mic, use the optional **Patch Ribbon Cable Add-on** (click **`○ Cables`** in the top bar) — or use free [**VB-CABLE**](https://vb-audio.com/Cable/) (Windows) or [**BlackHole 2ch**](https://existential.audio/blackhole/) (macOS).

---

## Optional Patch Ribbon Cable Add-on

Patch Ribbon works out of the box without installing any audio driver. If you want dedicated virtual cables to route apps or microphones into **Discord, OBS Studio, Zoom, or a DAW**, open the **`○ Cables`** pill in the header (or **Settings `⚙` → Manage Patch Cables…**):

- **macOS (Apple Silicon):** Includes an optional built-in Core Audio HAL virtual cable driver (`1–4` cables, `2ch Stereo` or `8ch Multichannel`) with **1-click install, reconfigure, and uninstall** inside the app. Once active, Patch Ribbon labels its cables **`[PATCH CABLE]`** and the **Route to Discord / OBS** recipe patches directly to them.
- **Windows 11:** Includes the optional WaveRT/WDM driver source (`drivers/windows/PatchRibbonCable`) and the `patch-ribbon-cable.exe` Cable Manager CLI. Because Secure-Boot Windows 11 requires **Microsoft WHQL / Attestation signing** for kernel audio drivers, standard Windows installers keep **`PrivilegesRequired=lowest`** (zero admin prompt) and default to the honest signing notice until a WHQL-signed driver package is supplied via `/DCableDriverDir=...`. In the meantime, Patch Ribbon detects and works seamlessly with **VB-CABLE** or any other installed virtual audio cable.
- **Supported Formats:** Handles **16-bit, 24-bit, 32-bit integer, and 32-bit float** audio across **44.1 kHz, 48 kHz, 88.2 kHz, 96 kHz, 176.4 kHz, and 192 kHz** sample rates with adaptive cross-rate sinc resampling.

---

## 2. Live Interface: Simple View & Channel Matrix

Switch live at any time (`Ctrl+M`) between horizontal console strips (**Simple View**) and a high-density crosspoint grid (**Matrix View**) over the exact same routing engine.

<p align="center">
  <img src="docs/images/patch-ribbon-simple-active.png" alt="Patch Ribbon Simple View showing active routes, Output Bus Master VFD meters, and audio-taper faders" width="100%" />
</p>

<p align="center">
  <img src="docs/images/patch-ribbon-matrix-active.png" alt="Patch Ribbon Channel Matrix View showing active crosspoints and the docked Crosspoint Inspector" width="100%" />
</p>

---

## 3. How It Works & Key Capabilities

<p align="center">
  <img src="docs/images/how-it-works-flow.svg" alt="Patch Ribbon Lock-Free Audio Architecture and Signal Flow" width="100%" />
</p>

- **Multi-route lock-free audio graph:** Route multiple applications (`VIRTUAL_AUDIO_DEVICE_PROCESS_LOOPBACK` on Windows / Core Audio Process Taps on macOS), **System Audio** (automatically excluding Patch Ribbon itself to prevent self-loops), and hardware microphones/interfaces (`Stereo / Left Mono / Right Mono` input modes) simultaneously — including 1-to-many splits, many-to-1 summing with soft limiting, 16-tap polyphase sinc resampling for cross-clock drift, and multichannel output pairs.
- **Simple View + Channel Matrix:** VFD RMS+peak meters (Pre-Fader Input, Post-Fader Send, and Output Bus Master), audio-taper faders (`−60 dB` to `+12 dB`, double-click for `0.0 dB`), smooth 15 ms Mute/Solo/Safe-Mute ramping, per-destination Solo, L↔R swap, Mono sum, 1-click Patch Recipes, and a docked Crosspoint Inspector.
- **Live discovery, identity grouping & auto-recovery:** Groups multi-process apps (Chrome, Discord, Electron) into single entries, handles USB DAC/headset hot-plugs, auto-reattaches relaunched apps, and flags Windows Volume Mixer mutes with a 1-click **Unmute in Windows** rescue.
- **6 Named Scene Snapshots, Undo & Background Tray / Menu Bar:** Crash-safe persistence (`%LOCALAPPDATA%\PatchRibbon\state.json` on Windows, `~/Library/Application Support/PatchRibbon/state.json` on macOS), `Ctrl+Z` / `Cmd+Z` engine-authoritative undo, and background tray / menu-bar operation when the window is closed.

<p align="center">
  <img src="reports/patch-ribbon-macos-live.jpg" alt="Patch Ribbon running natively on macOS with Core Audio devices and 1-Click Patch Recipes" width="100%" />
</p>

📖 **Want step-by-step OBS/Discord recipes, mono XLR mic setup, and keyboard shortcuts?** Read the [**Illustrated User Manual (`docs/USER-MANUAL.md`)**](docs/USER-MANUAL.md) or download [**`Patch-Ribbon-User-Manual.pdf`**](https://github.com/AceAchillez/Patch-Ribbon/releases/latest/download/Patch-Ribbon-User-Manual.pdf).

---

## 4. Measure the Delay of a Route

Patch Ribbon ships a tool that measures how long audio takes to cross a route on your own devices. It plays quiet chirps twice a second, records where they enter and leave, and compares device timestamps.

**Windows.** `patch-ribbon-latency.exe` sits beside `PatchRibbon.exe`. Quit Patch Ribbon first, or add `--external` to measure a route the running app already holds.

```powershell
.\patch-ribbon-latency.exe devices
# An app route: chirps play on the first output and are routed to the second
.\patch-ribbon-latency.exe app "<play output>" "<destination output>" --seconds 60
# A device route: the play output must feed the source input (a virtual cable or a wired loop)
.\patch-ribbon-latency.exe device "<play output>" "<source input>" "<destination output>"
# How an output's playback clock compares with the timestamps on its mix
.\patch-ribbon-latency.exe clock "<output>"
```

An app route also prints where its delay comes from and what Patch Ribbon itself reports for the route at the same moments. Add `--series` for one line per chirp. Run it a few times: each start of a route lands on a slightly different delay, as explained below.

**macOS.** Build from source, then run `./macos/verify.sh latency "Patch Ribbon Cable A" "Patch Ribbon Cable B"`. It needs microphone access and two loopback devices. The baseline it subtracts crosses only the first cable, so delay inside the second cable is counted as route delay.

Both tools print a summary and end with one line of JSON. They measure where the operating system mixes each device, so the figures leave out the output hardware's own delay, which is the same for every app that plays to that device.

What was measured on the development PC, for an app route between two 48 kHz HDMI outputs, over about 45 starts of the same route, six of them with the released 0.5.2 build:

| Part of the delay | Typical | Range |
|---|---|---|
| Capture: Windows hands the app's audio to Patch Ribbon | 28 ms | 21 to 33 ms |
| Route buffer: the audio waits for the output thread | 24 ms | 18 to 29 ms |
| Output: Patch Ribbon's output buffer (12 ms), then Windows' own playback path (21 ms) | 33 ms | steady |
| **Whole route** | **85 ms** | **76 to 95 ms** |

The delay is different each time a route starts. Windows delivers an app's audio in 10 ms packets on a timer of its own, so each start lands somewhere else inside that 10 ms, and Patch Ribbon's output thread has the same freedom against the capture. Once a route runs, its delay swings by about 2.5 ms either way over the first minute while the route trims its buffer. The capture timer also slides against the output device by about 1 ms a minute.

The figure Patch Ribbon shows for a route counts all three parts. Hover it in the Signal Trace bar to see them. Up to 0.5.1 it counted Patch Ribbon's own buffers only and read 37 to 40 ms for this route, 42 to 50 ms short. Two limits remain:

- **App and System Audio routes.** Windows does not say when it captured an app's audio, so the capture part is a fixed 28 ms, near the middle of the measured range, and the figure is good to about 5 ms either way. Over 39 starts, six of them with the released 0.5.2 build, it sat between 5.1 ms under and 5.6 ms over the measured delay, 2 ms off on average.
- **Input device routes and macOS.** For an input device the capture part comes from the device's own timestamps; that path has not been checked against a measurement yet. On macOS the figure still counts Patch Ribbon's buffer only, and no macOS delay has been measured yet.

The 0.5.1 notes listed three runs as a delay that falls by 15 ms in the 45 seconds after a route starts. Most of that was three different starts. Within one start the delay dips by about 5 ms over the first 30 seconds and is back after 60.

---

<details>
<summary><strong>🛠 For Developers: Build from Source & Automated Audio Verification (Windows 11 & macOS)</strong></summary>

<br />

### Build and run on Windows 11 x64

The source tree now uses a shared native C++ interface built with Qt Widgets. The desktop builds no longer load the legacy frontend in `ui/`. The installer and portable ZIP include the Qt and Microsoft runtime libraries. See [Qt notices and source](licenses/Qt.txt). The version number lives in the `VERSION` file at the repository root; CMake, the installer script, `macos/build.sh` and `docs/build-manual.cjs` all read it.

Install CMake 3.24+, Visual Studio 2022 Build Tools (C++ workload and Windows SDK), and Qt 6.8.3 for MSVC x64 with Qt SVG. Set the SDK path to match your installation. Node.js is only needed for the optional audio verification script.

```powershell
$qt = "C:/Qt/6.8.3/msvc2022_64"
cmake -S . -B build -G "Visual Studio 17 2022" -A x64 "-DCMAKE_PREFIX_PATH=$qt"
cmake --build build --config Release
.\build\Release\PatchRibbon.exe

# Test the native controls using simulated devices
cmake --build build --config Release --target patch-ribbon-ui-test
$env:QT_PLUGIN_PATH = "$qt/plugins"
$env:QT_QPA_FONTDIR = "$env:WINDIR/Fonts"
.\build\Release\patch-ribbon-ui-test.exe -platform offscreen
```

On Windows, add `--resume-saved-routes` to a sign-in shortcut to resume saved routes immediately when Patch Ribbon starts. This releases global Safe Mute for that launch. Route-level mutes and the Restore Routes on Launch setting still apply.

### Build and run on macOS

The build targets macOS 14.2 or later and uses the host architecture. Install Xcode or Command Line Tools and Qt 6.11.3 for macOS with Qt SVG. Earlier Qt 6.8.3 builds crashed on exit in the Cocoa accessibility plugin during testing. Set PATCH_RIBBON_TEST_UI=1 to also run the native control tests.

```sh
QT_ROOT="$HOME/Qt/6.11.3/macos" PATCH_RIBBON_TEST_UI=1 bash macos/build.sh
open "build/macos/Patch Ribbon.app"
```

Run deterministic state and audio callback tests with `./macos/verify.sh`. Use `./macos/verify.sh output "Mac mini Speakers"` to confirm the device renders silent frames with Safe Mute engaged. Close Patch Ribbon before running the live verifier:

```sh
open -n -W -a "$PWD/build/macos/Patch Ribbon Verify.app" \
  --stdout "$PWD/build/macos/live.log" --stderr "$PWD/build/macos/live-error.log" \
  --args live "Mac mini Speakers" "Omnibus A"
```

The `live` mode uses distinct application bundle identities. Run with `live-pid` for the process-ID control. The [Mac verification log](reports/patch-ribbon-macos-dft.log) records stereo isolation, summing, continuity through route edits, and Safe Mute at the destination render callback. By default the local dev build is signed ad hoc; set `PATCH_RIBBON_SIGN_IDENTITY` to a Developer ID Application identity to enable hardened-runtime signing.

### Package a macOS release

On the Apple Silicon Mac mini, run these commands from Terminal in the release checkout. Use fresh build and release directories when repeating the workflow.

```sh
export PATCH_RIBBON_SIGN_IDENTITY='Developer ID Application: MARK RAYMOND LACROIX (WN46WC33WM)'
./macos/build.sh build/release-app
./macos/package.sh 'build/release-app/Patch Ribbon.app' build/release-dmg
```

The packaging script uses the `Roundtrip-Office-Notary` Keychain profile for the team's App Store Connect API key. It checks that the app and cable driver are signed by team `WN46WC33WM`, then submits and staples the staged app and signed disk image. The output directory contains the verified DMG, its SHA-256 checksum, and Apple’s submission receipts and logs.

### Unit tests, console utility & automated DFT audio verification (Windows)

```powershell
# Run every check that needs no audio hardware and makes no sound
ctest --test-dir build -C Release --output-on-failure

# Run deterministic DSP, persistence, undo, feedback-guard & JSON unit tests
.\build\Release\patch-ribbon-unit.exe

# Check the measuring tool's arithmetic against synthetic recordings
.\build\Release\patch-ribbon-latency.exe selftest

# Check a packaged folder: every imported library is present and nothing unused ships
node tests/package-check.cjs build/Release

# Start the packaged app off screen with no saved routes and save a picture and a report
.\build\Release\PatchRibbon.exe --self-test "$PWD\build\self-test.png"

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

</details>

---

## License

Patch Ribbon is free software. You may redistribute and modify it under the terms of the [GNU General Public License, version 3](LICENSE).

Copyright (C) 2026 Patch Ribbon contributors.

Patch Ribbon is distributed in the hope that it will be useful, but without any warranty; without even the implied warranty of merchantability or fitness for a particular purpose. See the license for details.

The releases bundle Qt under the GNU Lesser General Public License, version 3. See [Qt notices and source](licenses/Qt.txt).

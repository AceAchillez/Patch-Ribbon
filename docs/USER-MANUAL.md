# Patch Ribbon — User Manual & Installation Guide

<p align="center">
  <img src="../assets/patch-ribbon-hero.jpg" alt="Patch Ribbon brushed basalt audio patchbay faceplate with Aqua Splash VFD meter" width="100%" />
</p>

> **Download Printable PDF Manual (5 Pages):** [**Patch-Ribbon-User-Manual.pdf**](https://github.com/AceAchillez/Patch-Ribbon/releases/latest/download/Patch-Ribbon-User-Manual.pdf)

Patch Ribbon is a free, 100% local native desktop audio patchbay for **Windows 11** and **macOS 14.2+ (Apple Silicon)**. Route individual apps, full system audio, and studio microphones to any headphones, speakers, multi-output interface, or virtual audio cable — with real-time VFD metering, 6 named scene snapshots, feedback protection, and automatic hot-plug recovery.

---

## 1. Choosing the Right Download

Go to the [**Latest GitHub Release**](https://github.com/AceAchillez/Patch-Ribbon/releases/latest) and pick **one** file for your computer:

| Your Computer | File to Download | Why Pick This One |
|---|---|---|
| **Windows 11 PC** *(Recommended)* | [**`PatchRibbon-0.5.2-Windows-11-Installer.exe`**](https://github.com/AceAchillez/Patch-Ribbon/releases/download/v0.5.2/PatchRibbon-0.5.2-Windows-11-Installer.exe) | One-click setup. No admin rights required, zero VC++ Redistributables needed, creates **Desktop** & **Start Menu** shortcuts, bundles the PDF manual, and includes a clean uninstaller. |
| **Mac (Apple Silicon)** *(Recommended)* | [**`PatchRibbon-0.5.2-macOS-Apple-Silicon.dmg`**](https://github.com/AceAchillez/Patch-Ribbon/releases/download/v0.5.2/PatchRibbon-0.5.2-macOS-Apple-Silicon.dmg) | Requires **macOS 14.2 Sonoma or newer**. Apple Developer ID signed & **Notarized** — drag `Patch Ribbon.app` straight into `Applications`. |
| **Windows 11 PC** *(No-Install / USB)* | [**`PatchRibbon-0.5.2-Windows-11-Portable.zip`**](https://github.com/AceAchillez/Patch-Ribbon/releases/download/v0.5.2/PatchRibbon-0.5.2-Windows-11-Portable.zip) | Extract the folder anywhere and open `PatchRibbon.exe`. Keep the extracted files and folders together. |

> [!WARNING]
> **Don't click the green `<> Code → Download ZIP` button** at the top of GitHub (or `Source code (zip)` at the bottom of Releases) unless you want to compile C++ source code yourself. Those archives do **not** contain the `.exe` or `.app` program!

### Do I Need a Virtual Audio Cable?
- **Routing to physical speakers, headphones, USB DACs, HDMI monitors, or studio audio interfaces:** Works out of the box with zero extra software.
- **Sending audio INTO another app (Discord, OBS Studio, Zoom, or a DAW):** You need a virtual cable so receiving apps see a selectable virtual microphone input. Click the optional **`○ Cables`** pill in Patch Ribbon's top bar (or **Settings `⚙` → Manage Patch Cables…**):
  - **macOS (Apple Silicon):** One-click install for the optional **Patch Ribbon Cable Add-on** (signed Core Audio HAL driver, configurable `1–4` cables at `2ch Stereo` or `8ch Multichannel`, clean uninstall anytime). You can also continue using [BlackHole 2ch](https://existential.audio/blackhole/) if preferred.
  - **Windows 11:** Patch Ribbon includes the Cable Manager (`patch-ribbon-cable.exe`) and WaveRT driver source (`drivers/windows/PatchRibbonCable`). Loading a kernel audio driver on Secure-Boot Windows 11 requires **Microsoft WHQL / Attestation signing**, so the standard Windows installer stays no-admin and works seamlessly with free [VB-CABLE](https://vb-audio.com/Cable/) (automatically detected and surfaced in the Cables dialog and **Route to Discord / OBS** recipe). Once a signed driver folder is bundled, setup exposes an optional unchecked **Patch Ribbon Virtual Audio Cable** task.

Patch Ribbon's own virtual cables display **`[PATCH CABLE]`** in output pickers, while third-party cables display **`[VIRTUAL]`**. The 4th Patch Recipe (**Route to Discord / OBS**) automatically targets a Patch Ribbon Cable (preferred) or detected virtual cable — or opens the Cables dialog if none is installed yet.

Supported audio formats across Patch Ribbon and virtual cables: **16-bit, 24-bit, 32-bit integer, and 32-bit float** at **44.1 kHz, 48 kHz, 88.2 kHz, 96 kHz, 176.4 kHz, and 192 kHz**.

---

## 2. Step-by-Step Installation & First Launch

<p align="center">
  <img src="./images/install-flow.svg" alt="Windows 11 SmartScreen and macOS DMG Visual Installation Guide" width="100%" />
</p>

### Installing on Windows 11
1. Download and run **`PatchRibbon-0.5.2-Windows-11-Installer.exe`**.
2. **Windows SmartScreen** may warn about this unsigned installer. Confirm you downloaded it from this release and compare its SHA-256 hash with `SHA256SUMS.txt` before running it.
3. Leave **Create a desktop shortcut** checked if you want an icon on your Desktop, click **Install**, and launch **Patch Ribbon**.
4. *(Portable ZIP option)*: Right-click `PatchRibbon-0.5.2-Windows-11-Portable.zip` → **Extract All…** first (do not double-click from inside Windows Explorer's unextracted ZIP preview), then launch **`PatchRibbon.exe`**.

### Installing on macOS (Apple Silicon)
1. Download and double-click **`PatchRibbon-0.5.2-macOS-Apple-Silicon.dmg`**.
2. Drag **`Patch Ribbon.app`** onto the **`Applications`** folder shortcut inside the DMG window, then eject the DMG. *(Dragging to `/Applications` ensures macOS remembers your audio permissions across restarts.)*
3. Launch **Patch Ribbon** from **Applications** or Spotlight. Because the app is Apple Notarized, Gatekeeper opens it without warnings.
4. The first time you route an app, macOS asks **"Allow Patch Ribbon to record system audio?"** — click **Allow** *(uses Core Audio Process Taps; no screen video is ever recorded)*. Hardware mic routes ask for standard **Microphone** access. macOS asks the same question the first time you route to any device that has inputs, such as a virtual cable or an audio interface, even if you only play to it. Until you answer, the route shows **Answer the macOS microphone prompt**.

### Important First-Launch Safety: Why `SAFE MUTED` Glows Amber
- Whenever Patch Ribbon restores a saved workspace on startup — or whenever you patch a **Microphone** or **System Audio** — it automatically starts muted so your speakers never blast on boot or squeal with feedback.
- Check your input meters, then click the amber **`SAFE MUTED`** button in the top-right corner (or **`Unmute Now`** on an individual route strip) to let audio flow.
- **Background Operation:** Closing the window (`×` / red close dot) keeps your routes running cleanly in the **Windows System Tray** or **macOS Menu Bar**. To quit completely, open **Settings (`⚙`) → Quit Patch Ribbon** or use the tray / menu-bar menu.

---

## 3. How Patch Ribbon Works

<p align="center">
  <img src="./images/how-it-works-flow.svg" alt="Patch Ribbon C++20 Lock-Free Audio Architecture and Signal Flow" width="100%" />
</p>

1. **Non-Destructive Per-App Capture:** Using Windows 11 Process Loopback (`VIRTUAL_AUDIO_DEVICE_PROCESS_LOOPBACK`) and macOS Core Audio Process Taps, Patch Ribbon taps individual applications live without interrupting their playback or requiring restarts. Multi-process apps (Chrome tabs, Discord voice + UI) are automatically grouped under one clean entry.
2. **Self-Excluded System Audio & Mono-Channel Mic Fixing:** *System Audio (All Apps)* captures your entire desktop mix while excluding Patch Ribbon itself to prevent infinite feedback loops. Hardware audio interfaces support **Stereo pair**, **Left channel mono** (Ch 1), and **Right channel mono** (Ch 2) so single-channel XLR mics automatically center across both stereo channels.
3. **Adaptive Cross-Clock Resampling & Soft Limiting:** Every USB mic, DAC, and HDMI monitor runs on its own hardware crystal clock. Patch Ribbon's 16-tap Blackman-windowed polyphase sinc resampler continuously corrects clock drift (visible live in `ppm` in the bottom Signal Trace bar) and soft-limits multi-route bus sums.

<p align="center">
  <img src="../reports/patch-ribbon-macos-live.jpg" alt="Patch Ribbon running natively on macOS with 1-Click Patch Recipes" width="100%" />
</p>

---

## 4. Interface Tour: Simple View & Channel Matrix

### Simple View — Horizontal Console Strips

<p align="center">
  <img src="./images/patch-ribbon-simple-active.png" alt="Patch Ribbon Simple View with active routes, Output Bus Master VFD meters, and audio-taper faders" width="100%" />
</p>

- **Left Sources Rail:** Lists *System Audio*, *Playing Apps* (with live activity bars), *Idle Apps*, and *Mics & Hardware Inputs*. Click **`+`** next to any source or drag it directly into the main workspace.
- **Top Console Bar & 6 Scene Slots:** Switch between **Simple** and **Matrix**, save/recall up to **6 named scenes** (`1..6`), check live sample rate & active route count, or hit **Safe Mute**.
- **Output Bus Master Meters:** VFD meters appear automatically at the top for every active output bus, showing summed peak + RMS headroom in dBFS.
- **Route Strips:** Each strip gives you an **Input (Pre-Fader)** VFD meter (active even while muted!), a **Send (Post-Fader)** VFD meter, a live-switchable destination picker, an audio-taper fader (`−60 dB` to `+12 dB`, double-click for `0.0 dB` unity), and tactile **`M`** (Mute), **`S`** (Per-Destination Solo), **`L↔R`** (Channel Swap), and **`MONO`** buttons.
- **Signal Trace Bar (Bottom):** Click any route to inspect `Source (#PID) → Sample Rate · Queue Fill · Drift (ppm) → Output Channel Pair`, the route's delay (`~ms`: hover it for the capture, route buffer and output parts), and XRun counters (`underruns/overruns/resets`).

### Channel Matrix View (`Ctrl+M`) — Studio Crosspoint Grid

<p align="center">
  <img src="./images/patch-ribbon-matrix-active.png" alt="Patch Ribbon Channel Matrix View with glowing crosspoint jacks and Crosspoint Inspector" width="100%" />
</p>

- Press **`Ctrl+M`** (or click **Matrix** in the top bar) to view all Sources × Outputs as a hardware patch matrix.
- **Click an empty jack** to patch instantly.
- **Click a glowing Aqua jack** to inspect and adjust its fader, mute/solo, and channel mode in the docked **Crosspoint Inspector** on the right (click a selected single jack a second time to unpatch).
- Click **Expand Multichannel** to split 4–24 channel interfaces into individual stereo output pairs (`Ch 1–2`, `Ch 3–4`, …).

---

## 5. Everyday Studio Recipes, Shortcuts & Troubleshooting

### Three Popular Setups

1. **Send Spotify or Browser Audio into OBS / Discord (Without Your Whole Desktop):**
   - Install free **VB-CABLE** (Windows) or **BlackHole 2ch** (macOS).
   - In Patch Ribbon, create a route from **Spotify** (or **Google Chrome**) → **`CABLE Input`** / **`BlackHole 2ch`**.
   - In OBS or Discord, select **`CABLE Output`** / **`BlackHole 2ch`** as an Audio Input / Mic.
2. **Fix an XLR Audio Interface Microphone Playing in Only One Ear:**
   - Click **`+`** on your audio interface under *Mics & Hardware Inputs*.
   - Change `Stereo pair` on the route strip to **`Left channel mono`** (Input 1) or **`Right channel mono`** (Input 2), set destination to your virtual cable or headphones, and unmute.
3. **Avoid "Double Monitoring" (Hearing an App Twice):**
   - Because app capture leaves original app audio active, routing an app to the *same* speakers plays it twice. Route to a *different* destination (such as a virtual cable or secondary output), or on Windows click **`Windows App Volume`** on the yellow route alert to move that app's default output to a silent virtual cable.

### Keyboard Shortcuts

| Action | Windows 11 | macOS |
|---|---|---|
| **Global Safe Mute (System-Wide)** | `Ctrl + Alt + Shift + M` | `Control + Option + Shift + M` |
| **Toggle Safe Mute (Inside App)** | `Alt + M` | `Option + M` |
| **Switch Simple / Matrix View** | `Ctrl + M` | `Control + M` |
| **Undo Last Change** | `Ctrl + Z` | `Command + Z` |
| **Recall Saved Scene 1–6** | `Alt + 1` … `Alt + 6` | `Option + 1` … `Option + 6` |
| **Save / Rename Scene 1–6** | `Ctrl + Shift + 1..6` *(or right-click)* | `Control + Shift + 1..6` *(or right-click)* |
| **Reset Fader / Fine Trim** | `Double-Click` / `Ctrl + Mouse Wheel` | `Double-Click` / `Control + Mouse Wheel` |

### Quick Troubleshooting & Config Locations
- **Route is live on Windows, but Input VFD meter is flat:** Windows silences Process Loopback if an app is muted in Windows Volume Mixer. Click Patch Ribbon's yellow **`Unmute in Windows`** button on the route strip.
- **`FEEDBACK BLOCKED` badge:** You routed System Audio or a virtual cable back into itself. Pick a different destination device.
- **Saved Workspace Files:**
  - **Windows:** `%LOCALAPPDATA%\PatchRibbon\state.json` *(with automatic `state.json.bak` crash backup)*
  - **macOS:** `~/Library/Application Support/PatchRibbon/state.json`

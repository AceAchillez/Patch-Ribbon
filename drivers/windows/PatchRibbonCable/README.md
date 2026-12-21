# Patch Ribbon Virtual Audio Cable (Windows 11 WDM / WaveRT)

Native Windows 11 x64 PortCls / WaveRT virtual audio cable driver exposing **two independent virtual audio cables** (`Cable A` and `Cable B`) for zero-install-friction routing between Patch Ribbon and apps such as Discord, OBS, Zoom, and DAWs.

## Architecture

| Virtual Cable | Playback Endpoint (Render / In) | Recording Endpoint (Capture / Out) | Shared Ring |
| --- | --- | --- | --- |
| **Cable A** | `Patch Ribbon Cable A In` | `Patch Ribbon Cable A Out` | `VirtualCableBank::cables[0]` |
| **Cable B** | `Patch Ribbon Cable B In` | `Patch Ribbon Cable B Out` | `VirtualCableBank::cables[1]` |

- **PortCls / WaveRT Miniports** (`Driver.cpp`, `Adapter.cpp`, `WaveMiniport.cpp`, `TopologyMiniport.cpp`):
  - Implements `IMiniportWaveRT`, `IMiniportWaveRTStreamNotification`, `IMiniportTopology`, and `IAdapterPowerManagement`.
  - 8 PortCls subdevices (`WaveCableAIn`, `TopoCableAIn`, `WaveCableAOut`, `TopoCableAOut`, `WaveCableBIn`, `TopoCableBIn`, `WaveCableBOut`, `TopoCableBOut`) wired with `PcRegisterPhysicalConnection`.
  - Supports **44.1 / 48 / 88.2 / 96 / 176.4 / 192 kHz**, **2ch Stereo** & **8ch Multichannel**, and **32-bit IEEE Float**, **16-bit PCM**, **24-bit packed PCM**, **24-bit-in-32 container PCM** (high-24-bit aligned), and **32-bit PCM**.
  - Cross-format loopback is automatic because every cable buffers internally in canonical `Float32` (for example, Render writing `Float32` @ 96 kHz while Capture reads `Int24-in-32` or `Int16`).
- **Dual-Compilable Lock-Free Ring** (`RingBuffer.hpp`):
  - Zero heap allocations, zero locks in the audio path, safe at `DISPATCH_LEVEL` / DPC.
  - 32,768-frame capacity (`30,720` usable frames + `2,048` concurrency guard frames = ~160 ms headroom at 192 kHz / ~640 ms at 48 kHz).
  - Clean silence (`+0.0f` / `0`) on underrun or idle writer, drop-oldest recovery on overrun, NaN/Inf sanitization, and non-wrapping signed PCM clamping.
  - Compiled identically into both the kernel driver (`_KERNEL_MODE`) and the standalone user-mode unit test (`tests/cable_ring_test.cpp`).
- **Universal INF** (`PatchRibbonCable.inf`):
  - Targets Windows 11 x64 (`NTamd64.10.0...22000`), `Class=MEDIA`, `PnpLockDown=1`, `ROOT\PatchRibbonCable`, DirId `13` (DriverStore run-from-store), and `[SignatureAttributes.DRM]` (`DRMLevel=1300`, `PETrust=true`).

## Why Microsoft Countersigning Is Required on Windows 11

Stock Windows 11 systems ship with **Secure Boot** and **Kernel-Mode Driver Signature Enforcement (DSE)** enabled. Windows will **refuse to load** any unsigned or self-signed `.sys` kernel driver on stock Windows 11 machines.

- **For end-user distribution**: The compiled `.sys` + `.inf` must be packaged into a `.cab`, signed with an **EV Code Signing Certificate**, and submitted to the **Microsoft Partner Center Hardware Dashboard** for **Attestation Signing** (or full **HLK WHQL** certification) so Microsoft countersigns the driver and generates the trusted `.cat` catalog.
- **For local developer testing**: Use a dedicated test VM with Secure Boot disabled and Test-Signing enabled (`bcdedit /set testsigning on`). Never ask end users to disable Secure Boot or enable test signing.

## Prerequisites & WDK Build

1. Install **Visual Studio 2022** (or Build Tools) with C++ Desktop and **MSVC v143 x64/x86 Spectre-mitigated libs**.
2. Install **Windows SDK 10.0.26100.0** and **Windows Driver Kit (WDK) 10.0.26100.0**:
   ```powershell
   winget install Microsoft.WindowsWDK.10.0.26100
   ```
3. Build and stage clean unsigned artifacts (plus `InfVerif /u` and `Inf2Cat`):
   ```powershell
   cd drivers\windows\PatchRibbonCable
   .\build-driver.ps1
   ```
   Outputs are staged in `out\x64\Release\PatchRibbonCable\`:
   - `PatchRibbonCable.sys`
   - `PatchRibbonCable.inf`
   - `PatchRibbonCable.cat`

## Local Test-Signing VM Workflow (Dev Only)

1. Build and test-sign on your dev machine:
   ```powershell
   .\build-driver.ps1 -TestSign
   ```
2. On a dedicated Windows 11 **test VM** (Secure Boot **OFF**), open an elevated Command Prompt:
   ```cmd
   bcdedit /set testsigning on
   shutdown /r /t 0
   ```
3. After reboot, install the exported test certificate into `LocalMachine\Root` and `LocalMachine\TrustedPublisher`, then install the virtual root-enumerated audio device:
   ```powershell
   certutil -addstore Root PatchRibbonCable-TestCert.cer
   certutil -addstore TrustedPublisher PatchRibbonCable-TestCert.cer
   pnputil /add-driver PatchRibbonCable.inf /install
   devgen /add /bus ROOT /hardwareid ROOT\PatchRibbonCable
   ```
   (`devgen.exe` ships with WDK `Tools\10.0.26100.0\x64\devgen.exe`.)

## Microsoft Partner Center EV / WHQL Signing Workflow

1. Build clean unsigned release artifacts:
   ```powershell
   .\build-driver.ps1 -Configuration Release
   ```
2. Create and EV-sign the Partner Center submission `.cab`:
   ```powershell
   .\package-whql.ps1 -CertThumbprint <YOUR_EV_CERT_SHA1_THUMBPRINT>
   ```
3. Upload `out\whql-submission\PatchRibbonCable-WHQL-Submission.cab` in **Microsoft Partner Center -> Hardware -> Drivers -> Submit new hardware** (Attestation Signing for Windows 11 x64, or submit a signed `.hlkx` after running the Windows HLK Audio suite for full WHQL Logo).
4. Download the Microsoft-countersigned package and place the signed files into:
   ```text
   drivers/PatchRibbonCable/
     PatchRibbonCable.sys
     PatchRibbonCable.inf
     PatchRibbonCable.cat
   ```
5. Verify kernel signatures:
   ```powershell
   signtool verify /kp /v drivers\PatchRibbonCable\PatchRibbonCable.sys
   signtool verify /kp /v drivers\PatchRibbonCable\PatchRibbonCable.cat
   ```

## Host-Side Loopback Ring Unit Test (No WDK Required)

`tests/cable_ring_test.cpp` compiles and verifies `RingBuffer.hpp` directly in standard MSVC C++20 user mode without requiring WDK or kernel loading. It validates stereo & 8-channel bit-exact float transfer, all 5 bit depths (`Float32`, `Int16`, `Int24` packed, `Int24-in-32`, `Int32`), cross-format loopback, clamping & NaN/Inf safety, 44.1–192 kHz stress, 500,000+ frame wraparound, multi-threaded concurrency, idle silence, overrun recovery, Cable A/B isolation, and sample-rate reset flushes.

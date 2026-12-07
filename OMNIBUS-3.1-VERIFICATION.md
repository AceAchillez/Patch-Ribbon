# Omnibus 3.1 hands-on verification

Benchmark build 20260427 on Windows and macOS. The [full release checklist](HANDOFF.md#omnibus-parity-checklist-for-the-finished-release) remains the Free Route target. Each status below describes installed behavior on that platform. Documentation leads come from the [Omnibus product page](https://www.audiomovers.com/omnibus/), the [3.0 guide](https://audiomovers.com/content/uploads/2023/03/Omnibus-3.0-User-Guide-16092024.pdf), and the [Windows launch announcement](https://www.clynemedia.com/Audiomovers/OMNIBUS3_Windows/Audiomovers_OMNIBUS3_Windows.html).

## Installation evidence

| Platform | Local package SHA-256 | Installed build |
| --- | --- | --- |
| Windows | `EF295F1EC3C7DFEBCA06E0D84DA8F17C7E11398D40E2428D7C8794DC89568CFC` | Pending. The handoff records valid Authenticode from Universal Music Group, Inc. |
| macOS | `75D1F10CE17B06F6DADA7071D850276E0EE0E61989F857E7FB237D5C3707F366` | Omnibus and its HAL driver installed as `3.1.20260427`. After restart, Core Audio listed the stereo virtual device and the app opened a window. Routing and authorization remain unverified. |

### Mac mini verification on December 7, 2026

The T3 helper downloaded the [official build 20260427 package](https://audiomovers.com/downloads/omnibus-mac-installer-20260427) on the linked Mac mini running macOS `27.2.1` build `26B131` on `arm64`. The `26,914,923`-byte download matched the Windows workspace copy’s SHA-256 exactly. [T3 helper evidence](t3-thread://v2/779e3128-3538-407e-820a-ad9474951f56/mcp:launch:f0053a8795ccb6aebc4fbd469e2650316bd7e67cd3f579bcd2726201f469c66e)

| Check | Observed result |
| --- | --- |
| `pkgutil --check-signature` | Exit `0` with trusted Apple notarization. Installer signer `Developer ID Installer: VIRGIN RECORDS LIMITED (7HUQ6XQ6SH)`. |
| `spctl --assess --type install --verbose=4` | Exit `0`, `accepted`, `source=Notarized Developer ID`. The signature and Gatekeeper results came from rerunning the checks with macOS trust services accessible. |
| `pkgutil --expand-full`, `PlistBuddy`, and `file` | The payload reports app version and build `3.1.20260427` with a universal `arm64` and `x86_64` executable. It includes `/Applications/Omnibus.app` and `/Library/Audio/Plug-Ins/HAL/Audiomovers.Omnibus.driver`. |
| Preinstall baseline | The helper found no matching installed app, package receipt, driver, process, or Core Audio endpoint. |
| `sudo -n -l /usr/sbin/installer` | Exit `1`, `sudo: a password is required`. The package declares `RequireRestart`. Installation did not run. |

The first owner attempt stopped in Windows PowerShell with `open is not a recognized as the name of a cmdlet`. It did not invoke macOS Installer. The follow-up found no matching earlier installer log, installed app, package receipt, HAL driver, or Omnibus audio endpoint on the Mac mini. It verified the SHA-256 again, staged the package in the Mac’s Downloads as `Audiomovers Omnibus Installer v3.1 (20260427).pkg`, and opened **Install Audiomovers Omnibus** in native macOS Installer. The Mac log at 00:39 PST records opening that archive, and the helper left the Installer at its welcome screen. A local administrator must proceed with installation and the package requires a restart. Omnibus app launch, permissions, license status, engine readiness, virtual endpoint registration, and stereo routing remain untested. [Follow-up T3 evidence](t3-thread://v2/779e3128-3538-407e-820a-ad9474951f56/mcp:launch:fb2c47271122d01913a28cea281e9bbc0d0f1c6b41ab03fc8d5f08ac47f09e18)

After the owner authorized SSH setup, the Windows controller verified `ssh mac-mini` over Tailscale with the pinned Mac host key and a Windows-source-restricted public key. A read-only check over that connection still found the Installer running, with no Omnibus package receipt, app, or HAL driver. [SSH setup evidence](t3-thread://v2/779e3128-3538-407e-820a-ad9474951f56/mcp:launch:86cc5248b36bc816b515d0821b45bc41f5728b12f9614f6021a93c6eb02e8711)

### Installed over SSH on December 7, 2026

At the owner’s request, the Windows controller transferred the known package to a private temporary folder on the Mac. The Mac rechecked the exact SHA-256 and Gatekeeper accepted the copy as `Notarized Developer ID`. The authorized `installer` command exited `0`, reported success, and required a restart. The receipt `com.audiomovers.omnibus.pkg`, `/Applications/Omnibus.app`, and `/Library/Audio/Plug-Ins/HAL/Audiomovers.Omnibus.driver` all reported version `3.1.20260427`. Strict code-signature verification passed for both installed bundles. A Core Audio inventory before restart showed no Omnibus endpoint.

The owner then authorized a restart. SSH reconnected and confirmed a new macOS boot at `00:50:28 PST` on December 7. `system_profiler SPAudioDataType` listed **Omnibus A** as an Audiomovers virtual device with two inputs, two outputs, and a current sample rate of 44,100 Hz. macOS reported Omnibus A as its default input and Mac mini Speakers as its default output. The controller launched the installed Omnibus app and confirmed its process and visible window. The SSH session could enumerate the window but could not capture it, so the routing screen, app authorization, and signal flow remain unverified.

### Audio probe on the freshly installed Mac

The native Core Audio probe opened the Omnibus A playback and capture streams directly at 44,100 Hz. It sent a 557 Hz tag to the left and a 911 Hz tag to the right. It recorded 198,656 frames in each callback direction, with 176,640 input frames in the measurement interval. Both input channels measured `0.0000000` RMS and both expected tones measured `0.0000000`. The test made no changes to the routing matrix or macOS default devices.

Omnibus A was the only visible Omnibus endpoint at test time. The probe observed silence on this A-output-to-A-input check. It did not verify a configured A-to-B matrix route or prove a routing defect. A visible Omnibus window could be enumerated, but SSH access could not read its UI or confirm whether the matrix or a first-run prompt was open. [Audiomovers documents the matrix and authorization requirements](https://audiomovers.com/content/uploads/2023/03/Omnibus-3.0-User-Guide-16092024.pdf).

The owner subsequently confirmed that Omnibus was authorized and the matrix was open. A repeat A-to-A probe still measured zero on both channels. The owner requested a separate Sol thread in the Free Route project on the Mac mini to configure the A-to-B route. The Mac thread confirmed that Omnibus A was the only device, opened the Add picker, and could not see or select its contents through the available desktop controls. It made no device, route, or default-device changes. The two-channel Omnibus B and its two stereo crosspoints are still needed for the prepared A-to-B test. [Free Route — configure the Omnibus stereo route](t3-thread://v2/779e3128-3538-407e-820a-ad9474951f56/mcp:launch:865a20f1739123035a4d749be89b64ff805996fe1573bf049b823700615b8b1b)

During the later retry, the Mac thread again opened the Add picker, but its controls were unavailable in the desktop capture. Separate Core Audio checks over SSH listed **Omnibus A** with two inputs and two outputs at **48,000 Hz** and no Omnibus B. Screen sharing from Windows reached the Mac desktop but did not show a refreshed, controllable view of the Omnibus picker. The controller did not run the A-to-B signal probe without a destination device.

## Test ledger

Run the first four cases on both platforms first. Use independently tagged left/right signals and preserve channel-level recordings or meter screenshots. For each run capture the build, interface and driver version, routing diagram, channel map, sample rate, buffer size, outcome, and evidence path. Mark each case pass, fail, blocked, or observed platform limitation. A limitation requires an attempted workflow and evidence. Check the associated Free Route extension separately if the reference lacks a workflow on one platform.

| Workflow | What to observe | Windows | macOS |
| --- | --- | --- | --- |
| App isolation and monitoring | Route a browser while a separate chat app plays. Record only the browser tag at the destination. Swap sources, compare with system capture, and observe original playback, capture of child processes, app relaunch, and permission denial. | Pending | Pending |
| Physical channel matrix | Patch a tagged 16-channel source. Include an L/R swap, a route to two destinations, and two nonclipping inputs summed into one. Verify meters, labels, groups, bulk patching, and actual endpoint channels. On Windows repeat with WASAPI and available ASIO hardware. | Pending | Pending |
| App to DAW via virtual I/O | Route a known app signal to a DAW track via the reference virtual device. Verify OS and DAW enumeration, exact L/R, audible monitoring behavior, concurrent streams, and device open/close order. | Pending | Pending |
| Snapshot switching | Switch between two recorded maps while audio plays. Check visible active slot and state, capture transition artifacts, then test UI, keyboard, MIDI Program Change, and Stream Deck triggers. Verify the Stream Deck device and routing commands exposed by the installed build. | Pending | Pending |
| Virtual endpoint limits | Verify reported device count and per-device input/output maxima against the documented four devices with up to 256 inputs and 256 outputs each. Verify actual tagged I/O spanning first/middle/last channels at 44.1, 48, and 96 kHz. Record Windows WDM/WASAPI and virtual ASIO separately. Check upgrade/uninstall and remaining endpoints. | Pending | Pending |
| Sessions and portability | Save labels, maps, and snapshots. Reopen locally, import on a second system with a missing endpoint, remap, and confirm channel identity on recall. | Pending | Pending |
| NDI and AVB | Test discovery, transmit, receive, multichannel identity, clocking and peer recovery with a known-good remote endpoint. For AVB record Ethernet hardware, channel limits, and any driver or bridge required. | Pending | Pending |
| Endpoint and engine lifecycle | Measure recovery and audible discontinuities after hot-plug, sleep/wake, app restart and rate changes. Observe missing-endpoint state, accidental fallback, window close versus engine exit, first-patch usability, large-session navigation, and long-run stability. | Pending | Pending |

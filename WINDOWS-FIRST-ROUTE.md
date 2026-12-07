# First native Windows route acceptance

Run on December 7, 2026, on Windows 11 Pro build 26300. The x64 Release build used MSVC/VS 2022 and Windows SDK 10.0.26100.0. The console build uses local WASAPI process-loopback capture and shared render.

## Devices and signal

- Original playback and interference both used `Odyssey G60SD (NVIDIA High Definition Audio)`, endpoint `{0.0.0.00000000}.{f9489189-65b7-4695-a5de-defc6df4b2a3}`.
- The route rendered to `Dell AW2720HF (NVIDIA High Definition Audio)`, endpoint `{0.0.0.00000000}.{40983ca2-152d-4fd2-90c0-7ee0e01af060}`. Both output mixes operated at 48 kHz. The route was 44.1 kHz stereo with a 1,323-frame render buffer requested at 30 ms and a 2,048-frame queue prefill.
- Two separate instances of the signal fixture played simultaneously. The selected process played 557 Hz left and 911 Hz right. The other process played 1,337 Hz left and 1,777 Hz right. Both produced 0.025 left and 0.018 right peak amplitude at the original endpoint.

## Measured results

| Check | Result | Evidence |
| --- | --- | --- |
| App enumeration | Pass. Both fixture PIDs appeared as playing and the route targeted just the selected PID. | `build/verification-display/apps.txt`, `route.txt` |
| Stereo identity | Pass. Across 7 one-second destination windows, the 557 Hz signal measured 0.024983 on the left and the 911 Hz signal measured 0.017968–0.017969 on the right. Opposite-channel readings rounded to 0.000000 at six decimal places. | `build/verification-display/output.txt` |
| App isolation | Pass. The original endpoint carried all four tags across 9 one-second windows. Both decoy tones rounded to 0.000000 in either channel in all 7 destination windows. The test required at least 30 dB of suppression relative to the selected signal. | `build/verification-display/donor.txt`, `output.txt` |
| Endpoint unavailable and returned | Pass via Windows Sound Disable and Enable. WASAPI reported `0x88890004` (device invalidated). The Dell disappeared from the active endpoint list, the same process reported that it was waiting for the Dell, and it resumed on the same ID without operator route restart. The same expected stereo tags were present across 3 pre-loss and 5 post-return windows. The observed gap between unavailable and resumed log observations was roughly 11 seconds and included the manual toggle. | `build/recovery/events.txt`, `before.txt`, `after.txt`, `route.txt` |
| Source exit and restart | Pass. A running route stopped cleanly when the fixture exited. Relaunching the fixture and selecting its new PID restored the expected stereo peaks. | `build/source-restart/route-1.txt`, `route-2.txt` |

`CABLE Input (VB-Audio Virtual Cable)` returned `0x8889000A` when the initial run tried opening two fixture streams there. The successful run used two separate hardware-backed playback endpoints. The test measured the Dell’s Windows endpoint mix. Physical unplug/replug, signal at the analog jack, independent clock-drift correction, latency, and soak results remain open. The [Omnibus ledger](OMNIBUS-3.1-VERIFICATION.md) tracks competitor testing independently.

## Windows desktop build

The x64 Release build produced `build/Release/FreeRoute.exe`. It exposes app and endpoint selection, start and stop, stereo meters, and endpoint-loss status through the same routing engine used by `free-route.exe`. The console fixture passed after the engine was extracted from its original entry point. See `build/verification-desktop-refactor`.

The follow-up exercised the desktop controls and measured both Windows endpoint mixes. The original endpoint was the Odyssey G60SD and the selected destination was the Dell AW2720HF. The test selected the source by process ID and used the same independent per-channel and decoy tones as the console fixture.

| Desktop check | Observed result |
| --- | --- |
| Input selection and Start | Start was disabled with either selection missing. Selecting the test process and Dell output enabled Start. After starting, the app showed the active endpoint, enabled Stop, and locked the selectors. The meters showed −32 dBFS left and −35 dBFS right at both input and output. |
| Stereo identity and app isolation | The original endpoint carried all four tags in eight windows. The Dell carried the correct left and right tags in all seven windows, with at least 30 dB of suppression of the opposite-channel and unrelated-app tags. The rebuilt executable repeated the result in five additional destination windows. |
| Stop and restart | Stop cleared the meters and re-enabled the selectors. Both original app tags stayed present on the Odyssey. Across six Dell windows after Stop, its independent control tones remained measurable and both routed tones rounded to `0.000000`. A second Start restored the route and its live meters. |
| Source process exit | The first run caught a stale process still shown as Playing after it exited. The rebuilt app removed the selection, cleared both meters, disabled Start and Stop, and kept the Dell selected. The status instructs the operator to restart the app, refresh the list, and select it again. |

Endpoint measurements are in `build/verification-desktop-ui`. The Dell was verified at the Windows endpoint mix. The physical speaker or analog jack and desktop-driven output-disconnect recovery were outside this run. The shared engine’s earlier console-driven endpoint disable/enable result is above.

## Repeat stereo and isolation

```powershell
node tests/verify-route.cjs '{0.0.0.00000000}.{f9489189-65b7-4695-a5de-defc6df4b2a3}' '{0.0.0.00000000}.{40983ca2-152d-4fd2-90c0-7ee0e01af060}' build/Release build/verification-display
```

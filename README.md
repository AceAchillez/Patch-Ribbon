# Free Route

The first Windows build routes the stereo audio of one selected app process tree to one playback endpoint. It shows input and output peaks and waits for the selected endpoint to return if Windows takes it offline. The route keeps the app’s original playback active. Choose a different original playback endpoint to hear or measure the routed copy in isolation.

## Use the Windows desktop app

Open `build/Release/FreeRoute.exe`. Start playback in the source app, then click **Refresh list** and select its process and the playback output. Click **Start route** to start the stereo copy. The input and output meters show peak signal levels in dBFS. **Stop route** stops the copy. The status line reports when the app exits or when the selected output disappears and returns. The first desktop build shares the console’s single-route WASAPI engine.

## Build and run on Windows 11 x64

Use CMake, Visual Studio 2022 Build Tools with the C++ workload, and a Windows SDK that includes `audioclientactivationparams.h`.

```powershell
cmake -S . -B build -G 'Visual Studio 17 2022' -A x64
cmake --build build --config Release
.\build\Release\FreeRoute.exe
```

The console utility is also available for scripted routing and verification.

```powershell
.\build\Release\free-route.exe outputs
.\build\Release\free-route.exe apps
.\build\Release\free-route.exe route 12345 '<output ID>'
```

Start playback in the app before listing sessions, then use the PID and complete endpoint ID from the first columns. Press Ctrl+C to stop, or append a positive duration in seconds. If the source process exits, select its new PID to route it again. The process tree follows [Windows process loopback](https://learn.microsoft.com/en-us/samples/microsoft/windows-classic-samples/applicationloopbackaudio-sample/) and the destination uses shared WASAPI. The output must have a stereo Windows mix format. The route uses a 44.1 kHz stereo stream and Windows converts to the selected endpoint’s mix rate.

## Verify the route

Use two distinct stereo playback endpoints. Choose a quiet destination and an original endpoint where you can safely play the two low-level test signals. The probe measures the Windows destination mix via endpoint loopback. Node.js runs the two fixture processes and checks the measured frequencies.

```powershell
node tests/verify-route.cjs '<original output ID>' '<destination output ID>'
```

The test verifies that both apps have active sessions, all four tags reach the original output, and the destination receives the selected app’s two tags with at least 30 dB of channel and app isolation across its measured windows. Logs go to `build/verification` by default. To exercise recovery, keep the source playing and run a longer route. Disable the selected playback endpoint in the Windows Sound control panel, wait for the route status to report it unavailable, then re-enable the same endpoint. The route should resume automatically. A separate physical unplug and reconnect check covers driver and hardware behavior.

See the [Windows acceptance record](WINDOWS-FIRST-ROUTE.md), the [installed Omnibus test ledger](OMNIBUS-3.1-VERIFICATION.md), and the [Windows and macOS release checklist](HANDOFF.md#omnibus-parity-checklist-for-the-finished-release).

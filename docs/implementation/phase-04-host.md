# Phase 04 Windows host and local controls

[Desktop checklist](desktop-implementation-plan.md#phase-04-build-the-windows-application-host-and-local-controls) · [WinUI window](../../TouchDroid/TouchDroid/MainWindow.xaml) · [Host model](../../native/receiver/include/touchdroid/host.hpp)

**The simulated host passed the Phase 04 checks on x64 Windows 10.** The test peer was the in-process Phase 04 sample phone. The simulation uses documentation addresses, a five-minute pairing preview without credentials, and an unmeasured latency value. The Phase 04 package opens no receiver socket and performs no remote input or clipboard operations. Copy IP is a local, user-initiated copy of the sample address. Firewall verification, real enrollment and Android interoperability remain open.

The [Phase 06 package](phase-06-network.md) now starts in private network mode. Select a simulation in Settings to reproduce the original sample workflow.

## Evidence

Tested on Windows 10 build 19045, x64, with VS 2026, MSVC 19.52 and Windows App SDK 2.7.2. The source was the Phase 04 working tree based on `14191ede453d`. The final standard unsigned x64 Debug MSIX was 1,104,601 bytes with SHA-256 `b1ac5fb1cd4f2175476f0d4381ae9b1040614020deb9b882e7a374820291ece1`. Its executable matched the normal build and excluded the opt-in smoke test.

| Check | Expected and observed | Result |
| --- | --- | --- |
| Activation | A single responding WinUI window showed Listening. After connecting the sample and closing the window, the process continued with no visible window. A second packaged launch restored the same process and connected phone. | Pass |
| Overview and settings | The dark desktop showed the selected page, host, simulation badge, local controls and sample grants. Sign-in launch was off according to Windows, tray mode on, smoothing off and pairing closed. The smoke build also applied the light theme and visited all four pages. | Pass |
| Local control | Disconnect retained pairing. Grant changes, forget, pause, network loss, bind error and lock invalidated affected control. Resume required a new connection. Pairing expired at 300 seconds. A silent peer became unresponsive at four seconds and disconnected at eight. | Pass |
| Hidden window | Initial WTS registration and unlocked state succeeded. With the window hidden and sample replies stopped, a synthetic WTS lock message ended control and pairing and blocked both attempts to restart them. Unlock rechecked the OS and left the phone disconnected. | Pass |
| Tray | Explorer reported the icon present. The test removed that icon and delivered TaskbarCreated. Explorer reported the replacement. The tray callback restored the window and the pause and resume commands updated admission. | Pass |
| Exit | With tray mode disabled, closing the stalled sample window exited. In the instrumented run, tray exit during a stall completed in under two seconds. The icon lookup failed after removal and the test found no surviving receiver process. | Pass |
| Sign-in policy | Unit tests covered disabled, enabled, disabled by user, disabled or enabled by policy and unknown states. Policy and unknown states were read-only. No startup setting or machine policy was changed. | Pass |
| Workers | A gated clipboard completion did not block ordered input or pause. Its old epoch was rejected after reconnect. Pairing time advanced without pumping the UI. Repeated stop and post-stop commands were harmless. | Pass |

The [native tests](../../tests/host_tests.cpp) passed 8/8 in each of x64 and x86 Release. ARM64 Release cross-built only. The [in-package checks](../../tests/host_smoke.hpp) and [process check](../../tools/test-desktop-host.ps1) passed 14/14 on x64 Debug. The temporary development registration was removed. This run did not lock the workstation, restart Explorer, install a managed policy, test a physical phone or execute ARM64 binaries. Repeat real OS transitions and visual inspection of both themes on the release matrix before claiming full AC-08 and AC-09 coverage.

## Ownership and shutdown

[App startup](../../TouchDroid/TouchDroid/App.xaml.cpp) elects the packaged owner using AppInstance and redirects later activations to its UI dispatcher. [The window](../../TouchDroid/TouchDroid/MainWindow.xaml.cpp) registers WTS notifications before querying session state. A failed registration or unknown session leaves admission closed. The window persists tray and smoothing preferences in per-package local settings. Windows owns sign-in state. The simulated device and its grants reset on process restart in Phase 04. [Phase 05](phase-05-profiles.md) added separate persistence for the simulation.

[The host](../../native/receiver/src/host.cpp) serializes state changes under a short lock. The transport clock, input queue and clipboard queue use separate workers. Workers accept bounded local jobs only. A session change invalidates its epoch and drops queued jobs. An asynchronous consumer checks the epoch before using a result. Timer notifications post weak references and the UI reads a fresh snapshot. Shutdown guards UI callbacks, closes admission, invalidates pairing and control, drops work, wakes and joins the timer, clipboard and input workers, then removes WTS and tray registrations. No step waits for a peer acknowledgment.

## Reproduce

Run in PowerShell 7 on an unlocked development desktop with the [Phase 01 prerequisites](phase-01-build.md). The interactive smoke test uses Windows PowerShell for AppX registration. It extracts the built MSIX into an ignored artifacts directory, changes the development identity and labels, and refuses to replace an existing test registration. The smoke code runs only in the opt-in Debug build under that test identity.

```powershell
./tools/build-desktop.ps1 -Job Native -Platform x64 -Configuration Release -RequireExecution
./tools/build-desktop.ps1 -Job Native -Platform x86 -Configuration Release -RequireExecution
./tools/build-desktop.ps1 -Job Native -Platform ARM64 -Configuration Release
try {
    $env:TouchDroidHostSmoke = 'true'
    ./tools/build-desktop.ps1 -Job Package -Platform x64 -Configuration Debug
    powershell.exe -NoProfile -File ./tools/test-desktop-host.ps1
    if ($LASTEXITCODE) { throw 'Host smoke test failed.' }
} finally {
    Remove-Item Env:TouchDroidHostSmoke -ErrorAction SilentlyContinue
    ./tools/build-desktop.ps1 -Job Package -Platform x64 -Configuration Debug
}
```

For the separate repeat-activation check, use a standard development deployment with the executable and XBF files from the same MSIX. Connect the sample, close to tray, relaunch and compare the process ID and connection. Disable tray mode in the isolated preview, select **Settings → Stop replies** and close. Verify the preview process exits. An incremental build left an old executable in the loose AppX folder during testing, so the verified runs used the MSIX contents directly.

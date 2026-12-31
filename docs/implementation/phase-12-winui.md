# Phase 12. Finish the WinUI workflow and desktop recovery tests

**Implementation and test record · Physical acceptance remains open**

[Desktop checklist](desktop-implementation-plan.md#phase-12-finish-the-winui-workflow-and-desktop-recovery-tests) · [Phase 11 report](phase-11-clipboard.md) · [Windows requirements](../specifications/product-specification.md#windows-receiver) · [Acceptance criteria](../specifications/acceptance-criteria.md#functional-acceptance)

## Goal and scope

A Windows user can see which phone has control, what it can do and how to stop it, even when the phone stops responding. Complete the four WinUI pages and verify the packaged receiver through failure, recovery and restart.

Start from `bea03f9` and the [Phase 04–11 work](README.md). The desktop already supports all seven features. Reuse the listener, pairing, session and profile snapshots. Preserve the [frozen specifications](../specifications/README.md), wire format and existing permission defaults. Android is a test peer in this phase. Keep the full release matrix and performance qualification in [Phase 13](desktop-implementation-plan.md#phase-13-qualify-the-packaged-release-candidate).

An unchecked item can include implemented behavior that still needs a live, physical or accessibility walkthrough.

## Implementation and test record

The Windows host uses [dispatcher-owned state](../../native/receiver/include/touchdroid/desktop_state.hpp) and reads link, pairing, controller and input health under one listener lock. Overview displays effective session grants. Paired devices displays protected records keyed by the full device fingerprint. A pending request remains reachable from every page. The approval handlers capture the attempt and listener generation. Status and error announcements exclude changing countdowns and latency.

[Local commands](../../native/windows/src/network.cpp) signal cancellation before waiting for the worker. Profile edits await the affected phone's block on a background thread before writing. Pause, lock and exit retire the listener asynchronously. Restart waits for retirement, and stale notifications cannot repopulate a replacement listener. A failed phone edit leaves the affected phone blocked and the stored permissions visible for retry.

Tests ran on Windows 10 22H2 build 19045.7943, x64, from the working tree based on `bea03f9`. The probes use synthetic peers and recording adapters. All ten frozen document checksums matched [baseline.sha256](../specifications/baseline.sha256).

| Check | Observed result |
| --- | --- |
| Native, protocol and transport Debug | 42/42, 6/6 and 73/73 passed. The two additions are `native.host_desktop` and `session.local-stop`. |
| Native Release | 42/42 passed. |
| Three consecutive targeted runs | 24 native and 53 transport cases passed each time, 231 executions. |
| Timing investigation | `native.input_idle` and `native.win_input_gate` failed in the initial concurrent Debug build. A separate full native run passed with unchanged deadlines. Both then passed five additional consecutive runs each. The initial failures could not be reproduced. |
| Opt-in Debug package | The executable matched the build and the checker detected the smoke marker. The runner passed 16 first-launch and 22 restart checks. It confirmed process exit and removed the test registration. A separate Appx query confirmed cleanup. |
| Ordinary Debug package | Version 1.0.0.0, x64, identity `b3ec5128-6a8c-4f2f-9e83-70b8ac99cf2e`, unsigned, seven third-party notices. The executable matched the build. The checker found no smoke marker or tested preview strings in the executable, XBF or PRI. The ordinary package was inspected without installing it. |
| Diagnostics | The app source review found a fixed activation failure message. Smoke output uses fixed check descriptions. The Windows LocalDumps key had no explicit global dump settings or TouchDroid override. System crash-report capture and redaction still require controlled verification. |
| Physical Android peer | ADB reported zero authorized devices. The four walkthroughs below remain unverified. |

### Package fingerprints

| x64 Debug artifact | SHA-256 |
| --- | --- |
| Ordinary MSIX | `5D09CE5B9C9B0D1B2A63CA3F92D7069006265473B039E2A951912CAF51AC5D9D` |
| Ordinary executable | `B80B4E82D7CDAAEADEA69F92AD398D7336AC12781120B7CABE6AAD7D788513AA` |
| Opt-in smoke MSIX before test registration | `C80D535FC703135DD9948D17381769F52F17582E3ABCD3609AC656F66CC3A03A` |
| Smoke executable | `59A7E2389FED796D187D61171168CE1EDA9A49EBB931B449C6D134D32EDF8D1F` |

### Packaged host checks

The opt-in build used version 1.0.0.0 and the runner registered the extracted layout under `TouchDroid.Phase04.Preview228`. The fixture created two synthetic records with matching labels. The first launch checked IPv4 and IPv6 data, suspension and resume, all four clipboard summaries, unmeasured latency, loss of replies, session cleanup, leading-zero PIN display and two successive approval requests. The second launch checked saved settings, an obsolete preview preference, selection by fingerprint, delayed persistence with a queued dispatcher callback, duplicate suppression, an offline edit, Forget, input-page focus, tray recovery and exit. It removed the disposable signing key.

| Recovery area | Automated evidence | Remaining live check |
| --- | --- | --- |
| Network eligibility, bind and discovery | `listener.lifecycle`, `listener.policy`, `listener.bind`, `listener.ipv4`, `listener.ipv6` and `listener.monitor` passed. | Verify the actual adapter, firewall rule, multicast failure and live UI on each network. |
| Enrollment and trust | Pairing window, QR, PIN, persistence failure, cooldown, rejection and re-pairing probes passed. | Scan the actual QR, verify phone fingerprints and restart after each edit and revocation. |
| Control and cancellation | `session.local-stop`, `session.liveness`, `session.termination`, `session.pause-health`, `input.stall` and `input.edit` passed. | Check held input and the visible release warning on a controlled desktop. |
| Clipboard | `clip.grants`, `clip.timeout`, `clip.revoke` and `clip.isolation` passed with recording backends. | Exercise both directions with isolated synthetic system clipboard data and a physical phone. |

The packaged fixture uses synthetic addresses and checks the Copy IP data package without writing the system clipboard. It sends window messages for suspend, session changes and tray recreation. Actual Windows lock, sleep, Explorer restart, network changes, live keyboard and clipboard effects, repeated activation, Narrator and the scaling and contrast matrix still need an interactive walkthrough.

## 12.1 Remove simulation and placeholder content from ordinary builds

- [x] Remove the receiver-mode simulation choices, sample phone, stall and restore commands from the normal Debug and Release UI and accessibility tree. Remove the sample paths from ordinary event handlers. Ignore legacy `PreviewMask` data without changing real trust records or preferences.
- [x] Keep simulated state available only to the opt-in Debug [host smoke test](../../tests/host_smoke.hpp) under `TD_HOST_SMOKE` and its separate package identity. Keep the test peer isolated from live listeners, real input and the system clipboard.
- [x] Replace sample XAML defaults with neutral loading or unavailable states. Audit the [input page and device list](../../TouchDroid/TouchDroid/MainWindow.xaml), [subtitles and tray tooltip](../../TouchDroid/TouchDroid/MainWindow.xaml.cpp) and [network selector](../../TouchDroid/TouchDroid/DesktopNetwork.cpp). In particular, remove the live claim that no pointer events are sent and the hardcoded simulation tooltip.
- [ ] Inspect first paint, startup with old preview settings, navigation, reconnect and tray recreation. No sample name, documentation address, mock PIN, fabricated RTT or simulation action may appear in an ordinary package.

## 12.2 Complete Overview, Quick pairing and Paired devices

- [ ] Render Overview from current host, link and session snapshots. Show desktop name, state, selected interface address, UDP port, discovery and firewall status. Verify Copy IP copies exactly the selected IPv4 or IPv6 address. Disable it when the address is unavailable.
- [x] Show Connected only after `Ready` commits. Display the admitted label, peer address, effective grants and most recent RTT from a matched Pong. Show latency unavailable until measured. Discard stale callbacks and clear old peer data on termination. Preserve the peer identity while Unresponsive.
- [ ] Start with pairing closed. Exercise QR and six-digit PIN flows, including leading zeroes. Show the live countdown, requesting label and fingerprint. Bind Allow and Reject to the current attempt. Clear QR and PIN on proof, dismissal, expiry, lock or completion. Test a late click after expiry and a second attempt with different grants.
- [ ] In [device management](../../TouchDroid/TouchDroid/DesktopProfile.cpp), preserve selection by peer identity across list refreshes. Pair two phones with identical labels. Distinguish them by fingerprint, change one phone's grants offline, restart, then forget it and restart again. Verify the other phone retains its grants and can stay connected.

## 12.3 Verify input, clipboard permissions and settings

- [ ] Show stored per-device grants separately from the features authorized for the current session. Test a full peer (`127`), a pointer-and-buttons peer (`3`) and zero effective grants. Disable unavailable actions. Editing an affected grant invalidates that session before further dispatch.
- [x] Explain that keyboard and named shortcuts operate desktop apps. Direct clipboard read transfers desktop text to the phone. Direct write transfers phone text to the desktop. Disabling these transfers does not prevent authorized keyboard use. Explain that an empty direct write clears the current clipboard, including other formats.
- [ ] Verify the matrix below with synthetic text and a peer advertising both clipboard features. Keep the five input grants enabled for this matrix. Check approval, saved permissions after restart, active summary and the actual operation in each direction.

| Clipboard bits | Effective mask | Read | Write |
| --- | --- | --- | --- |
| 0, new approval default | 31 | Denied | Denied |
| 32 | 63 | Allowed | Denied |
| 64 | 95 | Denied | Allowed |
| 96 | 127 | Allowed | Allowed |

- [ ] Confirm smoothing defaults off, both toggles stay synchronized and movement changes on the live worker. Verify sign-in startup defaults off and minimize to tray defaults on. Persist changes and pause across restart. Display the effective OS setting and explain when Windows prevents a change.

## 12.4 Keep local controls responsive and recover from failures

[Profile edits](../../TouchDroid/TouchDroid/DesktopProfile.cpp) and [pairing and shutdown handlers](../../TouchDroid/TouchDroid/DesktopNetwork.cpp) use [listener methods](../../native/windows/src/network.cpp) that separate cancellation from blocking cleanup. Verify these paths during the manual walkthrough.

- [x] Separate immediate local cancellation from slower cleanup. Invalidate dispatch for the affected generation before profile I/O. Move blocking waits and joins off the UI thread. Keep resource owners alive through cleanup. Apply completion on the dispatcher only if the peer, attempt and listener generation still match.
- [ ] Stall the listener, delay profile persistence and block a clipboard read in separate tests. While work is pending, verify a queued UI callback runs, no new affected input reaches the sink, and local stop requests take effect without a peer reply. Prevent duplicate submissions. Report failed saves accurately and preserve the ability to retry.
- [ ] Test pause, disconnect, Forget, lock and exit separately with held input. Verify one release per owned input, queue disposal, clipboard cancellation and the correct close reason or native failure. Disconnect retains trust. Forget removes it. Pause stops all sessions and enrollment. Exit also withdraws discovery and releases the port.
- [ ] Exercise suspend/resume, lock/unlock, network switching, repeated launch and tray recreation. Verify a single receiver, a usable tray or visible fallback window, and fresh admission after interruption. Test window close with tray mode on and off, including exit during pairing and control.

### Recovery matrix

| Trigger | Visible state and local recovery | Pass condition |
| --- | --- | --- |
| No eligible network or adapter removed | Explain private-network eligibility. Recheck when an eligible adapter appears. | Clear stale endpoints and discovery. Publish only on the newly selected interface. |
| UDP port occupied or listener setup failed | Distinguish port conflict from setup failure. Offer retry after the cause is resolved. | No usable listener is advertised until binding succeeds. Recovery creates one listener. |
| Discovery unavailable, multicast blocked or firewall uncertain | Show known discovery status and offer manual address or QR. Show Blocked or Unknown as appropriate and explain how to review the private-network rule. | Verify unicast separately. Show Verified only for a matching rule on the current interface and UDP listener. |
| Trust store unavailable, edit failed or certificate expired | Show the specific failure. Offer a safe retry, clock check or certificate renewal as appropriate. | Preserve identity. Keep affected access blocked until recovery. Never present an unsuccessful edit as saved. |
| Pairing expired, rejected or cooling down | Remove credentials and approval actions. Display remaining cooldown where applicable. | Reopen only when eligible and explicitly requested. Stale approvals cannot succeed. |
| Input injection or release failed | Show a local warning and any unresolved held-input risk. | Stop affected control, preserve the warning through teardown and never replay commands. |

## 12.5 Check accessibility and layout

- [ ] Navigate all four pages, tray commands, permission checkboxes and recovery actions by keyboard. Verify logical Tab and Shift+Tab order, visible focus and Enter or Space activation. Confirm collapsed controls leave the tab order.
- [ ] Test the inline approval panel with Narrator. Announce a new request once, identify the phone and make the fingerprint and each grant accessible. Avoid automatic focus on Allow. Restore focus to a visible pairing control after dismissal, expiry or completion. Verify pending requests remain discoverable after navigation or tray restore.
- [ ] Announce meaningful state changes and errors without repeating each countdown or RTT update. Verify accessible names for icon-only buttons. Convey status through text as well as color.
- [ ] Test light, dark and Windows contrast themes at minimum window size and maximized. Exercise 100%, 150% and 200% display scaling, large text, long device labels and IPv6 addresses. Ensure controls remain reachable, fingerprints readable and QR codes scannable.

## 12.6 Run automated regression and packaged app checks

The [Phase 11 baseline](phase-11-clipboard.md#automated-results-for-x64) is 119 x64 Debug tests (41 native, 6 protocol, 72 transport) and 41 native Release tests. Both suites retain the baseline cases. See the [test record](#implementation-and-test-record) for additions and results.

| Test layer | Coverage and evidence |
| --- | --- |
| [Host tests](../../tests/host_tests.cpp) and [native test registration](../../tests/CMakeLists.txt) | Add deterministic tests for live state mapping, stale completion rejection, per-peer selection, preference restoration and recovery transitions. |
| [Session](../../tests/quic/session_tests.hpp), [input](../../tests/quic/input_tests.hpp) and [clipboard](../../tests/quic/clipboard_tests.hpp) probes | Exercise stalled work, cancellation order, one-time release, fresh admission, grant changes and no replay. Use fake clocks and recording backends. |
| [Host smoke fixture](../../tests/host_smoke.hpp) and [runner](../../tools/test-desktop-host.ps1) | Update the test scenario and expected assertions together. Keep its separate identity and verify restart, focus, navigation, tray and teardown. |
| Ordinary MSIX | Inspect the actual runtime UI and accessibility tree for sample content. Verify the packaged executable matches the intended build and smoke instrumentation is absent. Record package identity, version and hash. |

Run the [build script](../../tools/build-desktop.ps1) from the TouchServer root. Stop and investigate any failing job before recording a pass.

```powershell
foreach ($job in 'Native','Protocol','Transport') {
    ./tools/build-desktop.ps1 -Job $job -Platform x64 -Configuration Debug -RequireExecution
}
./tools/build-desktop.ps1 -Job Native -Platform x64 -Configuration Release -RequireExecution
./tools/build-desktop.ps1 -Job Package -Platform x64 -Configuration Debug
ctest --test-dir artifacts/x64-Debug/native -C Debug -R '^native\.(host|session_|clip_|win_input_)' --repeat until-fail:3 --no-tests=error --output-on-failure
ctest --test-dir artifacts/listener-x64 -C Debug -R '^(listener|session|input|clip)\.' --repeat until-fail:3 --no-tests=error --output-on-failure
```

The [package checker](../../tools/test-desktop-package.ps1) compares the packaged executable with the build, scans compiled resources for preview content and reports identity, version, signatures, notices and SHA-256 hashes. Use Windows PowerShell for the Appx runner.

```powershell
$env:TouchDroidHostSmoke = 'true'
./tools/build-desktop.ps1 -Job Package -Platform x64 -Configuration Debug
./tools/test-desktop-package.ps1 -HostSmoke
powershell.exe -NoProfile -File ./tools/test-desktop-host.ps1
$env:TouchDroidHostSmoke = 'false'
./tools/build-desktop.ps1 -Job Package -Platform x64 -Configuration Debug
./tools/test-desktop-package.ps1
```

Use the separate opt-in x64 Debug build for the interactive smoke runner. It selects the newest Debug MSIX and requires an unlocked development desktop. Check the selected artifact and test identity before registration. Rebuild the ordinary package with the flag off before the live walkthrough. Keep real input and clipboard tests in an isolated environment with synthetic data and a local stop available.

## 12.7 Collect physical-device acceptance evidence

Use a physical Windows host and a compatible physical Android phone. Follow the [frozen acceptance cases](../specifications/acceptance-criteria.md#functional-acceptance) and [protocol deadlines](../specifications/protocol-specification.md#timers-and-limits). Capture desktop and phone observations separately.

| Case | Walkthrough and required evidence | Status |
| --- | --- | --- |
| AC-02 | Exercise private IPv4 and IPv6 in both themes. Compare names, selected endpoint, Copy IP, firewall and measured RTT with the actual connection. Block multicast while retaining unicast and verify manual and QR paths. Deny Android permissions separately, remove the network and force a bind conflict. Confirm distinct states and no false Connected indication. | Open |
| AC-08 | With held inputs, run separate pause, lock, disconnect, grant edit and revocation sessions. Record cleanup and close reasons, rejection while locked, fresh admission after resume and refusal of a revoked phone. | Open |
| AC-09 | Record fresh defaults, change settings, restart and check persistence including pause and effective startup state. Exercise tray close, restore and exit. Verify discovery withdrawal and local controls with an unreachable phone. | Open |
| AC-10 | With no held input, stop inbound application traffic. Observe Ping at 2 seconds, Unresponsive and input suspension at 4, another Ping at 6 and closure at 8. Check recovery just before expiry and fresh admission after expiry. Verify immediate retry followed by 1, 2, 4, 8, 16 and capped 30-second delays with jitter. Check fresh session ID and counters, no replay and cancellation of retries after explicit disconnect. | Open |

### Evidence and exit decision

- [ ] Record revision, package and peer builds, OS versions, architecture, devices, network conditions, test steps, expected and observed results, pass/fail or blocked status, and a link to each redacted artifact. Include before/after restart evidence and an accessibility walkthrough.
- [ ] Inspect diagnostics and crash-report settings against [POL-03](../specifications/product-specification.md#permissions). Use synthetic identities and redact identifying details. Exclude private keys, PINs, QR codes, pairing URIs and secrets, keystrokes, typed text and clipboard contents from evidence and reports.
- [ ] **Exit 12** requires passing automated and packaged checks, no production simulation controls, responsive local shutdown and complete AC-02, AC-08, AC-09 and AC-10 evidence. Mark unavailable hardware or skipped checks unverified. Track [Phase 11 AC-14](phase-11-clipboard.md#remaining-open-items) separately until its outstanding Windows and phone checks pass.

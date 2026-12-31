# TouchDroid Desktop implementation plan

[Implementation guide](README.md) · Windows receiver · Version 1.0 · **[Phase 12 WinUI](phase-12-winui.md) passed native, protocol and transport tests on x64.** Controlled Windows and physical-phone checks remain open.

The [WinUI solution](../../TouchDroid.slnx) targets x86, x64 and ARM64. The [main window](../../TouchDroid/TouchDroid/MainWindow.xaml) runs a private-network receiver in the signed-in user's desktop session. Leave the original TouchServer repository and its listeners out of the build.

## How to track progress

- Check a subtask after verifying its result. Check a parent task when all its subtasks pass. Check each phase exit only after recording the evidence named there.
- For blocked work, leave the box open and record the missing dependency, affected configuration and next check beside it. A simulated peer can support development. It cannot establish phone interoperability.
- Keep evidence with the build or test report. Record the revision, Windows build, architecture, peer version, expected result, observed result and pass or fail. Use synthetic input and redact sensitive data.
- Android appears here only as a test peer and consumer of the shared protocol. The [product](../specifications/product-specification.md), [wire contract](../specifications/protocol-specification.md) and [acceptance criteria](../specifications/acceptance-criteria.md) govern completion. The [architecture](high-level-architecture.md) and [technology choices](technology-stack.md) guide implementation.

## Phase map

The dependency column identifies the work needed for integration. Independent work can start earlier against test doubles. Acceptance IDs identify the cases each phase prepares or exercises. Run all cases again on the release candidate.

| Phase | Deliverable | Depends on | Acceptance |
| --- | --- | --- | --- |
| [01](#phase-01-establish-the-windows-build-and-test-harness) | Reproducible packaged build and test harness | Existing solution | AC-01 |
| [02](#phase-02-qualify-dependencies-before-committing-to-the-stack) | Evidence for native library choices | 01 | AC-03, AC-04, AC-05 |
| [03](#phase-03-implement-the-portable-protocol-boundary) | Shared wire codec and compatibility fixtures | 01 | AC-06 |
| [04](#phase-04-build-the-windows-application-host-and-local-controls) | Windows host and local controls | 01 | AC-08, AC-09 |
| [05](#phase-05-establish-identity-pairing-records-and-preferences) | Persistent identity, trust and settings | 02 signing, 04 | AC-05, AC-09 |
| [06](#phase-06-bring-up-private-network-listening-and-discovery) | Private-network listener and discovery | 02 transport, 03–05 | AC-02, AC-05 |
| [07](#phase-07-complete-qr-and-pin-enrollment) | QR and PIN pairing | 02 providers, 05–06 | AC-03, AC-04, AC-05 |
| [08](#phase-08-admit-monitor-and-revoke-a-single-controller) | Admission, grants and session lifecycle | 06–07 | AC-07, AC-08, AC-10 |
| [09](#phase-09-prove-input-ordering-and-recovery-without-desktop-effects) | Ordered input with a recording adapter | 03, 08 | AC-06, AC-11, AC-13 |
| [10](#phase-10-enable-windows-pointer-keyboard-and-media-input) | Native Windows input | 09 | AC-08, AC-11, AC-12, AC-13 |
| [11](#phase-11-implement-independent-clipboard-transfers) | Explicit clipboard transfers | 08 | AC-14 |
| [12](#phase-12-finish-the-winui-workflow-and-desktop-recovery-tests) | Integrated WinUI experience and recovery | 04–11 | AC-02, AC-08, AC-09, AC-10 |
| [13](#phase-13-qualify-the-packaged-release-candidate) | Qualified MSIX release candidate | 01–12 | AC-01 through AC-15 |

Phases 02, 03 and 04 can proceed independently after the baseline build. Track the transport, signing, PIN and QR decisions separately. A pending PIN provider need not block QR development. Both methods are required for v1. Keep real desktop input disabled through Phase 09.

## Phase 01. Establish the Windows build and test harness

[Build matrix, launch check and native test evidence](phase-01-build.md#local-evidence) · Six unsigned packages built. ARM64 cross-built only. The x64 Debug launch used a temporary development identity.

- [x] **01.1 Reproduce the current desktop application.**
  - [x] Record Visual Studio, MSVC, Windows SDK, Windows App SDK, C++/WinRT, NuGet and MSIX packaging prerequisites from the existing projects.
  - [x] Restore a clean checkout, build x64 Debug and Release, install the development package and confirm that the empty window opens and exits.
  - [x] Build x86 and ARM64 configurations. Distinguish a successful cross-build from installation and runtime verification on each target.
- [x] **01.2 Establish module boundaries.**
  - [x] Separate portable protocol, transport and receiver logic from WinUI and Windows-specific adapters. Keep MSIX packaging attached to the existing application.
  - [x] Define replaceable clock, identity, storage, network, input and clipboard interfaces. Give each resource a named owner and shutdown path.
  - [x] Keep generated files, local signing material and machine-specific paths outside tracked source.
- [x] **01.3 Create repeatable desktop tests.**
  - [x] Set up native unit tests, a controllable monotonic clock, an in-memory peer and a recording input adapter that cannot affect the desktop.
  - [x] Add build and test jobs for the supported configurations. Retain diagnostics for failed builds without including user data.
- [x] **Exit 01.** Attach the clean-build matrix, package launch evidence and a passing test run that requires neither a physical phone nor desktop input.

## Phase 02. Qualify dependencies before committing to the stack

Use the [library evaluation criteria](technology-stack.md#shared-protocol-and-transport). Each candidate needs a recorded decision and evidence.

[Windows QUIC and TLS results](phase-02-transport.md) · Release passed 8/8 on x64 and x86. ARM64 cross-built. The physical Android peer, Windows build 17763 and ARM64 runtime checks remain open.

- [ ] **02.1 Prove QUIC and TLS compatibility.**
  - [x] Build the proposed ngtcp2 and BoringSSL revision pair for Windows. Record compiler requirements, architecture coverage, license, source revision and checksum.
  - [x] Use a Windows test listener and test peer to exercise both ALPNs, stream IDs 0, 2 and 4, and a Motion datagram. Check the required DATAGRAM receive limit.
  - [ ] Prove certificate authentication with a non-exportable CNG key and a physical Android peer using its platform key. Verify that the actual peer public key is available for pinning.
  - [x] Confirm rejection of a missing certificate, wrong pin, incompatible version and absent DATAGRAM support on a control connection. Verify fresh handshakes with no early data.
  - [ ] Repeat on the minimum Windows target and each proposed architecture. Record failures before choosing a library or revising the candidate list.
- [ ] **02.2 Qualify enrollment and serialization libraries.** [Windows results and offline camera checklist](phase-02-enrollment.md)
  - [x] Verify a maintained provider against the [exact PIN profile](../protocols/pairing.md#pin-interoperability-profile) and independent confirmation fixtures. Leave the selection open if no candidate passes.
  - [ ] Test the proposed QR generator with maximum-length supported pairing addresses, IPv6, both themes and a physical phone scanner while offline. All eight desktop fixtures passed on x64 and x86. A physical Android scanner is still needed.
  - [x] Select matching protobuf generator and C++ runtime versions. Confirm explicit field presence and access to wire tags before decoding.
- [ ] **Exit 02.** Attach a decision for each dependency, the tested version matrix and phone interoperability evidence. Record any failed target as unresolved. Do not weaken the wire contract to close this phase.

## Phase 03. Implement the portable protocol boundary

[Desktop AC-06 report, shared archive and checksums](phase-03-codec.md) · x64 and x86 passed. ARM64 cross-built. Android execution remains open. See [Phase 09](phase-09-input.md) for the desktop input-ordering checks.

- [x] **03.1 Establish one schema and registry.**
  - [x] Cover all 24 [message kinds](../specifications/protocol-specification.md#message-registry), including exact field tags, types, presence, directions, channels and allowed connection states.
  - [x] Document the shared source archive layout, revision and checksum. Verify a clean consumer can build it without the desktop solution or a sibling checkout.
- [x] **03.2 Bound and validate incoming data.**
  - [x] Implement stream framing for split prefixes, partial bodies and coalesced messages. Check channel-specific sizes before allocation. Handle unprefixed datagrams separately.
  - [x] Reject duplicate known tags before protobuf merging, including nested Motion fields. Verify zero values, unknown optional fields, invalid UTF-8, wrong types and out-of-range values.
  - [x] Route invalid reliable messages to the specified close path. Drop malformed datagrams without changing state. Keep parsing independent of UI and native input.
- [x] **03.3 Establish interoperability evidence.**
  - [x] Decode the independent [Ping](../protocols/session-management.md#ping-fixture) and [Motion](../protocols/input-commands.md#motion-fixture) fixtures. Compare field values and presence.
  - [x] Exercise one valid exchange per kind, both directions where permitted, reordered fields, maximum lengths and maximum-plus-one lengths. Repeat with incorrect stream and direction.
- [x] **Exit 03.** Attach the AC-06 desktop codec report and shared fixture revision. Track peer execution and input-ordering checks separately until integration.

## Phase 04. Build the Windows application host and local controls

[Host test record](phase-04-host.md) · x64 packaged simulation passed. Lock and taskbar changes used synthetic Windows messages. Managed startup policy was tested in the state model.

- [x] **04.1 Establish lifetime and threading.**
  - [x] Create one receiver owner per signed-in user. Redirect subsequent launches to the existing instance and restore its window.
  - [x] Separate UI dispatch, transport timers, serialized input and clipboard work. Define cancellation order and ignore late callbacks after teardown.
  - [x] Observe initial Windows lock state and session changes even when the window is hidden. Keep admission closed while locked.
- [x] **04.2 Build the WinUI shell using simulated state.**
  - [x] Create Overview, Paired devices, Input and gestures, and Settings navigation using the [light](../design/touchdroid_desktop_overview_winui_3.html) and [dark](../design/touchdroid_desktop_overview_dark_winui_3.html) designs.
  - [x] Model receiver availability, pairing window and active controller separately. Show distinct unavailable, listening, paused, connected, unresponsive and error states.
  - [x] Wire pause, resume, disconnect, forget and exit to local commands. Verify that no command waits for the phone.
- [x] **04.3 Implement tray and sign-in integration.**
  - [x] Provide reopen, pause or resume, and exit actions. Handle notification area recreation, repeated launches and close-to-tray behavior.
  - [x] Register packaged startup support, default it off and surface the effective OS setting. Test the disabled-by-policy case.
- [x] **Exit 04.** Demonstrate launch, second activation, tray close, reopen, lock and clean exit with a deliberately stalled test peer. Confirm no orphan process or tray icon.

## Phase 05. Establish identity, pairing records and preferences

[Phase 05 profile test record](phase-05-profiles.md) · Restart, renewal, corruption and failed-write checks passed. A different Windows token could not access the first user's key or records. Exit remains open until the second user can also create and reopen an independent profile with the same key name.

- [x] **05.1 Provision the desktop identity.**
  - [x] Create or reopen the signed-in user's persistent CNG signing key and compatible certificate. Derive the device ID from the actual certificate public key.
  - [x] Verify identity survives restart and certificate renewal with the same key. Treat a replacement key as a new identity requiring explicit enrollment.
  - [x] Handle inaccessible keys, expired certificates and corrupt trust data without admitting a controller or silently replacing trusted identities.
- [x] **05.2 Persist per-user state.**
  - [x] Store peer pins, labels and seven independent grants in a versioned, protected store. Use atomic updates and test interruption during a write.
  - [x] Keep preferences separate from identity material. Apply [CFG-01](../specifications/product-specification.md#initial-settings) to fresh profiles and restore saved pause, tray, startup and smoothing choices.
  - [x] Verify offline edits and removal survive restart. Prevent logs, crash reports and settings exports from containing credentials, typed content or clipboard payloads.
- [ ] **Exit 05.** Attach restart, renewal, failed-write and corruption test results. Demonstrate separation between two Windows user profiles.

## Phase 06. Bring up private-network listening and discovery

[Phase 06 network matrix](phase-06-network.md) · Local x64 checks passed. The host had only a public profile. Firewall decisions, mixed networks and DNS-SD transitions used controlled fixtures. Live registration, firewall scope and service removal need a private LAN. No authorized Android peer was available.

- [ ] **06.1 Select and monitor eligible interfaces.**
  - [x] Resolve Windows network profiles, local addresses and IPv6 scope. Exclude ineligible interfaces and handle simultaneous private and public adapters.
  - [x] Bind the actual QUIC listener on UDP 5480 by default. Report no eligible network and address-in-use failures separately. Do not start a legacy or TCP listener.
  - [ ] Inspect the effective firewall scope for the selected listener. Distinguish verified, blocked and unknown states without silently changing firewall policy.
- [ ] **06.2 Publish and withdraw the service.**
  - [ ] Register the [DNS-SD records](../protocols/device-discovery.md#desktop-advertisement) only after binding succeeds. Update pairing availability and receiver state without publishing device secrets.
  - [x] Display the selected address, network, UDP port and firewall status. Verify Copy IP returns the displayed address.
  - [ ] On interface loss, profile change or exit, invalidate affected connections, withdraw stale records and re-evaluate eligibility before advertising again.
- [ ] **06.3 Test reachability independently of trust.**
  - [ ] Confirm discovery on IPv4 and IPv6 with a phone. Block multicast while retaining unicast and verify that the advertised endpoint remains reachable by direct address.
  - [ ] Confirm that discovery alone cannot create a session, inject input or open pairing. Retest after Wi-Fi changes and sleep or resume.
- [ ] **Exit 06.** Attach the AC-02 network matrix, including a failed bind, mixed network profiles, multicast loss and service removal. Defer authenticated direct-entry checks to Phase 07.

## Phase 07. Complete QR and PIN enrollment

[Phase 07 enrollment report](phase-07-pairing.md) · 29/29 QUIC, listener and pairing tests passed on x64 Debug (`td-pin` 2/2, `Native` 9/9). Unsigned x64 Debug MSIX built with all seven license notices. Physical Android interoperability, camera scanning and x86/ARM64 Rust targets remain open.

- [x] **07.1 Control the pairing window locally.**
  - [x] Start closed. On local request, generate fresh window credentials, show the QR and six-digit PIN with leading zeros, and start the five-minute countdown.
  - [x] Allow one pending attempt, enforce per-source rate limits and count failed, abandoned and timed-out challenges across the window. Invalidate both credentials after five failures and enforce the 60-second cooldown.
  - [x] Cancel pending approval and clear secrets on expiry, dismissal, pause, screen lock or shutdown. Keep the discovery flag consistent.
- [ ] **07.2 Implement both proof branches.**
  - [x] Restrict enrollment to the pairing ALPN and stream 0. Bind the proof to the actual certificate identities. Do not expose any input or clipboard adapter to this handler.
  - [ ] Generate the prescribed QR URI. Test a valid scan, wrong pin, wrong window, expiry and reuse. Verify with the peer that no secret is sent to a mismatched endpoint. *(Desktop URI, QR rendering and loopback peer checks passed; physical Android scan still needed.)*
  - [ ] Support manual-address and discovered-device PIN pairing with the qualified provider. Exercise success, incorrect PIN and failed confirmation using the [pairing sequence](../protocols/pairing.md#proof-and-approval). *(Desktop `td_pin` + loopback peer checks passed; physical Android peer still needed.)*
- [x] **07.3 Complete desktop approval.**
  - [x] Enforce 30 seconds for proof and 60 seconds for approval, bounded by window expiry. Show the pending phone label and fingerprint only after proof.
  - [x] Require an explicit local decision for both branches. On approval, save the peer and grants before sending Paired. Consume the window and close enrollment gracefully.
  - [x] Test denial, persistence failure, conflicting attempts and lost completion. Verify explicit re-pairing cannot silently increase grants. *(Tested over loopback QUIC; physical phone re-pairing confirmation remains part of Exit 07.)*
- [ ] **Exit 07.** Attach AC-03 and AC-04 evidence for both methods with a physical phone. Show that a saved phone remains paired but cannot send input on its enrollment connection.

## Phase 08. Admit, monitor and revoke a single controller

[Phase 08 session report](phase-08-sessions.md) · x64 Debug passed 13/13 native, 44/44 transport and 6/6 protocol tests. All 15 session cases passed three consecutive runs with simulated effects. The unsigned MSIX built successfully. Physical Android interoperability, the live-LAN WinUI walkthrough and x86/ARM64 remain open.

- [x] **08.1 Establish the session.**
  - [x] Require a new mutually authenticated control connection and stored peer pin. Reject incompatible ALPN, missing DATAGRAM support and stale identity without falling back to pairing.
  - [x] Validate Hello and reserve the single controller slot atomically. Enforce the five-second admission deadline, return Ready with a fresh session ID and free the slot on failure.
  - [x] Intersect features and policy. Test full support 127, initial grants 31, minimum peer 3, each denied bit and a controller with no effective grants.
- [x] **08.2 Enforce authorization and monitor liveness.**
  - [x] Check admission, session generation and current grants at dispatch. Keep control messages separate from input and clipboard work.
  - [x] Report the admitted peer, effective permissions and matched Ping/Pong RTT. Leave latency unavailable until measured.
  - [x] Use the fake clock to verify Ping at two seconds of silence, suspension at four and closure at eight. Keep the transport idle timeout above the application deadline.
- [ ] **08.3 Make local termination authoritative.** *(Desktop regressions passed. Physical reconnect checks remain open.)*
  - [x] Invalidate the session before accepting further work on pause, lock, disconnect, revocation or grant change. Clear queues, release owned inputs and apply the [close codes](../protocols/session-management.md#errors-and-closure) without waiting for the peer.
  - [x] Route cleanup through one repeatable path. Test overlapping lock, network loss and exit notifications, including a stale callback after a new session starts.
  - [ ] Confirm reconnect uses new state after an address change. Verify explicit disconnect stops retries and a revoked phone cannot regain access. *(Loopback verified fresh session IDs and local disconnection. Android retry behavior still needs a physical peer.)*
- [ ] **Exit 08.** Attach AC-05, AC-07, AC-08 and AC-10 results with simulated effects. Race two phones and demonstrate exactly one Ready, one busy response and no disruption to the admitted controller. *(Loopback/unit tests and x64 Debug package build passed; physical Android interoperability, live-LAN WinUI theme walkthrough and x86/ARM64 remain open.)*

## Phase 09. Prove input ordering and recovery without desktop effects

[Phase 09 report](phase-09-input.md) · x64 Debug passed `Native` 23/23, `Transport` 58/58 and `Protocol` 6/6. Built the unsigned Debug MSIX. All 39 native input, QUIC input and session tests passed three repeated runs. Release coverage is limited to x64 `Native` 23/23. x86 and ARM64 remain open. Only the recording adapter was exercised.

- [x] **09.1 Build the serialized dispatcher.**
  - [x] Start each session with epoch 1, sequence 0 and zero totals. Preserve signed pointer fractions and scroll remainders across epochs.
  - [x] Accept strictly newer motion only in the active epoch. Coalesce pending motion and discard duplicate, stale and future datagrams. Run input on a dedicated worker. Close with code 9 on a 65th pending reliable command or at 100 ms of queue age.
  - [x] Validate the entire ordered operation, including permissions and final motion, before any effect. Reconcile remaining displacement once and advance the epoch.
  - [x] Exercise no-motion transitions, denied pointer grants, counter boundaries, unequal totals at an equal sequence, and reordered button or modifier events.
- [x] **09.2 Prove held-input safety.**
  - [x] Track keys and buttons owned by the current session. Reject duplicate downs, unmatched ups and inconsistent Held snapshots.
  - [x] Start the one-second watchdog on the first down. Verify matching snapshots every 250 ms renew it and the last release cancels it. Keep the deadline independent of UI, motion and Ping traffic.
  - [x] Simulate cancellation, loss, overload and partial injection failure. Check the recorded release list excludes local inputs and cleanup runs exactly once.
- [x] **Exit 09.** Attach deterministic traces for AC-06, AC-11 and AC-13. In the [loss example](../protocols/input-commands.md#packet-loss-example), verify +22 pixels total, the final +6 before the button event and no motion from a late duplicate. Reject invalid operations without partial effects.

## Phase 10. Enable Windows pointer, keyboard and media input

[Phase 10 report](phase-10-windows-input.md) · Passed 106/106 x64 Debug tests, 37/37 native Release tests and 174/174 repeated input and session runs. Exit remains open pending controlled interactive Windows checks and physical-phone evidence for AC-08 and AC-11 through AC-13.

- [ ] **10.1 Connect the native adapter.**
  - [x] Translate only validated operations into SendInput calls in the interactive session. Check insertion counts and account for partial success when cleaning up. *(Verified with fake OS backend; live desktop checks open.)*
  - [ ] Verify relative movement, both scroll axes, five mouse buttons, click, drag and release. Test fractional deltas, different display scaling and multiple monitors. *(Unit/QUIC verified; multi-monitor/DPI desktop check open.)*
  - [x] Apply optional smoothing without changing cumulative displacement. Flush pending authorized movement before a transition and discard it on teardown. *(Unit/QUIC verified with smoothing off and on.)*
- [ ] **10.2 Complete keyboard and media mappings.**
  - [ ] Map the accepted HID usages, extended keys and modifiers. Verify held-key repeat behavior, unsupported mappings and physical keyboard coexistence. *(Table, repeat & conflict refusal tested with fake OS; live multi-layout and physical keyboard coexistence check open.)*
  - [x] Handle literal UTF-8 text separately from key transitions. Test multilingual text, supplementary characters, invalid input and the 4,096-byte limit. *(Unit verified including short surrogate counts; live app target check open.)*
  - [x] Exercise all six named shortcuts and seven media actions. Check every capability independently with its grant disabled. *(Unit/QUIC verified; live desktop check open.)*
- [ ] **10.3 Recheck safety on a real desktop.**
  - [ ] Test a locked session, an OS-blocked target, failed injection, network loss during drag and application exit while Ctrl is held. Respect OS restrictions and never elevate to retry.
  - [ ] Repeat pause, grant change, forget and watchdog tests while the main window is hidden or rendering slowly.
- [ ] **Exit 10.** Attach end-to-end AC-08 and AC-11 through AC-13 results from a physical phone and Windows desktop. Verify that no remote button or modifier remains held after termination.

## Phase 11. Implement independent clipboard transfers

[Phase 11 report](phase-11-clipboard.md) · The desktop advertises all seven features (127). Both clipboard grants default to off. All 119 Debug tests, 41 native Release tests and 141 repeated test executions passed on x64.

- [ ] **11.1 Isolate clipboard work.**
  - [x] Use a dedicated worker on stream 4 with one outstanding request, IDs starting at 1 and a session-generation check before access and response. *(Verified with synthetic data.)*
  - [ ] Enforce separate read and write grants, both off initially. Require explicit user action. Keep clipboard content out of diagnostics.
  - [x] Convert between Windows Unicode text and UTF-8. Test an empty clear, multibyte boundaries, embedded NUL, the 1,048,576-byte limit, non-text content and clipboard contention. *(Verified with synthetic data.)*
- [ ] **11.2 Verify completion and cancellation.**
  - [x] Map success and failure to the specified Result statuses. Echo the request ID and include returned text only for a successful read. *(Verified with synthetic data.)*
  - [ ] Hold back a result during peer testing. Verify the ten-second timeout with liveness maintained, no automatic retry and no dependent paste after uncertainty. *(Loopback timeout passed. Android retry and paste behavior remain open.)*
  - [x] Revoke access during transfer and reconnect as another phone. Verify no stale payload crosses sessions and a large transfer does not block ordered input. *(Verified with synthetic data.)*
- [ ] **Exit 11.** Attach AC-14 results for both directions, mixed grant combinations, timeout and cancellation. Use synthetic clipboard data throughout.

## Phase 12. Finish the WinUI workflow and desktop recovery tests

[Phase 12 results](phase-12-winui.md#implementation-and-test-record) · The isolated Debug host passed 38 checks across two launches. Physical acceptance remains open. See the [recovery matrix](phase-12-winui.md#recovery-matrix) and [exit criteria](phase-12-winui.md#evidence-and-exit-decision).

- [x] **12.1** Remove simulation and placeholder content from ordinary builds. Preserve the isolated Debug smoke fixture.
- [ ] **12.2** Verify live Overview, Copy IP, Quick pairing, duplicate names, offline grant edits and Forget across restarts.
- [ ] **12.3** Check smoothing, sign-in, tray preferences and all four clipboard grant combinations. Distinguish shortcuts from direct transfers.
- [ ] **12.4** Keep local controls responsive during stalls. Test network and profile failures, suspend, lock, repeated launch, tray recreation and exit.
- [ ] **12.5** Verify keyboard navigation, Narrator, approval focus, themes, contrast and scaled layouts.
- [ ] **12.6** Verify the ordinary package and the isolated smoke fixture separately.
  - [x] Run automated regressions and inspect the ordinary MSIX. The [test record](phase-12-winui.md#implementation-and-test-record) includes hashes and results.
  - [ ] Inspect the installed ordinary receiver and its accessibility tree on a controlled desktop. Only the isolated fixture ran interactively.
- [ ] **12.7** Collect physical-device evidence and inspect diagnostics and crash-report settings for sensitive content.
- [ ] **Exit 12.** Attach the AC-02, AC-08, AC-09 and AC-10 walkthrough with redacted screenshots and restart evidence. Verify that a disconnected phone cannot prevent a local stop or exit.

## Phase 13. Qualify the packaged release candidate

- [ ] **13.1 Produce traceable MSIX builds.**
  - [ ] Build Release packages for x86, x64 and ARM64 from pinned inputs. Record package identity, version, signing provenance, dependency licenses, shared protocol revision and checksums.
  - [ ] Review manifest capabilities, startup registration, runtime prerequisites and private-network firewall behavior. Confirm there are no legacy listeners, sample credentials or debug controls.
  - [ ] Verify clean installation, upgrade with paired devices and settings, repair behavior and uninstall. Check that removal leaves no running receiver, advertisement or active startup entry.
- [ ] **13.2 Execute the release matrix.**
  - [ ] Record supported Windows builds and architectures, including the minimum applicable target, and Android peer builds at the minimum and target API levels. Identify physical hardware and unverified combinations.
  - [ ] Run [AC-01 through AC-15](../specifications/acceptance-criteria.md#functional-acceptance) on the integrated candidate. Include offline LAN operation, two competing controllers, blocked multicast, packet loss and forced teardown.
  - [ ] Repeat connect, input, lock, disconnect and reconnect cycles. Track worker, handle, socket and memory counts for leaks. Verify bounded queues and no input replay.
- [ ] **13.3 Measure performance separately from functional conformance.**
  - [ ] Follow the [measurement procedure](../specifications/acceptance-criteria.md#performance-measurement) at 120 Hz with smoothing off. Collect at least 100 matched idle RTT samples and 1,000 injected movement samples per run.
  - [ ] Run ordinary motion and motion during clipboard transfer separately. Record median RTT against 10 ms, p95 desktop processing against 1 ms and p95 touch-to-injection against 20 ms.
  - [ ] Report calibration uncertainty, coalesced samples and drops. Mark threshold-spanning uncertainty inconclusive. Investigate missed objectives without changing the wire contract.
- [ ] **Exit 13.** Attach package hashes, environment matrix, acceptance results, performance report and outstanding issues. Identify blocked tests explicitly. Claim support only for passing configurations and record any scope revision required by the frozen baseline.

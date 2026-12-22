# TouchDroid 1.0 acceptance criteria

[Specification index](README.md) · **TD-ACCEPT 1.0** · Frozen test definitions

**Execution status — Unverified.** This document defines the evidence required for a release. It contains no test results.

Each case SHALL record application versions, OS builds, architecture, devices, relevant network conditions, observed behavior and pass or fail. Retain redacted diagnostics only. A functional case passes when every listed observation holds. A skipped or blocked case remains unverified. Run the functional cases on each release configuration and include one physical Android device and one physical Windows host in the end-to-end qualification.

## Functional acceptance

Requirement IDs refer to the [product](product-specification.md) and [protocol](protocol-specification.md) specifications.

| Test | Requirements | Procedure and pass criteria |
| --- | --- | --- |
| AC-01 | PR-01, PR-02, PR-05, PR-06, PR-07 | Install both applications on the target matrix. Disconnect internet access while keeping the LAN available. Pair and control the interactive desktop without an account. Confirm package removal and absence of legacy listeners or excluded remote services. |
| AC-02 | WIN-01, WIN-02, WIN-09, AND-01, NET-01, NET-02, NET-06 | Check private IPv4 and IPv6 discovery, accurate names, endpoint, firewall, RTT and Copy IP in both themes. Block multicast while preserving unicast. Manual address and QR still work. Deny Android permissions separately, remove the eligible network and simulate a bind failure. Verify distinct states and no false Connected indication. |
| AC-03 | WIN-04, AUTH-01, AUTH-02, AUTH-03, AUTH-04, AUTH-06, TIME-01 | Verify enrollment starts closed. Scan a valid QR and approve locally. Repeat with an expired QR, wrong desktop pin, wrong window and local rejection. Only the approved attempt enrolls. A wrong pin or window discloses no QR secret. No pairing connection accepts input. |
| AC-04 | AUTH-03, AUTH-05, AUTH-06, TIME-01 | Complete PIN enrollment using a leading zero. Test wrong PIN, abandoned proof, proof timeout, approval timeout, simultaneous attempts and a consumed window. On five counted failures both credentials cease working. Reopening is blocked for 60 seconds. |
| AC-05 | WIN-05, POL-03, AUTH-01, AUTH-02, NET-03, NET-04, NET-05, WIRE-05 | Reconnect after an IP change and certificate renewal under the original key. Replace the key, omit the peer certificate, offer the wrong major version or remove DATAGRAM support in separate runs. Each invalid connection fails without fallback. Verify both pins, a fresh handshake, protected key storage and redacted logs. |
| AC-06 | WIRE-01, WIRE-02, WIRE-03, WIRE-04, SES-05 | Run the binary checks below on both endpoints. Check each registry entry against the assigned direction, channel, field types and allowed state. Confirm invalid reliable frames close without dispatch and invalid datagrams produce no input. |
| AC-07 | PR-03, PR-04, AND-02, POL-01, POL-02, SES-01, SES-02, SES-03 | Race two paired phones. Exactly one receives Ready and the other receives busy. Reject pre-admission commands. Check full masks 127 and 31, a pointer-and-buttons peer with mask 3, each disabled grant and invalid grants. Switch desktops and verify no overlapping control. |
| AC-08 | WIN-03, WIN-05, WIN-08, SES-04, SES-05, SES-06 | Pause, lock, disconnect, change a grant and revoke trust in separate sessions with input held. Release session inputs, drop queues and verify the required close reason or native failure. A revoked phone cannot reconnect. Resume requires fresh admission. No input reaches a locked desktop. |
| AC-09 | WIN-02, WIN-03, WIN-07, CFG-01 | Inspect a fresh profile, change all settings and restart. Verify opt-in launch, tray close versus exit and paused state. Exit withdraws discovery. Local controls continue to work when the phone is unreachable. |
| AC-10 | AND-02, SES-03, SES-06, TIME-01 | With no held input, withhold inbound application traffic. Verify the 2, 4 and 8 second thresholds and reconnect schedule. On recovery verify a new session ID, fresh counters and no replay. Verify explicit disconnect cancels retries. |
| AC-11 | WIN-06, AND-03, AND-07, CFG-01, CMD-01, CMD-02, CMD-03 | Exercise one-finger motion, two-axis scroll, tap, clicks and drag. Vary speed and scrolling direction. Run the [packet loss example](../protocols/input-commands.md#packet-loss-example) with smoothing on and off. Before acceleration the total is +22 pixels. The remaining +6 precedes the button action. Late duplicates cannot move the pointer. |
| AC-12 | AND-04, AND-05, AND-07, CMD-04 | Verify modifier transitions, literal Unicode entry, each named shortcut, media action and button. Confirm text does not activate shortcuts. Check duplicate downs, unmatched ups, unsupported HID values and invalid UTF-8. Rejected messages cause no partial action. |
| AC-13 | WIN-08, AND-08, CMD-05, TIME-01 | Hold Ctrl and left button. Observe 250 ms snapshots, then suppress them while motion and heartbeats continue. At the 1-second deadline both remote inputs release. Repeat with cancellation, backgrounding, mismatched snapshot, injection failure and overload. Unrelated local input remains unaffected. |
| AC-14 | AND-06, POL-01, POL-02, POL-03, CMD-06, TIME-01 | Exercise each clipboard grant separately. Verify explicit read, write, empty clear, NUL rejection, maximum length and oversize handling. Withhold Result while maintaining session liveness. Close at 10 seconds without automatic retry or dependent paste. Revoke during transfer and verify no further disclosure. |
| AC-15 | PERF-01, WIN-06 | Execute the measurement procedure below during ordinary motion and again while transferring permitted clipboard text. Record both runs separately. |

## Binary checks

1. Decode the [Ping](../protocols/session-management.md#ping-fixture) and [Motion](../protocols/input-commands.md#motion-fixture) fixtures. Compare decoded fields, including explicitly present zeros. Accept equivalent field orderings.
2. Encode one legal instance of each message on its sending endpoint and decode it on the other. Compare every field. Exercise both directions for Ping, Pong and Stop.
3. Split the stream length prefix at each byte boundary, split a body and concatenate two complete frames. Each valid message SHALL be delivered exactly once.
4. Test zero, maximum and maximum-plus-one lengths on each applicable channel. Distinguish envelope limits from field limits. Try missing fields, duplicate known fields, an unknown optional field, wrong wire types, unknown kinds and wrong streams. Follow [validation and closure rules](protocol-specification.md#serialization-and-channels).
5. Reorder motion before and after reliable input, drop the final datagram and inject stale epochs. Confirm that each reliable checkpoint reconciles the intended displacement once.

## Performance measurement

Run with smoothing off at the nominal 120 Hz setting on a private Wi-Fi LAN without injected delay or loss. Record Wi-Fi band, device models, OS and app builds, sample count and clock alignment uncertainty. Collect at least 100 matched Ping/Pong samples during idle periods and 1,000 injected movement samples per motion run. Do not include a coalesced sample as a separately injected event. Report the number of coalesced and dropped events.

| Metric | Measurement boundary | Objective |
| --- | --- | --- |
| Network RTT | Local monotonic elapsed time from sending Ping to matching Pong | Median below 10 ms |
| Receiver processing | Complete message available to the desktop through completion of the input injection call | 95th percentile below 1 ms |
| Touch to injection | Android capture of the latest represented touch sample through desktop injection completion | 95th percentile below 20 ms |

Use nearest-rank percentiles. For cross-device timing, align clocks with a calibrated measurement setup or use external instrumentation. A result whose uncertainty spans a threshold is inconclusive. Report objectives separately from functional and wire compatibility results. These measurements exclude display refresh time.

# Phase 08. Admit, monitor and revoke one Windows controller

**Implemented on x64 Debug · Physical Android, live-LAN WinUI walkthrough and x86/ARM64 open**

[Desktop checklist](desktop-implementation-plan.md#phase-08-admit-monitor-and-revoke-a-single-controller) · [Session contract](../protocols/session-management.md) · [Features and grants](../protocols/security.md#features-and-grants) · [Acceptance criteria](../specifications/acceptance-criteria.md)

## Goal and boundary

After enrollment, a trusted phone opens a **new** `tdp/1` connection. Windows admits one controller, reports its status and can terminate it immediately, even when the phone stops responding. The decisive test is a race between two paired peers. One receives Ready, the other receives busy, and the winner continues answering heartbeats.

Use the real Windows listener, profile and codec with simulated effects. Keep `tdp-pair/1` limited to enrollment. Leave command ordering and the held-input watchdog to Phase 09, Windows input to Phase 10 and clipboard transfers to Phase 11. Android changes, retry scheduling and release qualification are outside this desktop phase.

### Session policy

- **Zero effective grants.** Admit a compatible, trusted phone with `Ready.grants = 0`. Show “No permissions” and allow session control only. The owner can disable every grant. Mandatory pointer and button **support** is checked independently of permission. This phone still occupies the slot.
- **Capabilities during development.** Exercise the full feature matrix with an explicit test adapter. Derive live feature bits only from available handlers. Until the mandatory pointer and button handlers exist, keep successful simulated admission in a development configuration and fail incompatible live sessions with code 1. Never advertise simulated control as usable Windows input.
- **Recovery before timeout.** A valid inbound application message before eight seconds restores the same session from Unresponsive. Discard work withheld during suspension. At the deadline, termination wins and recovery requires fresh admission.

## 08.1 Establish the session

1. **Give the listener one owner for admission.** Add a clock-driven session controller in [native/receiver](../../native/receiver). The [listener worker](../../native/windows/src/network.cpp) serializes reservations across IPv4 and IPv6, including two connections from the same identity. Keep per-connection parsing, timers and transmit buffers separate. Use a fresh local generation for each reservation, distinct from the network generation and the wire session ID. Only the current owner can release its slot.
2. **Separate the two protocols.** In [quic.cpp](../../native/windows/src/quic.cpp), replace the post-handshake control rejection with a dedicated control path. Preserve the enrollment path and its graceful close. Require a fresh handshake, the enrolled certificate pin, exactly one ALPN and the [required DATAGRAM capability](../specifications/protocol-specification.md#protocol-selection). Keep resumption and 0-RTT disabled. Verify the desktop receive limit is at least 260 bytes. Preserve native TLS and QUIC failures without enrollment fallback.
3. **Validate Hello.** Start one five-second Hello-to-Ready budget at mutual authentication, separate from the handshake timeout. Use the existing [stream reader and stage rules](../../native/protocol/include/touchdroid/codec.hpp) for fragmented and coalesced stream 0 frames. Accept one Android Hello with minor 0, a valid name and both mandatory feature bits. Recheck the pinned record, current policy, lock, pause and listener generation before reserving. A slow peer waiting for Hello owns no slot.
4. **Reserve and send Ready.** Compute `features = Hello.features & implemented & 127` and `grants = features & storedGrants`. Ignore unknown feature bits. Encode minor 0, desktop name, a fresh random 16-byte session ID and both masks. Reject competing admissions with code 3. Recheck eligibility before committing the complete Ready frame to the transport. Publish Connected only after that succeeds. Roll back on timeout, cancellation, encoding or send failure. Never dispatch early commands or save them for later.
5. **Keep stream 0 usable.** Account for the four-byte prefix in addition to the 4,096-byte envelope. Replenish receive credit as data is consumed, retain outstanding writes until acknowledged and bound queued output. Keep the stream open across heartbeats. Only grant additional stream credit after Ready for supported channels. Test repeated control traffic beyond the initial flow-control window.

## 08.2 Enforce permissions and monitor liveness

Check the connection owner, generation, active state and current grant at the final dispatch boundary. Use recording adapters for allow/deny and cancellation tests. Keep network control independent of queued input, clipboard and UI work. Reject invalid reliable frames and unexpected stream endings. Drop malformed datagrams without effects or timer refresh and test repeated abuse against a documented, bounded threshold.

Measure silence with the [monotonic clock](../../native/receiver/include/touchdroid/ports.hpp), starting at Ready. Only valid inbound application traffic resets silence. Transport ACKs, outbound traffic, partial frames and UI refreshes cannot keep a session alive.

| Silence | Expected behavior |
| --- | --- |
| 2 seconds | Send Ping with a fresh nonce. Echo peer Ping promptly with the same nonce in Pong. |
| 4 seconds | Send Ping, mark Unresponsive and suspend new input. Retain the slot. |
| 6 seconds | Repeat Ping while suspended. |
| 8 seconds | End the session with code 7. Release state before considering another admission. |

Keep the existing 12-second QUIC idle limit above the application deadline. Measure RTT in milliseconds only from a matching outstanding nonce in this generation. Bound outstanding samples, ignore duplicate or stale replies for RTT and clear measurements on teardown. Keep independent deadlines for later held-input and clipboard work.

**Windows presentation.** Expose one immutable session snapshot alongside [Listener](../../native/windows/include/touchdroid/network.hpp) status. Use it in [DesktopNetwork.cpp](../../TouchDroid/TouchDroid/DesktopNetwork.cpp) and [MainWindow.xaml.cpp](../../TouchDroid/TouchDroid/MainWindow.xaml.cpp) for the admitted phone's name, address, effective grants, status and measured RTT. Show latency unavailable until measured. Match paired rows by pin. Keep preview values confined to simulation. Drive DNS-SD busy from slot ownership on the worker, independent of UI refresh and pairing availability. Publish no peer details.

## 08.3 Make local termination authoritative

1. Invalidate the affected generation synchronously before further dispatch, profile I/O or listener destruction. Serialize invalidation with the final authorization check. Cancel queued work, release simulated session-owned inputs exactly once, cancel clipboard jobs and clear counters, timers and RTT. Reject stale callbacks, including delayed UI updates and old connection shutdowns.
2. Send best-effort Stop on session stream 0 and use the same application code for QUIC closure when possible. Never wait for acknowledgment. Preserve native failures. Clear slot ownership and refresh UI and discovery even when sending fails. Keep pairing free of Stop.
3. Coordinate [profile edits and Forget](../../TouchDroid/TouchDroid/DesktopProfile.cpp) with pairing approvals and session reads. Serialize writes and publish a consistent trust snapshot. Block the affected pin during mutation. On failure, keep access blocked and show the local storage error without claiming the change persisted. Editing an unrelated peer should leave the controller intact. Apply the same invalidation rule to re-pairing that changes active grants.
4. On network replacement, suspend, exit or switching to simulation, tear down live state before replacing the listener. Require a fresh handshake and Hello after resume or address change. Never replay queued work. Distinguish explicit disconnect, which retains pairing, from Forget, which removes it even while offline.

| Event | Expected application close code when available |
| --- | --- |
| Normal end or explicit disconnect | 0 |
| Unsupported version or missing required capability | 1 |
| Authentication failure after transport verification | 2 |
| Slot occupied | 3 |
| Pause or lock | 4 |
| Grant change or forbidden operation | 5 |
| Invalid reliable frame, channel or state | 6 |
| Admission or silence timeout | 7 |
| Revoked trust | 8 |
| Receiver failure or overload | 9 |

Code 10 remains exclusive to pairing cooldown. Follow the [closure rules](../protocols/session-management.md#errors-and-closure) when a native transport error prevents an application close.

## Verification and exit evidence

Run these checks during implementation. Record each as passed, failed or unverified.

| Coverage | Planned proof |
| --- | --- |
| AC-05 · Identity and transport | Use real QUIC loopback peers on IPv4 and IPv6. Renew under the same key, change address, then try a replacement key, missing certificate, wrong pin, incompatible ALPN and missing DATAGRAM separately. Confirm fresh authentication and no fallback. |
| AC-07 · Admission | Race two trusted peers across both address families. Verify exactly one Ready and one busy, including duplicate connections from one pin. Retry after a failed Ready. Test masks 127/31, 3/3, missing mandatory bits, unknown bits, each grant disabled, zero grants and invalid Ready grants at the test peer. |
| AC-07 · Framing | Split and combine frames, send duplicate Hello, early commands, wrong-direction messages, invalid lengths, FIN and reset. Verify no premature effects. Confirm enrollment never becomes control on the same connection. |
| AC-08 · Local controls | Seed owned and unrelated held inputs plus queued fake jobs. Exercise pause, lock, disconnect, grant edit, Forget, offline revocation, failed persistence, network loss and exit. Check close reasons, one cleanup, zero stale effects and fresh admission. Race lock with exit and an old callback with a new owner. |
| AC-10 · Time and recovery | Use fake time immediately before, at and after 2/4/6/8 seconds and the five-second admission deadline. Test late, duplicate and mismatched Pong, recovery before expiry, delayed worker wakeup and a silent peer. Reconnect with a new ID and empty queues. |
| WinUI and discovery | Observe both themes, paired rows, address, effective grants, measured RTT, Unresponsive, busy/ready publication and tray controls with a stalled peer. Ensure simulation never presents a live connection. |

**Regression runs.** Extend the native tests and the [QUIC probe](../../tests/quic/CMakeLists.txt). Retain the [handshake-only listener checks](../../tests/quic/listener_tests.hpp) for their original fixture and add session-enabled peers. Run the x64 Debug Native, Transport, Protocol and Package jobs in [build-desktop.ps1](../../tools/build-desktop.ps1). Recheck Phase 07 QR and PIN flows and launch the packaged development build with simulated effects.

## Implementation and test results

**Environment:** Windows `10.0.19045.0` · x64 Debug · base commit `06af862` (uncommitted working tree) · loopback IPv4/IPv6 QUIC peers and fake monotonic clock · simulated input/clipboard hooks (live Windows `implemented_features` remains `0` until Phases 09–11).

| Job | Result | Evidence |
| --- | --- | --- |
| `Native` (x64 Debug) | Passed 13/13 | Includes the permission matrix, single-owner arbitration, late heartbeat rejection, abuse limits and failed profile persistence. |
| `Transport` (x64 Debug) | Passed 44/44 | QUIC 8/8, listener 9/9, pairing 12/12 and session management 15/15. |
| `Protocol` (x64 Debug) | Passed 6/6 | Includes registry, framing and wire value checks. |
| `Package` (x64 Debug) | Passed | The unsigned MSIX contains all seven notices. Its embedded executable matched the rebuilt executable by SHA-256. |

### Regression verification on 24 December 2026

The unsigned x64 Debug MSIX was 4,163,522 bytes with SHA-256 `b68f10a9594cd09f500234b979426dc81ec8008fa4a79fd42d59bd459fb2babf`. This verifies package contents only. A live packaged control session remains unverified.

The [permanent loopback tests](../../tests/quic/session_tests.hpp) run in the [Transport job](../../tests/quic/CMakeLists.txt). All 15 session cases passed three consecutive times on x64 Debug. The listener cases share a CTest resource lock for UDP 5480.

| Cases | Observed result |
| --- | --- |
| `session.expiry-cleanup` | At eight seconds of silence the controller closed with code 7. The simulated release and clipboard cancellation callbacks each ran once, including through destruction. |
| `session.just-before`, `session.deadline` | A Ping at 7,999 ms recovered the original generation and received a matching Pong. At 8,000 ms timeout won before packet dispatch. The native test also checks that a late matched Pong cannot refresh liveness. |
| `session.zero-credit`, `session.partial-credit` | While Ready was blocked or only its prefix had arrived, the slot stayed reserved with no Connected notification or extra stream credit. Zero credit timed out at five seconds and a new connection succeeded. Restoring credit at 4,999 ms completed Ready and published Connected once. |
| `session.worker`, `session.pause-reset` | Two trusted clients completed TLS on IPv4 and IPv6 before racing Hello. One got Ready, the other got busy (3), and the winner answered a Ping. The mock DNS-SD publisher changed from ready to busy and back on disconnect (0). The pause/lock shutdown path withdrew discovery and closed with code 4. Both paths ran each cleanup callback once. |
| `session.reset`, `session.direction` | Stream 0 reset and an Android-to-desktop Ready each closed with code 6 and ran each cleanup callback once. |

The shutdown tests use the same listener API as WinUI. Actual Windows lock events and physical Android sessions still require field verification. The test client retains partially decoded frames and removes consumed bytes even when the frame is incomplete.

To repeat the session checks after the Transport build, run this from the desktop repository.

```powershell
ctest --test-dir artifacts/listener-x64 -C Debug -R '^session\.' --repeat until-fail:3 --no-tests=error --output-on-failure
```

### Implemented modules

- **Portable session controller:** [session.hpp](../../native/receiver/include/touchdroid/session.hpp) and [session.cpp](../../native/receiver/src/session.cpp) (wired into `td_receiver` and `td_listener`). Two-phase reserve/commit/rollback admission, mandatory pointer+button check (code 1), zero effective grants admitted, monotonic 2/4/6/8s liveness timers, bounded RTT sample window (8 nonces), bounded malformed datagram threshold (64), single-owner generation teardown.
- **Thread-safe profile coordination:** [profile.hpp](../../native/windows/include/touchdroid/profile.hpp) and [profile.cpp](../../native/windows/src/profile.cpp) serialize reads/writes/approvals with a recursive mutex, expose `peers_snapshot()`, `set_pin_blocked()`/`is_pin_blocked()`, and `storage_healthy()`, and keep a pin blocked when persistence fails.
- **QUIC control sessions & Listener:** [network.hpp](../../native/windows/include/touchdroid/network.hpp), [listener_internal.hpp](../../native/windows/src/listener_internal.hpp), [quic.cpp](../../native/windows/src/quic.cpp) and [network.cpp](../../native/windows/src/network.cpp) add the separate `tdp/1` control path, 5s Hello-to-Ready deadline, stream 0 credit replenishment, post-Ready stream 2/4 credit extension, best-effort `Stop` + matching QUIC close code, autonomous worker-driven DNS-SD `busy`, and peer-scoped invalidation.
- **WinUI integration:** [MainWindow.xaml.h](../../TouchDroid/TouchDroid/MainWindow.xaml.h), [DesktopNetwork.cpp](../../TouchDroid/TouchDroid/DesktopNetwork.cpp), [DesktopProfile.cpp](../../TouchDroid/TouchDroid/DesktopProfile.cpp) and [MainWindow.xaml.cpp](../../TouchDroid/TouchDroid/MainWindow.xaml.cpp) bind the immutable `SessionView` (name, address, effective grants or "No permissions", status, RTT or "Latency unavailable"), match paired rows by pin, block only the affected pin during edits/Forget, and restrict simulation controls to simulation mode.

**Still open (not claimed complete)**

- Physical Android `tdp/1` interoperability, switching desktops, retry scheduling/cancellation and WinUI visual walkthrough across both themes with a live private-LAN peer.
- x86 and ARM64 builds/tests (including Release configurations).
- Live-LAN packaged launch with a real private network profile (host currently has no private adapter).
- Verify on a physical phone that enrollment never becomes a control connection. The desktop tests use separate loopback peers and simulated effects.
- Phase 02/05/06/07 open items remain open as recorded in the [desktop checklist](desktop-implementation-plan.md).

**Exit 08.** Attach the race trace, timing results, cleanup assertions and redacted package observations to the [desktop checklist](desktop-implementation-plan.md#phase-08-admit-monitor-and-revoke-a-single-controller). Record revision, OS, architecture, peer type, configuration, network and expected versus observed outcomes. Exclude secrets, payloads and raw identifiers. Keep physical Android interoperability, switching desktops, retry timing and cancellation, outstanding earlier checks and untested architectures explicitly open until independently verified.

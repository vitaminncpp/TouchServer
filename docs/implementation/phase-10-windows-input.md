# Phase 10. Enable Windows pointer, keyboard and media input

**Automated implementation verified on x64 · Controlled desktop & physical phone checks open.**

[Desktop checklist](desktop-implementation-plan.md#phase-10-enable-windows-pointer-keyboard-and-media-input) · [Phase 09 evidence](phase-09-input.md) · [Input contract](../protocols/input-commands.md) · [Acceptance criteria](../specifications/acceptance-criteria.md)

## Goal and starting point

Allow one admitted phone to control the signed-in user's unlocked Windows desktop. Preserve Phase 09 ordering, permission checks and recovery when a Windows call fails or local control is withdrawn.

Phase 10 connects `WindowsInputSink` (`native/windows/src/windows_input.cpp`) through the explicit `Listener(profile, notify, SessionConfig)` constructor from `DesktopNetwork.cpp` with `implemented_features = 31` (`feature_input`: pointer, buttons, keyboard/text, shortcuts, media; clipboard bits 32 and 64 stay clear). The default 2-arg `Listener` constructor and empty `SessionConfig` retain `implemented_features = 0` and a null sink factory for simulation and automated tests.

This phase covers the five input capabilities. Keep direct clipboard transfer for Phase 11 and the broader WinUI walkthrough for Phase 12. Preserve the frozen wire format, existing pairing and Android code. Use a compatible physical Android build as a test peer.

## 10.1 Connect the native adapter

### A. Establish the Windows boundary and test it without desktop effects

- [x] Add a Windows implementation of [InputSink](../../native/receiver/include/touchdroid/input_dispatcher.hpp) under `native/windows`. Link it into the listener and packaged app. Isolate the OS call behind a replaceable function so tests can inspect generated records and return controlled insertion counts. Keep Windows types out of the portable receiver.
- [x] Keep the [input worker](../../native/receiver/src/input_worker.cpp) as the single owner of effects, timers and cleanup for its session. Create the sink for the reserved generation to check eligibility before Ready. Start its worker only on commit. Keep QUIC, WinUI and profile locks out of OS calls.
- [x] Add a preparation step before the [dispatcher](../../native/receiver/src/input_dispatcher.cpp) reconciles final motion. Resolve the entire command, including mapping support, text conversion and conflicts with held state. If validation fails, reject both the action and its attached movement. Keep grants and wire validation in the existing receiver.
- [x] Recheck generation, host eligibility, effective grants, hold deadline and queue age immediately before each new OS submission, including scheduled movement and repeats. Serialize cancellation with this decision. Let an already running call return, account for its result and suppress all remaining ordinary effects after cancellation.

### B. Handle partial insertion and cleanup

The current sink returns a Boolean and cleanup methods return no status. Keep detailed Windows results inside the adapter and surface a redacted local failure to the host. Windows reports the number of inserted events. A return value alone cannot establish that an integrity boundary caused a failure. [Microsoft SendInput reference](https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-sendinput)

- [x] Compare requested and inserted counts on every call. For ownership-changing transitions, prefer a single event per submission when necessary to establish exactly which down or up succeeded. Keep multi-event submissions bounded and test every possible short count. Never infer that a whole chord succeeded from a nonzero count.
- [x] Let the dispatcher own protocol-held keys and buttons. Track confirmed native downs, including temporary chord or media presses, in the adapter. Remove an entry only after a successful up. Use the same idempotent release path for dispatcher cleanup and temporary presses. Release ordinary keys before modifiers. Never synthesize a global reset.
- [x] On zero or partial insertion, stop the command, discard queued work, end control with code 9 and attempt only outstanding owned releases. Never replay text, motion or a command that may have partly succeeded. If a release also fails, report the unresolved state locally and keep the safety case open. Never elevate, switch desktops or retry against another target.
- [ ] Test concurrent physical input. Do not claim or release a key or button already held locally. Define a conservative refusal policy for ambiguous overlaps and verify it on Windows, including a physical press during a remote hold. An OS state snapshot alone does not prove ownership. *(Refusal policy implemented and tested with fake OS state; physical verification on Windows remains open.)*

### C. Map pointer motion and smoothing

| Input | Planned Windows behavior | Required check |
| --- | --- | --- |
| Pointer | Use relative movement. Consume whole nominal pixels from the dispatcher. | Right and down are positive. Preserve the dispatcher's signed 1/256-pixel remainder. Compare totals before OS acceleration. |
| Scroll | Send separate horizontal and vertical wheel events. Convert whole detents back to 120-unit wheel deltas using widened arithmetic. Split oversized deltas safely. | Positive means right and up. Test both signs, both axes together, fractional carry and extreme values. |
| Buttons 1–5 | Map left, right, middle, back and forward to paired down and up transitions. Use X buttons 1 and 2 for back and forward. | Check clicks, drag, release, held-state cleanup and distinct wheel and X-button records. |

Use the [Windows mouse event definitions](https://learn.microsoft.com/en-us/windows/win32/api/winuser/ns-winuser-mouseinput) for flags and field widths.

- [x] Connect the existing `CursorSmoothing` preference in [MainWindow](../../TouchDroid/TouchDroid/MainWindow.xaml.cpp). Keep first-run smoothing off. Publish changes to the worker without waiting for a UI repaint.
- [x] With smoothing enabled, keep a bounded residual displacement on the worker. Schedule small steps against a monotonic clock. Preserve the exact signed total and avoid a second movement queue. Flush authorized residuals before every ordered boundary, including Checkpoint and Held, and when switching smoothing off. Discard residuals on cancellation. Prevent old timer callbacks from crossing epochs or sessions.
- [ ] Verify the loss trace with both settings. After cumulative positions 5, 12 lost and 16, a button ending at 22 contributes the final +6 before the down. Confirm +22 total and zero movement from a late duplicate. Check mixed display scaling, negative monitor coordinates and monitor boundaries separately from protocol totals. *(Automated loss traces passed with smoothing off and on; multi-monitor/DPI desktop check remains open.)*

## 10.2 Complete keyboard and media mappings

Use reviewed local tables and the [Windows keyboard event definitions](https://learn.microsoft.com/en-us/windows/win32/api/winuser/ns-winuser-keybdinput). Accept only the [defined command values](../protocols/input-commands.md#reliable-operations).

| Capability | Proposed behavior and checks |
| --- | --- |
| Physical keys | Enumerate HID page 0x07 usages 0x04–0x73 and 0xE0–0xE7. Mark each supported mapping or explicit rejection. Verify scan codes, extended flags, left and right modifiers, navigation, keypad Enter, function keys, Pause and Print Screen on multiple layouts. Reject unsupported mappings before movement. |
| Repeat | Measure held-key behavior first. If needed, schedule repeats of eligible held keys on the worker using Windows delay and rate settings. Stop on up, expiry or cancellation. A repeat cannot create a second logical down or renew Held. |
| Literal text | Validate the entire 1–4,096-byte NUL-free UTF-8 payload. Convert to UTF-16 and emit Unicode down/up events, keeping surrogate pairs intact. Test multilingual text, combining marks, supplementary characters, malformed input, boundary sizes and held modifiers. Never use the clipboard or parse text as shortcuts. |
| Shortcuts 1–6 | Map copy, paste, cut, undo, redo and select all to Ctrl+C, Ctrl+V, Ctrl+X, Ctrl+Z, Ctrl+Y and Ctrl+A. Preserve an already session-owned Ctrl. Release only temporary presses in reverse order. Reject conflicting combinations before effects. |
| Media 1–7 | Map play/pause, next, previous, stop, volume up, volume down and mute toggle to one corresponding press and release each. Check that one activation produces one action. |

## 10.3 Integrate the host and prove recovery

- [x] Provide an explicit production configuration path through [DesktopNetwork](../../TouchDroid/TouchDroid/DesktopNetwork.cpp) and the public listener constructor. Supply the native factory only for the eligible live host. Keep the simulation path isolated. Fail closed if a configured sink cannot be created.
- [x] Advertise only completed handlers. The Phase 10 maximum mask is **31** for pointer (1), buttons (2), keyboard and text (4), shortcuts (8) and media (16). Keep clipboard bits 32 and 64 clear. Derive Ready features and grants through existing admission. Check each denied bit independently, including a saved mask of 31 with a Hello mask of 3. A disabled pointer grant still permits an authorized button with zero motion.
- [x] Connect lock, suspend, pause, disconnect, grant edit, forget, network change and exit to immediate cancellation. Refuse control while locked or when interactive-session eligibility is unknown. Clear pending movement, repeats and commands before fresh admission. Report failures locally even when the window is hidden. Keep typed content, key sequences and clipboard data out of diagnostics.
- [x] Preserve [close reasons](../protocols/session-management.md#errors-and-closure) for disconnect (0), pause or lock (4), forbidden operations or changed grants (5), malformed input (6), expired or inconsistent holds (7), revocation (8) and receiver failure or overload (9). Retain native transport failures. Cleanup must work without peer acknowledgment.

## Automated verification results (x64)

These results cover the working tree based on `4bccb14` on Windows x64. The tests use recording backends and loopback peers. The additional timing check queries Windows session state without injecting input.

| Job | Result | Evidence |
| --- | --- | --- |
| `Native` | 37/37 Debug and 37/37 Release | 14 Windows adapter tests, 10 portable input tests and 13 other native tests |
| `Protocol` | 6/6 Debug | Codec and interoperability suite |
| `Transport` | 63/63 Debug | 8 QUIC, 9 listener, 12 pairing, 18 session and 16 input tests |
| Repeated runs | 174/174 Debug | 24 native input tests × 3 (72/72) and 34 QUIC session and input tests × 3 (102/102) |
| `Package` (x64 Debug) | Passed | The unsigned MSIX contains seven notice entries. The packaged executable matches the fresh build output by SHA-256. |

### Review fixes and permanent regression tests

The [Windows adapter tests](../../tests/windows_input_tests.cpp) and [listener tests](../../tests/quic/session_tests.hpp) run in the standard Native and Transport jobs.

| Review finding | Permanent coverage | Observed behavior |
| --- | --- | --- |
| Cancellation during the last eligibility query | `native.win_input_final_gate` | Cancelling the worker inside the query prevents both button and Unicode submissions. |
| Local press during movement | `native.win_input_late_conflict` | The adapter rechecks key, button, modifier, shortcut and media state before insertion. A conflict during a shortcut releases only the temporary Ctrl. |
| Locked admission | `session.locked`, `session.lock-ready` | Both a pre-existing lock and a lock between reservation and the first Ready write close with code 4. No Ready or input is delivered. A best-effort Stop with reason 4 is permitted. |
| Lost warning on pause | `session.pause-health` | A failed release delayed by 50 ms appears in the final health snapshot before listener disposal. A second stop leaves the warning intact and sends no duplicate release. |
| Maximum-length text | `native.win_input_batch` | All 4,096 ASCII bytes produced 8,192 ordered records. Batches contain at most 128 UTF-16 units. Tests check cancellation, surrogate boundaries and every short count of a mixed sample. |
| Two HID usages for one native key | `native.win_input_alias` | Either order of usages 0x31 and 0x32 rejects the second down before attached motion and releases the first down once. |
| Keyboard layouts | `native.win_input_layouts`, `native.win_input_shortcuts` | Named shortcuts use virtual letters. Physical keys keep scan codes. Simulated QWERTY, QWERTZ and AZERTY mappings check for conflicts with held physical keys. |

The original independent probes were rerun three times. Each run rejected locked admission, retained the delayed cleanup warning and recorded no new effect after cancellation or a simulated local press. The recording adapter completed 4,096 ASCII characters in 32 calls and 33 eligibility checks with the production Windows session query. Elapsed times were 15.1, 9.2 and 11.7 ms. These numbers exclude real OS insertion cost. The 100 ms overload limit and one-second hold deadline remain in force. A cancellation can stop subsequent batches, while a batch already submitted may complete.

Windows can map a physical key to different virtual letters under different layouts. The adapter uses the foreground thread's layout to check raw key conflicts. [KEYBDINPUT](https://learn.microsoft.com/en-us/windows/win32/api/winuser/ns-winuser-keybdinput) and [MapVirtualKeyExW](https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-mapvirtualkeyexw)

### Implementation notes
- `WindowsInputSink` covers all 120 valid HID usages (`0x04–0x73`, `0xE0–0xE7`): 118 supported with Set 1 scan codes / extended flags (`VK_SNAPSHOT` extended for Print Screen, `VK_PAUSE` for Pause, scan `0x76` for F24), and 2 explicitly rejected (`0x66` Power, `0x67` Keypad `=`).
- Physical key and button transitions and scroll chunks of up to 32,760 delta units each use one `INPUT` event. Text batches keep each scalar together and account for unmatched downs in a short insertion without replaying completed characters.
- Conservative physical-input overlap policy refuses non-owned locally down buttons, keys (including keypad `alt_vk`), media keys, shortcut conflicts (`Shift`/`Alt`/`GUI` or non-owned `Ctrl`), and literal text while `Ctrl`/`Alt`/`GUI` is held.
- `CursorSmoothing` uses a single bounded integer residual (`±4096` px) on `InputWorker` with immediate excess emission, monotonic stepping, flush before every ordered boundary (including zero-delta `Checkpoint`/`Held`) and on disable, and discard on cancellation.
- Key repeat runs on `InputWorker` using Windows `SPI_GETKEYBOARDDELAY`/`SPI_GETKEYBOARDSPEED` (replaceable in tests), stops on up/expiry/cancellation/grant revoke, never creates a second logical down, and never renews `Held`.
- x86, ARM64, remaining Release suites, controlled interactive Windows tests, and physical Android phone tests remain open.

## Test sequence and exit evidence

1. **Automated tests with no desktop effects.** Extend the [native suite](../../tests/CMakeLists.txt) with mapping, ownership, count, smoothing and repeat tests using a fake Windows call. Extend the [QUIC suite](../../tests/quic/CMakeLists.txt) through the same configuration path with a recording backend. Include denied commands carrying movement, cancellation between submissions, cleanup failure, reconnect and a blocked consumer while Ping continues.
2. **Regression runs.** Run the desktop Native, Protocol and Transport jobs with execution required on x64 Debug, repeat the input and session groups three times, run Native on x64 Release and build the x64 Debug MSIX. Retain the Phase 09 limits of 64 pending reliable operations and a 100 ms age cutoff. Test 99/100/101 ms, the 65th operation and expiry at 1,000 ms. Record x86, ARM64 and remaining Release coverage separately.
3. **Controlled Windows checks.** Use an explicitly started interactive test with a disposable target, synthetic data and an accessible local stop. Keep real injection out of unattended builds. Verify the package in a normal user session, including an OS-blocked target. Record insertion results separately from target behavior.
4. **Physical phone and Windows desktop.** Exercise the following cases over a private LAN. Use controlled loss or a test peer to supplement cases that require malformed frames or exact timing. Identify which observations came from each setup.

| Exit case | Required evidence | Status |
| --- | --- | --- |
| AC-08 | Separate sessions for pause, lock, disconnect, grant edit and forget with input held. Confirm cleanup, queue discard, correct termination, no locked-desktop input, fresh admission and rejection of the revoked phone. Repeat while hidden or rendering slowly. | Open |
| AC-11 | One-finger motion, speed changes, tap, clicks, drag, both scroll axes and reversal. Attach the +22 loss trace with smoothing off and on, including the final +6 before the button. | Open |
| AC-12 | All buttons, modifiers, literal Unicode, six shortcuts and seven media actions. Show that malformed, unmapped and unauthorized operations produce zero partial effects. | Open |
| AC-13 | Hold Ctrl and left button with matching 250 ms snapshots. Suppress snapshots while motion and Ping continue. At one second verify both releases and preservation of local input. Repeat with backgrounding, cancellation, mismatch, network loss mid-drag, exit while Ctrl is held, injection failure and overload. | Open |

**Exit 10 remains open.** Record revision, package and phone builds, Windows and Android versions, architecture, devices, network, display settings, expected and observed results, and pass/fail or blocked status. Attach redacted evidence to this report. Require actual phone and desktop results and no stuck remote inputs before checking Exit 10. Leave missing hardware or untested configurations explicitly unverified.

# Phase 09. Prove input ordering and recovery without desktop effects

**Reverified on x64 with a recording adapter.** All 87 Debug tests and all 23 native Release tests passed. Windows input remains disabled until Phase 10.

[Desktop checklist](desktop-implementation-plan.md#phase-09-prove-input-ordering-and-recovery-without-desktop-effects) · [Input contract](../protocols/input-commands.md) · [Acceptance criteria](../specifications/acceptance-criteria.md)

## How input reaches the recording adapter

The [QUIC listener](../../native/windows/src/quic.cpp) assigns an [input worker](../../native/receiver/src/input_worker.cpp) to each committed session with a sink. The listener receives stream 2 frames and motion datagrams, timestamps reliable commands and publishes a batch after each socket pump. A dedicated consumer owns the [dispatcher](../../native/receiver/src/input_dispatcher.cpp) and sink calls. It leaves the queue unlocked while applying effects. The listener continues to service control traffic and check timers.

The worker retains only the newest sample in the open epoch. Each ordered command captures that epoch's pending sample for validation against its final totals. The dispatcher validates the command before applying the remaining displacement once and then the transition. It preserves signed fractions across epochs.

The worker uses the grants sent in Ready. It rechecks cancellation, host availability, effective stored permissions and time before effects. Terminating the session cancels queued work. The consumer releases owned inputs once on exit. An effect already running must return before cleanup can finish.

The local overload policy allows up to 64 pending reliable operations. A 65th operation or a queue age of 100 ms or more ends the session with code 9. The wire contract requires bounded queues and overload handling. The numeric limits are receiver policy. An expired one-second hold takes precedence over queue age and closes with code 7.

## Dispatcher behavior

The [portable dispatcher](../../native/receiver/include/touchdroid/input_dispatcher.hpp) starts at epoch 1, sequence 0 and zero totals. It rejects invalid epochs, regressing sequences and equal sequences with inconsistent totals. It checks grants, bounds, held state and transitions before reconciling motion. It uses 64-bit signed deltas for pointer and scroll totals.

The first down starts a one-second deadline. Only an exact Held snapshot renews it. The last release cancels it. If the sink reports a failure, the session closes with code 9. Failed releases stay tracked for cleanup, which releases only session-owned buttons and keys, with normal keys before modifiers.

The desktop host leaves `implemented_features` at zero and the sink factory unset. Only tests supply the recording sink.

## Verification results

Windows 10 build 19045, x64, working tree based on `06af862`. Tests used loopback QUIC, synthetic peers, a recording `InputSink`, controlled clocks and a real monotonic clock for the idle watchdog.

| Job | Result | Evidence |
| --- | --- | --- |
| `Native` | 23/23 Debug and 23/23 Release | Ten input tests and 13 existing native tests |
| `Protocol` | 6/6 Debug | Codec and interoperability suite |
| `Transport` | 58/58 Debug | 8 QUIC, 9 listener, 12 pairing, 15 session and 14 input tests |
| Repeated runs | 117/117 Debug | Each of the 10 native input, 15 session and 14 QUIC input tests passed three consecutive runs |
| `Package` (x64 Debug) | Passed | The unsigned MSIX contains seven notice entries. The packaged executable matches the build output by SHA-256. |

Run the following from the desktop project root with the Windows build tools available.

```powershell
foreach ($job in 'Native','Protocol','Transport') {
    ./tools/build-desktop.ps1 -Job $job -Platform x64 -Configuration Debug -RequireExecution
}
./tools/build-desktop.ps1 -Job Native -Platform x64 -Configuration Release -RequireExecution
./tools/build-desktop.ps1 -Job Package -Platform x64 -Configuration Debug
ctest --test-dir artifacts/x64-Debug/native -C Debug -R '^native\.input_' --repeat until-fail:3 --no-tests=error --output-on-failure
ctest --test-dir artifacts/listener-x64 -C Debug -R '^(input|session)\.' --repeat until-fail:3 --no-tests=error --output-on-failure
```

### Permanent regression coverage

The [native suite](../../tests/input_dispatcher_tests.cpp) and [QUIC suite](../../tests/quic/input_tests.hpp) run through the standard CTest targets.

| Review case | Regression test and observed result |
| --- | --- |
| Saved permissions exceed Ready | `input.negotiated` and `input.grant-denied` reject media, shortcuts, keys and text with code 5 and zero attached displacement. |
| Stall between frames | `input.stall` advances time by 1,100 ms after a down. The second frame produces no effect and cleanup releases one button with code 7. |
| Expired Held renewal | `native.input_deadlines` checks both direct dispatch and a snapshot queued at 999 ms and consumed at 1,000 ms. `input.exact` checks packet arrival at expiry. All close with code 7. |
| Pause during a batch | `input.paused` suppresses the second operation with code 4. `native.input_interruption` also interrupts a composite command between effects. `input.edit` checks a change to stored grants. |
| Aged reliable command | `native.input_deadlines` permits 99 ms and rejects 100 and 101 ms with code 9. |
| Slow consumer | `input.slow` advances the clock by 120 ms per action. Only the first of eight actions runs before code 9. |
| Independent processing | `input.control` receives Pong while the consumer is blocked. `input.coalescing` reduces four datagrams to one move and preserves the button boundary. `native.input_idle` releases a held button without a transport poll. |

`native.input_extremes` checks signed endpoints and displacement conservation over 256 epochs. `input.ipv6` repeats loss recovery on IPv6. `input.reset` verifies a stream reset releases the owned button once.

### Deterministic traces for AC-06, AC-11 and AC-13

- **Packet loss.** For cumulative X positions of 5, 12 (lost) and 16 pixels, followed by a button down ending at 22 pixels, the recorder saw +5, +11, +6 and then the down. A late duplicate for epoch 1 added zero displacement in epoch 2.
- **Fractions.** Two signed pointer deltas of +150 and −150 units per axis produced +1 and −1 pixels with +44 and −44 units left over. Reversing the accumulated deltas returned to zero. Scroll arithmetic preserved 1/120-detent units.
- **Invalid operations.** A final sequence behind the applied or pending sample, unequal totals at equal sequence, denied grants, duplicate downs and unmatched ups produced no partial command effects.
- **Held inputs.** Matching snapshots renewed Left Ctrl and button 1. Motion and Ping did not. The hold remained valid at 999 ms and expired at 1,000 ms with code 7. Cleanup released button 1 and key `0xE0` once each and left local key `0x04` untouched.

## Remaining open items

- Real Windows `SendInput` adapter, display scaling, multi-monitor behavior, smoothing, and physical-phone end-to-end testing belong to **Phase 10**.
- Clipboard transfers belong to **Phase 11**.
- x86 and ARM64 remain unverified for Phase 09. Release verification covers the x64 native suite only.

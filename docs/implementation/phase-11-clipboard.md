# Phase 11. Implement independent clipboard transfers

**Desktop implemented · x64 automated suites passed · Exit 11 remains open for controlled Windows and physical Android checks.**

[Desktop checklist](desktop-implementation-plan.md#phase-11-implement-independent-clipboard-transfers) · [Phase 10 report](phase-10-windows-input.md) · [Clipboard contract](../protocols/input-commands.md#clipboard) · [Protocol specification](../specifications/protocol-specification.md) · [Acceptance criteria](../specifications/acceptance-criteria.md)

## Goal and starting point

Add optional, user-initiated plain-text clipboard read and write over bidirectional QUIC stream 4 (`Read` kind 30, `Write` kind 31, `Result` kind 32) without blocking ordered input (stream 2), motion datagrams, or control heartbeats (stream 0). Keep the [frozen specifications](../specifications/README.md) and [baseline checksums](../specifications/baseline.sha256) unchanged.

The desktop implementation is in `bea03f9`, based on [Phase 10](phase-10-windows-input.md) at `f7fc970`.
- [DesktopNetwork.cpp](../../TouchDroid/TouchDroid/DesktopNetwork.cpp) advertises `feature_all` (127). New approvals default to 31, so read (32) and write (64) each require an explicit grant.
- [quic.cpp](../../native/windows/src/quic.cpp) maintains stream 4 request state, receive credit, deadlines and outbound storage. [ClipboardWorker](../../native/receiver/src/clipboard_worker.cpp) runs [WindowsClipboardBackend](../../native/windows/src/windows_clipboard.cpp) outside the network and input threads.
- [MainWindow.xaml.cpp](../../TouchDroid/TouchDroid/MainWindow.xaml.cpp) and [DesktopNetwork.cpp](../../TouchDroid/TouchDroid/DesktopNetwork.cpp) already expose approval checkboxes and summary text for bits `32` and `64`.
- The default two-argument `Listener` constructor retains `implemented_features = 0` for simulation and isolated tests.

The Phase 12 WinUI walkthrough and Android `ClipboardManager` behavior remain outside the desktop implementation.

## Design decisions after review

| Decision | Desktop behavior | Verification |
| --- | --- | --- |
| Denied well-formed requests | On an admitted stream 4, return `Result(request, status=1, text="")` if the requested direction lacks a grant or negotiated support. Keep the session open. | Verify zero OS calls and a subsequent valid request. A live grant edit, revocation, pause or lock still ends the session under [SES-04](../specifications/protocol-specification.md#admission-and-closure). |
| Empty `Write` | Call `EmptyClipboard()`. This clears **all current formats**, including images. | A subsequent authorized read returns `2` if the clipboard remains empty. |
| Windows history and cloud sync | Exclude remote text from both by default using the registered `ExcludeClipboardContentFromMonitorProcessing` format. [Windows clipboard formats](https://learn.microsoft.com/en-us/windows/win32/dataxchg/clipboard-formats#cloud-clipboard-and-clipboard-history-formats) | Publish the marker before text. If the marker fails, return `4` without publishing text. |
| Contention | Retry `OpenClipboard` every 10 ms for at most 250 ms, subject to cancellation and the request deadline. | Return `2` on contention exhaustion. Never retry a write after a mutation has begun. |
| Size limit | An oversized incoming `Write` closes with code `6`. Oversized Windows text on `Read` returns status `3`. | Exercise both paths at 1,048,576 and 1,048,577 UTF-8 bytes. |

The loopback tests exercise teardown with a blocked backend and verify byte-for-byte recovery under packet loss. The native transmit test checks the lifetime of unacknowledged data across successive requests.

## Architecture overview

```mermaid
flowchart LR
    subgraph Peer["Android / Loopback Peer"]
        S4["Stream 4 (bidi): Read(30) / Write(31) / Result(32)"]
        S0["Stream 0 (bidi): Ping / Pong / Stop"]
        S2["Stream 2 (uni) + DATAGRAM: Input"]
    end

    subgraph Quic["Listener / Quic::Engine (network thread)"]
        SR4["StreamReader(4) + PendingClipboard + seq ID check"]
        TX4["Stable stream 4 chunks, retained until ACK or stream close"]
        SR0["StreamReader(0) + tx_buffer (priority over stream 4)"]
        SC["SessionController + Profile trust checks"]
    end

    subgraph Workers["Isolated workers"]
        CW["ClipboardWorker (1 active job, 10 s deadline, gen check)"]
        WC["WindowsClipboardBackend (HWND_MESSAGE owner, CF_UNICODETEXT, retry)"]
        IW["InputWorker + WindowsInputSink (unchanged)"]
    end

    S4 --> SR4 --> SC
    SC -->|"authorized Read/Write"| CW
    SC -->|"direction denied on open stream"| TX4
    CW --> WC
    CW -->|"completion"| SC
    SC -->|"recheck generation, grant and deadline"| TX4
    TX4 -->|"bounded chunks after stream 0"| S4
    S0 <--> SR0 <--> SC
    S2 --> IW
```

## 11.1 Isolate clipboard work

- [x] **Portable worker boundary (`native/receiver/include/touchdroid/clipboard_worker.hpp`, `src/clipboard_worker.cpp`).** Keep the existing [receiver::Clipboard](../../native/receiver/include/touchdroid/ports.hpp) interface and Phase 01 runtime tests unchanged.
  - Define `ClipboardStatus` (`success = 0`, `denied = 1`, `unavailable = 2`, `too_large = 3`, `failed = 4`), `max_clipboard_bytes = 1048576`, `clipboard_timeout = 10s`, `ClipboardBackend`, `ClipboardResult`, `CompletedClipboard`, and `ClipboardWorker`.
  - Hold at most one active request. Never hold the worker mutex while calling `backend_.read()` or `backend_.write()`.
  - Recheck session generation, cancellation, deadline, and directional grant both immediately **before** OS access and immediately **after** returning before publishing a result.
  - Enforce defense-in-depth on successful reads: reject `> 1,048,576` bytes (`too_large`) and embedded NUL or invalid UTF-8 (`failed`).
  - Provide `wait_idle(limit)` for deterministic tests. Make `cancel(code)` idempotent and nonblocking. Invalidate the generation, discard queued work, wipe available results and signal cancellation without waiting for the OS.
- [x] **Keep teardown independent of Windows calls.** Delayed rendering can block `GetClipboardData` for up to 30 seconds even after `OpenClipboard` succeeds. [Microsoft's delayed rendering explanation](https://devblogs.microsoft.com/oldnewthing/20220608-00/?p=106727/)
  - Give the host one lazily started clipboard worker with a single execution slot. Bind each job to a session generation, cancellation token, deadline and independently owned backend state. The worker must never retain a raw peer pointer or access a destroyed listener. Return completions through a generation-checked mailbox.
  - Session teardown closes the mailbox for that generation. Never join the worker from `Peer` destruction, the network loop or the UI thread. Let a separate host cleanup task join it on shutdown after the OS call returns. Keep its dependencies alive until then.
  - Allow immediate fresh admission. While a cancelled call still occupies the slot, return `unavailable` for authorized clipboard requests. Do not queue them behind the old operation or spawn additional threads. Wipe late results on the worker and release the slot.
- [x] **Windows adapter (`native/windows/include/touchdroid/windows_clipboard.hpp`, `src/windows_clipboard.cpp`).** Mirror [windows_input.hpp](../../native/windows/include/touchdroid/windows_input.hpp) with a replaceable `WindowsClipboardOs` boundary for zero-effect unit tests.
  - Create a hidden message-only window (`HWND_MESSAGE`) on the `ClipboardWorker` thread and destroy it before thread exit. `EmptyClipboard()` requires a valid thread-owned `HWND` passed to `OpenClipboard(hwnd)`; passing `nullptr` causes `SetClipboardData` to fail.
  - Apply the bounded retry policy above. Recheck authorization, cancellation and deadline after acquiring the clipboard, before reading, before clearing and before each publication. If a call is already in progress when cancelled, suppress its result and treat an unanswered write as uncertain.
  - Convert strictly between RFC 3629 UTF-8 (`0..1,048,576` bytes, NUL-free) and UTF-16 (`CF_UNICODETEXT`), rejecting overlong sequences, invalid bytes, embedded NUL, and unpaired UTF-16 surrogates.
  - On `Read`, check `IsClipboardFormatAvailable(CF_UNICODETEXT)`, validate `GlobalSize` (`>= 2`, even), scan at most `1,048,577` `wchar_t` units for `L'\0'` to classify oversized data without large allocation, then perform a two-pass `WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, ...)` check against `1,048,576` bytes before allocating the output string.
  - For an empty write, clear the clipboard and finish. For non-empty text, validate and convert before opening the clipboard. Register the exclusion format with `RegisterClipboardFormatW` and prepare separate `GMEM_MOVEABLE` handles for a nonempty marker and NUL-terminated UTF-16 text. Preparation failure leaves the previous contents intact.
  - During one open interval, call `EmptyClipboard()`, publish the marker, then publish `CF_UNICODETEXT`. Stop on the first failure and return `failed`. An error after clearing can leave the clipboard without its prior contents. Transfer each handle independently on successful `SetClipboardData`. Wipe and free only handles the caller still owns.
  - Use RAII guards to ensure `GlobalUnlock`, `CloseClipboard`, and buffer zeroization run on every exit path.
- [x] **Grant-gated worker creation and privacy.**
  - Bind the session to the shared worker on `Ready` commit only when `clipboard_backend_factory` is set and `(session_grants & (feature_clip_read | feature_clip_write)) != 0`. Handle denied requests directly on the network thread, including the zero-grant case.
  - Keep both clipboard grants off initially on new approvals ([POL-01](../specifications/product-specification.md#permissions)).
  - Wipe owned UTF-16 scratch buffers and worker strings with `pairing::secure_clear` or `SecureZeroMemory` as soon as their last use ends. Follow the QUIC ownership rules below for outbound data. Never log clipboard text or content-derived errors.

## 11.2 Verify completion and cancellation

- [x] **Sequential IDs and one outstanding request.**
  - Require the first request ID to be `1` and each subsequent ID to equal `last_request_id + 1`. Reject `0`, repeats, skips, or `UINT64_MAX` wrap with `close_malformed (6)`.
  - Pass `proto::PendingClipboard{req_id, is_read}` into `StreamReader(4)` while a request is in flight or its `Result` is still draining onto stream 4 so concurrent requests fail closed in [codec.cpp](../../native/protocol/src/codec.cpp).
  - Supply the same pending ID and direction when encoding the reply. Clear `clip_pending` and its deadline once ngtcp2 accepts the last byte of that frame. Accept request `N + 1` immediately even if ACKs for `N` are outstanding. Track transport ownership separately.
  - Reject an incoming `Write` containing NUL, invalid UTF-8 or more than 1,048,576 UTF-8 bytes in the [existing codec](../../native/protocol/src/codec.cpp) with `close_malformed (6)`. Send no `Result` and perform no OS operation. Preserve the [wire boundary tests](../../native/protocol/tests/codec_tests.cpp).
- [x] **Result mapping and empty-string invariant.**

| Outcome | `Result.status` | `Result.text` |
| --- | --- | --- |
| Read succeeded (valid NUL-free UTF-8, `<= 1,048,576` bytes) | `0` (`success`) | Clipboard text |
| Write or empty clear succeeded | `0` (`success`) | Explicitly present `""` |
| Directional grant disabled (or unnegotiated on open stream 4) | `1` (`denied`) | Explicitly present `""` |
| Clipboard empty, non-text only, contention exhausted or cancelled call still occupying worker | `2` (`unavailable`) | Explicitly present `""` |
| Local Windows text on `Read` exceeds 1,048,576 UTF-8 bytes | `3` (`too_large`) | Explicitly present `""` |
| Allocation, conversion, unpaired surrogate, marker registration, clear or publication failure | `4` (`failed`) | Explicitly present `""` |

- [x] **Isolated stream 4 transmit path and flow control.**
  - Keep stream 4 separate from stream 0's 32,768-byte queue. Use fixed-address chunks indexed by absolute stream offset. Cap each framed result at 1,049,604 bytes (four-byte prefix included). Bound total queued and unacknowledged storage to two maximum frames, including a limit on chunk count. If capacity runs out, defer the next job under its original deadline while servicing control and input.
  - Keep every byte accepted by ngtcp2 at its original address until acknowledged or the stream closes. Never erase a prefix, reallocate, overwrite or wipe storage still referenced by the transport. [ngtcp2 stream write contract](https://nghttp2.org/ngtcp2/ngtcp2_conn_writev_stream.html)
  - In `on_acked_stream_data` for stream 4, account for the acknowledged range. Wipe and release a fully submitted chunk only once all its bytes are acknowledged. On teardown stop new sends, discard unsent data and release retained chunks only after stream closure or connection destruction. Ensure C++ destruction order preserves this lifetime.
  - Keep pre-admission `initial_max_data = 8192` and `initial_max_stream_data_bidi_remote = 4100`. After `Ready` commits with negotiated clipboard features, extend connection `MAX_DATA` by `256 KiB` and stream 4 `MAX_STREAM_DATA` on open (via `cb.stream_open`) to `256 KiB`, replenishing as consumed so a 1 MiB transfer completes without ~128+ RTTs while bounding unconsumed memory.
  - Always write stream 0 (`Ready`, `Ping`, `Pong`, `Stop`) before stream 4 chunks, and bound stream 4 packets written per `Peer::process()` call so a 1 MiB read cannot starve heartbeats or other sockets.
  - With neither clipboard feature negotiated, keep the bidirectional stream limit at one. A compliant client gets [`NGTCP2_ERR_STREAM_ID_BLOCKED`](https://nghttp2.org/ngtcp2/ngtcp2_conn_open_bidi_stream.html) when attempting to open stream 4. Preserve native QUIC errors on a stream-limit violation. Use `close_malformed (6)` if an unnegotiated stream reaches the application handler, or on unexpected FIN or reset of an admitted stream.
- [x] **Ten-second monotonic deadline and teardown (`TIME-01`).**
  - Start `clip_deadline = received_at + 10s` when a valid `Read` or `Write` arrives. Check on every `Peer::process()` tick and packet arrival.
  - Unrelated `Ping`/`Pong` and `Motion` traffic must not extend `clip_deadline`.
  - At `now >= clip_deadline`, close with `close_timeout (7)` if the request is waiting for capacity, executing or still being submitted to QUIC. Check expiry before accepting a completion or sending more bytes. Never wait for a worker or a peer ACK to close. Follow the ownership rules above for deferred cleanup.
  - On grant edit (`5`), trust revocation (`8`), pause or lock (`4`), network change (`4`), or exit (`0`), cancel `ClipboardWorker`, discard and zeroize any late result, clear `clip_pending`, and ensure no stale payload crosses into a subsequent session.

## Implementation files

| Area | Action | Files |
| --- | --- | --- |
| Portable receiver | New | `native/receiver/include/touchdroid/clipboard_worker.hpp`, `native/receiver/src/clipboard_worker.cpp` |
| Windows adapter | New | `native/windows/include/touchdroid/windows_clipboard.hpp`, `native/windows/src/windows_clipboard.cpp` |
| CMake build | Modify | `native/CMakeLists.txt` (add `clipboard_worker.cpp` to `td_receiver`, add `td_windows_clipboard`), `native/windows/CMakeLists.txt` (add both sources to `td_listener`) |
| Listener & host | Modify | `native/windows/include/touchdroid/network.hpp`, `native/windows/src/listener_internal.hpp`, `native/windows/src/quic.cpp`, `native/windows/src/network.cpp`, `TouchDroid/TouchDroid/MainWindow.xaml.h`, `TouchDroid/TouchDroid/DesktopNetwork.cpp` (host-owned worker, cleanup, `clipboard_backend_factory` and gated switch to `feature_all = 127`) |
| Codec | Modify | `native/protocol/include/touchdroid/codec.hpp`, `native/protocol/src/codec.cpp` (erase clipboard framing and envelope buffers) |
| Automated tests | New | `tests/clipboard_tests.cpp`, `tests/quic/clipboard_tests.hpp` |
| Loopback client | Modify | [`tests/quic/session_tests.hpp`](../../tests/quic/session_tests.hpp) (`SessionClient` stream 4 receive, decode, credit and blocked-open reporting) |
| Test wiring | Modify | `tests/CMakeLists.txt`, `tests/quic/CMakeLists.txt`, `tests/quic/probe.cpp` |

## Test sequence and exit evidence

### Native tests with a fake Windows adapter

Use synthetic data, a controllable monotonic clock and a backend that can remain blocked after cancellation.

| Test | Required checks |
| --- | --- |
| `native.clip_utf8` | Exercise empty, exact-limit and one-byte-over text, multibyte and surrogate boundaries, malformed UTF-8, embedded NUL, unpaired surrogates and oversized unterminated Win32 buffers. |
| `native.clip_ops` | Check all-format clear, non-text reads, retry success and exhaustion, exclusion marker before text, registration and publication failures, and handle ownership on every exit. A failed marker must produce zero text publications. |
| `native.clip_worker` | Check single execution, authorization before and after access, cancellation during retry, deferred cleanup, discarded late data and the 9,999 ms / 10,000 ms deadline boundary. |
| `native.clip_tx` | Simulate partial writes and ACKs, retain the tail of result N while queuing N + 1, verify addresses and contents remain stable, hit the storage cap and verify safe release on ACK and connection destruction. |

### Loopback QUIC tests

The [loopback client](../../tests/quic/session_tests.hpp) decodes stream 4 with a separate `StreamReader(4)` and the matching `PendingClipboard`. It tracks control and clipboard credit independently, supports deliberate packet loss, and sends raw frames for malformed writes.

| Test | Required checks |
| --- | --- |
| `clip.roundtrip`, `clip.ipv6` | Transfer exactly 1,048,576 bytes in both directions, exercise fragmented delivery and empty clear, then send the next sequential ID immediately on receiving the reply. |
| `clip.grants` | Negotiate both bits and exercise clipboard grant masks `0`, `32`, `64`, `96`. Also negotiate a single direction and request the other. Verify denied replies keep the session alive without OS access. |
| `clip.errors` | Verify local oversized reads return `3`, non-text and contention return `2`, and backend failures return `4`. Every failure and successful write carries explicit empty text. |
| `clip.protocol` | Expect code `6` for concurrent requests, bad IDs, malformed or oversized writes, FIN and reset on an admitted stream. With neither bit negotiated, assert the client cannot open stream 4 and no request reaches the backend. Test the application guard separately with a simulated callback. |
| `clip.retransmit` | Drop a packet during a large reply, verify byte-for-byte recovery and send a second request before all prior ACKs arrive. Check control remains responsive during retransmission. |
| `clip.timeout` | Keep heartbeats live. Separately stall stream 4 credit and block a fake OS call past 10 seconds. Verify code `7` at the deadline and admit a second phone **before** releasing the fake call. Check unavailable while busy, then successful fresh access with no stale result. |
| `clip.revoke` | Revoke, edit grants, pause and lock during execution and during a partially sent reply. Verify close reason, immediate cancellation, no further disclosure and no leaked data after reconnect. |
| `clip.isolation` | Verify stream 2 input, motion datagrams and stream 0 heartbeats continue during a 1 MiB transfer and while the backend is blocked. |

### Automated results for x64

| Suite | Result | Coverage |
| --- | --- | --- |
| Native Debug and Release | 41/41 in each configuration | Four new clipboard tests use synthetic data, fake OS calls and a controllable clock. |
| Protocol Debug | 6/6 | Existing wire fixtures, framing, bounds, malformed messages and values. |
| Transport Debug | 72/72 | Nine new clipboard tests plus 63 existing QUIC, listener, pairing, session and input tests. |
| Three consecutive Debug passes | 141/141 executions | Four native clipboard cases and 43 loopback clipboard, input and session cases, each run three times. |
| Debug MSIX | Verified | The unsigned package contains seven third-party notices. Its executable matches the x64 Debug build by SHA-256 (`7850EA458730539D24D99D869A696E7F690206EB204502BE2563BE0013D2A160`). |

The first full transport run exposed slow 1 MiB transfers. The listener and loopback client now update QUIC pacing once per bounded batch. The client also grants more receive credit for stream 4 except in stall tests. The original ten-second deadline remains in effect.

### Regression commands for x64

```powershell
foreach ($job in 'Native','Protocol','Transport') {
    ./tools/build-desktop.ps1 -Job $job -Platform x64 -Configuration Debug -RequireExecution
}
./tools/build-desktop.ps1 -Job Native -Platform x64 -Configuration Release -RequireExecution
./tools/build-desktop.ps1 -Job Package -Platform x64 -Configuration Debug
ctest --test-dir artifacts/x64-Debug/native -C Debug -R '^native\.clip_' --repeat until-fail:3 --no-tests=error --output-on-failure
ctest --test-dir artifacts/listener-x64 -C Debug -R '^(clip|input|session)\.' --repeat until-fail:3 --no-tests=error --output-on-failure
```

| Exit case | Required evidence | Status |
| --- | --- | --- |
| Automated native & QUIC | The x64 Debug suites passed 119/119. Native Release passed 41/41. The input-only fixture still verifies mask 31. | Passed |
| Controlled Windows | In an isolated test account, use synthetic text and images to verify all-format clear, non-text reads, oversized reads, contention and delayed rendering. Confirm a remote write can be pasted locally, carries the exclusion marker and stays out of enabled Windows history and cloud sync. | Open |
| AC-14 (physical Android) | Separate read/write grants (`0`, `32`, `64`, `96`), explicit user action, empty clear, NUL/oversize handling, 10 s timeout with liveness maintained, no automatic retry, dependent paste suppressed after uncertain write, mid-transfer revocation, and redacted logs. | Open |

## Remaining open items

- The opt-in `td_clip_tests.exe isolated-windows` probe requires a newly created, noninteractive window station. Windows returned access denied (Win32 error 5) before any clipboard access. The automated tests use a fake OS boundary. Real delayed rendering, paste, history and cloud sync still require an isolated Windows test session.
- Android `ClipboardManager`, no-auto-retry, and dependent-paste suppression live outside `TouchServer` and are required before closing **Exit 11**.
- x86, ARM64, remaining Release suites, and open items from Phases 02 and 05–10 remain tracked in the [desktop checklist](desktop-implementation-plan.md).

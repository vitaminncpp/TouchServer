# Phase 07 Windows QR and PIN enrollment

[Desktop checklist](desktop-implementation-plan.md#phase-07-complete-qr-and-pin-enrollment) · [Pairing contract](../protocols/pairing.md) · [AC-03 / AC-04](../specifications/acceptance-criteria.md)

**Desktop implementation and loopback QUIC tests passed on x64. Exit 07 remains open** until both QR and PIN flows are verified with a physical Android peer.

## What runs

- **Pairing window state machine.** The [pairing module](../../native/windows/src/pairing.cpp) owns one window per listener worker. It starts closed and uses `BCryptGenRandom` to generate a fresh 16-byte window ID, 32-byte QR secret and unbiased six-digit decimal PIN (preserving leading zeros). Opening starts a five-minute monotonic countdown; closing, expiry, pause, lock, network replacement or shutdown wipes credentials with `SecureZeroMemory`.
- **Rate limits, timeouts and cooldown.** One attempt is active at a time (`close_busy` = 3). A per-source sliding window allows four attempts per 10 seconds per IP. Proof must finish in 30 seconds and local approval in 60 seconds, both bounded by window expiry. Failed proofs, abandoned challenges and proof timeouts increment a five-failure window counter; the fifth failure wipes both credentials and enforces a 60-second cooldown (`close_cooldown` = 10).
- **QR URI and renderer.** `format_qr_uri` produces `touchdroid://pair/v1?host=H&port=P&id=D&window=W&secret=S&expires=T` with percent-encoded IP literals (brackets and Windows `%scope` suffixes stripped) and unpadded base64url fields. Nayuki `QR-Code-generator v1.8.0` (MIT) renders the matrix with medium ECC and a 4-module white quiet zone kept on a white background in both light and dark themes.
- **RFC 9382 SPAKE2-P256 PIN provider.** The production-only Rust staticlib in [native/pin](../../native/pin/src/lib.rs) wraps `pakery-spake2 0.6.2` and `scrypt 0.11.0` (N = 16384, r = 8, p = 1, 40-byte output reduced mod P-256 order, associated data `tdp-pair/1` + raw window ID, phone and desktop certificate SPKI SHA-256 IDs). It excludes `test-utils`, validates uncompressed 65-byte SEC1 shares, uses a single-use handle and emits `PinConfirmB` only after `PinConfirmA` verifies.
- **QUIC stream 0 enrollment boundary.** The [QUIC engine](../../native/windows/src/quic.cpp) links `touchdroid::wire` (`tdp-pair/1` stream 0 only, `initial_max_streams_bidi = 1`, `initial_max_streams_uni = 0`). No input or clipboard adapter exists on this path. Any non-zero stream, datagram, wrong stage, unexpected EOF or session `Stop` fails closed with code 6.
- **Local approval and persistence.** Pending peer label and public key fingerprint are surfaced only after proof succeeds. Already-paired devices show a re-pairing notice and default to their existing grant mask so permissions cannot silently increase. On approval, the worker calls `Profile::save` **before** sending `Paired` with FIN and closing normally (code 0). Persistence failure closes with code 9 without sending `Paired`. Denial closes with code 2 and consumes the window.
- **WinUI integration.** [DesktopNetwork.cpp](../../TouchDroid/TouchDroid/DesktopNetwork.cpp) renders the live QR `WriteableBitmap`, six-digit PIN, countdown, failure counter, cooldown timer, approval panel, grant checkboxes and Approve/Deny actions. Secrets are cleared from UI fields and zeroed in memory whenever the phase leaves `open`. Simulation mode remains isolated from the live listener.

## Local evidence

23 December 2026 · Windows 10 build 19045 x64 · Visual Studio 2026, MSVC 19.52, Windows SDK 26100, Windows App SDK 2.7.2, Rust 1.99.1 (`x86_64-pc-windows-msvc`).

| Suite | Result | Notes |
| --- | --- | --- |
| `td-pin` Rust C ABI unit tests | 2/2 passed | Round-trip with leading zeros (`004207`), rejected compressed share, non-digit PIN and wrong PIN without leaking `confirm_b`. |
| `Native` (`build-desktop.ps1 -Job Native`) | 9/9 passed | Includes `profile_tests.cpp` after fixing a pre-existing staged typo on line 59. |
| `quic.*` (Phase 02 regression) | 8/8 passed | Unchanged TLS/ALPN/DATAGRAM qualification checks. |
| `listener.*` (Phase 06 regression) | 9/9 passed | Includes `listener.lifecycle` after preserving `allow_pairing` compatibility. |
| `pairing.window` | Passed | Closed default, IPv6/scope percent-encoding, CSPRNG leading-zero PIN format, QR URI & white quiet zone, rate limiting, 5-failure 60 s cooldown, 30 s proof timeout and 60 s approval timeout. |
| `pairing.qr-ok` | Passed (IPv4 & IPv6) | Full stream 0 QR enrollment, matching window check, pending label/fingerprint, save before `Paired`, graceful close 0, window consumed and persisted grants. |
| `pairing.qr-wrong` / `qr-mismatch` | Passed | Wrong secret closed with code 2 and incremented failure count; mismatched desktop ID prevented sending any secret. |
| `pairing.qr-deny` / `qr-persist` | Passed | Denial closed with code 2; locked `identity.tdp` forced save failure, closed with code 9 and withheld `Paired`. |
| `pairing.qr-busy` / `qr-repair` | Passed | Second peer got code 3 without disturbing pending attempt; re-pairing surfaced existing grant mask (`3`). |
| `pairing.qr-cooldown` / `qr-bad-stream` | Passed | 5th rapid attempt from `127.0.0.1` rate-limited (code 3); 5th global failure from `::1` triggered cooldown (code 10); session `Stop` on pairing closed with code 6. |
| `pairing.pin-ok` / `pin-wrong` | Passed | Full `td_pin` + test-only `td_pin_peer` RFC 9382 SPAKE2-P256 exchange over loopback QUIC; wrong PIN rejected with code 2 and no `PinConfirmB`. |

The unsigned x64 Debug MSIX built cleanly: `4,121,545` bytes, SHA-256 `ff73b3e510df13368a3a7bdac2aef6e2810c683413acec61388ef89df8013bb5`. All seven upstream license notices (`BoringSSL.txt`, `ngtcp2.txt`, `protobuf.txt`, `abseil.txt`, `qrcodegen.txt`, `pakery.txt`, `scrypt.txt`) are bundled under `Notices/`.

`td_listener_deps.props` is now generated automatically from CMake's resolved dependency graph (`td_link_deps.py`) so `Listener.targets` links protobuf-lite, Abseil, `td_wire`, `td_pin`, `qrcodegen`, `ngtcp2` and BoringSSL without hardcoded library lists.

## Reproduce

```powershell
cargo test --offline --manifest-path native/pin/Cargo.toml --target-dir artifacts/pin
./tools/build-desktop.ps1 -Job Native -Platform x64 -Configuration Debug -RequireExecution
./tools/build-desktop.ps1 -Job Transport -Platform x64 -Configuration Debug -RequireExecution
./tools/build-desktop.ps1 -Job Package -Platform x64 -Configuration Debug
```

## Remaining Phase 07 checks

1. Run physical Android QR scan and enrollment (both light and dark themes, IPv4 and IPv6, leading-zero PIN) over an isolated private LAN. Verify the phone refuses to send `QrProof` to a mismatched desktop ID.
2. Run physical Android manual-address and discovered-device PIN enrollment and verify interoperability with Android's RFC 9382 SPAKE2-P256 provider.
3. Verify on a physical peer that a newly enrolled phone cannot send input or session messages on its enrollment connection and must reconnect on `tdp/1` (Phase 08).
4. Add Rust `i686-pc-windows-msvc` and `aarch64-pc-windows-msvc` targets when cross-building/testing x86 and ARM64 packages (`x86_64-pc-windows-msvc` is currently the only installed Rust target on this host).

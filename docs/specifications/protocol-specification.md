# TouchDroid 1.0 communication protocol specification

[Specification index](README.md) · **TD-WIRE 1.0** · Frozen

Android (A) initiates connections. The desktop (D) listens. A conforming peer SHALL implement the requirements below and the referenced [TouchDroid Protocol 1.0 definitions](../protocols/protocols.md). All sizes count bytes. All application deadlines use local monotonic time unless a field explicitly specifies Unix time.

## Protocol selection

| ID | Layer | Mandatory selection |
| --- | --- | --- |
| NET-01 | [Discovery](../protocols/device-discovery.md) | [DNS-SD](https://www.rfc-editor.org/rfc/rfc6763) over [mDNS](https://www.rfc-editor.org/rfc/rfc6762), UDP 5353, service `_touchdroid._udp.local.`. Publish PTR, SRV, A or AAAA and TXT. The SRV port identifies the application listener. |
| NET-02 | Endpoint | Default UDP 5480 on allowed private interfaces. Android SHALL use an ephemeral source port. Direct QR and manual IPv4 or IPv6 entry SHALL use the same authentication and admission rules. Manual entry without a port SHALL select 5480. |
| NET-03 | [Transport](../protocols/security.md#transport) | [QUIC v1](https://www.rfc-editor.org/rfc/rfc9000) over UDP with [TLS 1.3](https://www.rfc-editor.org/rfc/rfc9001). A control session requires [RFC 9221 DATAGRAM](https://www.rfc-editor.org/rfc/rfc9221) with a desktop receive limit of at least 260 bytes. |
| NET-04 | Protocol selection | Offer exactly one ALPN. Use `tdp-pair/1` for enrollment and `tdp/1` for control. Require new handshakes, disable TLS session resumption and 0-RTT, and close on local network change. |
| NET-05 | Failure | A peer SHALL refuse unsupported versions or missing required capabilities. It SHALL NOT fall back to raw UDP, TCP, legacy UDP 5559/5560, unauthenticated traffic or automatic enrollment. |
| NET-06 | Discovery metadata | Windows SHALL advertise `v=1`, `os=windows`, `pair=0` or `pair=1` and one state of `ready`, `busy` or `paused` under the `state` key. Respect expiry, removal and interface scope. Unknown TXT keys SHALL be ignored. No record confers trust or terminates an authenticated session. |

## Authentication and enrollment

| ID | Normative requirement |
| --- | --- |
| AUTH-01 | Both endpoints SHALL present X.509 leaf certificates and prove possession of persistent ECDSA P-256 signing keys in the initial handshake. Require SHA-256 signatures, valid dates and digital-signature usage. The [device ID](../protocols/security.md#device-identity) is the 32-byte SHA-256 digest of the DER SubjectPublicKeyInfo. Self-signed device certificates are permitted under these pinning rules. |
| AUTH-02 | Only enrollment may admit provisional identities. For control, each peer SHALL verify the other's stored public-key pin. A key change requires explicit pairing. Renewal under the same key preserves identity. A pairing connection SHALL carry no commands. |
| AUTH-03 | The desktop SHALL open enrollment only on local request. Generate a fresh 16-byte window ID, 32-byte QR secret and uniformly random six-digit PIN using the OS cryptographic random generator. Retain leading zeros. Permit one attempt at a time, rate-limit by source and enforce the global [attempt rules](../protocols/pairing.md#pairing-window). |
| AUTH-04 | Both methods SHALL begin with PairStart and Challenge. For method 1, parse the exact [QR URI](../protocols/pairing.md#qr-payload), verify the TLS key pin and window before sending QrProof on that same connection, and compare its secret in constant time. |
| AUTH-05 | For method 2, exchange kinds 4 → 5 → 6 → 7 and verify both confirmations using [RFC 9382 SPAKE2](https://www.rfc-editor.org/rfc/rfc9382). The fixed [PIN profile](../protocols/pairing.md#pin-interoperability-profile) defines P-256, SHA-256, HKDF, HMAC, point encoding, identity order, associated data and scrypt parameters. No PIN or reusable verifier may be transmitted. |
| AUTH-06 | After proof, reserve the window for that peer. Require local approval for either method. The desktop SHALL save the phone pin and grants, invalidate the credentials and send Paired. Android SHALL save the verified desktop pin on receipt. Close enrollment gracefully. Open a separate control connection. Dismissal, expiry or success SHALL invalidate both credentials. |

## Serialization and channels

**WIRE-01.** Use [Protocol Buffers proto3 binary encoding](https://protobuf.dev/programming-guides/encoding/). The outer envelope has tag 1 `kind:uint32` and tag 2 `body:bytes`. The body contains the indicated serialized message. Each listed body field has a consecutive tag starting at 1 in the displayed order. All known fields are singular and explicitly present, including zero and empty values. Equivalent wire field orderings SHALL be accepted.

**WIRE-02.** Apply the [field validation rules](../protocols/session-management.md#wire-format). Reject invalid UTF-8, absent or duplicate known fields, wrong wire types, invalid lengths and out-of-range values. Ignore well-formed unknown fields within the bound. Names span 1–64 UTF-8 bytes without control characters.

**WIRE-03.** Streams SHALL use an unsigned four-byte big-endian envelope length excluding the prefix. Reject zero or excessive lengths before allocation. Handle split and coalesced reads. A datagram contains exactly one envelope without a length prefix. Keep opened streams until teardown. Only stream 0 is allowed before admission. Ordering is local to each stream.

| Channel | QUIC ID | Direction | Maximum envelope |
| --- | --- | --- | --- |
| Pair or control | 0 | Bidirectional | 4,096 |
| Ordered input | 2 | A → D | 8,192 |
| Clipboard | 4 | Bidirectional | 1,049,600 |
| Motion | DATAGRAM | A → D | 256 |

## Message registry

**WIRE-04.** The following 24 decimal kinds are assigned. The symbols `u`, `n`, `i`, `s`, `b` and `M` denote uint32, uint64, ZigZag sint32, UTF-8 string, bytes and the embedded Motion body respectively. Pair and Control use distinct ALPN connections.

| Kind | Name | Direction | Channel | Body in ascending tag order |
| --- | --- | --- | --- | --- |
| 1 | PairStart | A → D | Pair 0 | `name:s, method:u` (1 QR, 2 PIN) |
| 2 | Challenge | D → A | Pair 0 | `window:b` (16 bytes) |
| 3 | QrProof | A → D | Pair 0 | `secret:b` (32 bytes) |
| 4 | PinShareA | A → D | Pair 0 | `pA:b` (65 bytes) |
| 5 | PinShareB | D → A | Pair 0 | `pB:b` (65 bytes) |
| 6 | PinConfirmA | A → D | Pair 0 | `cA:b` (32 bytes) |
| 7 | PinConfirmB | D → A | Pair 0 | `cB:b` (32 bytes) |
| 8 | Paired | D → A | Pair 0 | `name:s` (desktop label) |
| 10 | Hello | A → D | Control 0 | `minor:u, name:s, features:u` |
| 11 | Ready | D → A | Control 0 | `minor:u, name:s, session:b, features:u, grants:u` |
| 12 | Ping | Either | Control 0 | `nonce:n` |
| 13 | Pong | Either | Control 0 | `nonce:n` copied from Ping |
| 14 | Stop | Either | Control 0 | `reason:u` from [close codes](../protocols/session-management.md#errors-and-closure) |
| 20 | Motion | A → D | DATAGRAM | `epoch:n, seq:n, x:i, y:i, scrollX:i, scrollY:i, timeUs:n` |
| 21 | Checkpoint | A → D | Input 2 | `end:M` |
| 22 | Button | A → D | Input 2 | `end:M, button:u, state:u` |
| 23 | Key | A → D | Input 2 | `end:M, usage:u, state:u` |
| 24 | Text | A → D | Input 2 | `end:M, text:s` |
| 25 | Shortcut | A → D | Input 2 | `end:M, action:u` |
| 26 | Media | A → D | Input 2 | `end:M, action:u` |
| 27 | Held | A → D | Input 2 | `end:M, buttons:u, keys:b` |
| 30 | Read | A → D | Clipboard 4 | `request:n` |
| 31 | Write | A → D | Clipboard 4 | `request:n, text:s` |
| 32 | Result | D → A | Clipboard 4 | `request:n, status:u, text:s` |

**WIRE-05.** ALPN fixes major version 1. Hello and Ready SHALL carry minor 0. No tag, kind or grant bit may be reassigned. New operations require negotiated support. Incompatible changes require a different major ALPN.

## Admission and closure

| ID | Requirement |
| --- | --- |
| SES-01 | After authentication A SHALL send Hello. D SHALL check version, trust, availability and permissions before atomically reserving one controller slot. D SHALL return Ready with a fresh random 16-byte session ID. Input before Ready is forbidden. A competing controller SHALL receive busy. |
| SES-02 | Ready.features SHALL equal the intersection of known advertised and implemented features. Ready.grants SHALL be the subset authorized by device policy. Ignore unknown feature bits. Reject grants outside the intersection. The [bit assignments](../protocols/security.md#features-and-grants) are 1, 2, 4, 8, 16, 32 and 64. Full support yields mask 127 and initial grants 31. |
| SES-03 | Bind every stream, counter, input state and datagram to this connection. Do not repeat the session ID in command frames. Echo Ping nonces in Pong and calculate RTT locally from matched replies. |
| SES-04 | On pause, permission change, lock, revocation or disconnect, cease dispatch immediately, release session-owned inputs, discard queued work and close. The receiver SHALL perform cleanup without waiting for a response. Resume requires a fresh admission. |
| SES-05 | Use the [application close codes 0–10](../protocols/session-management.md#errors-and-closure) for both QUIC application closure and best-effort Stop. Omit Stop during pairing. Preserve transport and TLS errors. Fail closed on invalid reliable frames and unexpected stream termination. Drop malformed datagrams without side effects and close on repeated abuse. |
| SES-06 | On unexpected loss, apply [reconnect rules](../protocols/session-management.md#reconnect). Clear pending operations, re-resolve as necessary and reset all counters. Never replay commands. Stop automatic attempts after explicit disconnect, revocation, pin mismatch or incompatibility. Wait for availability after pause. |

## Delivery semantics

| ID | Requirement |
| --- | --- |
| CMD-01 | Use the [motion algorithm](../protocols/input-commands.md#motion-and-ordering). Begin at epoch 1, sequence 0 and zero totals. Use signed cumulative displacement per epoch, 256 pointer units per nominal pixel, 120 scroll units per detent. Pointer positive axes are right and down. Scroll positive axes are right and up. Record elapsed Android microseconds since Ready for diagnostics. |
| CMD-02 | Coalesce to the latest sample and never retransmit motion. Accept only strictly newer sequences in the current epoch. Apply the difference from the last accepted totals in widened arithmetic, preserving fractions. With no pointer grant, prohibit Motion and require zero displacement in every embedded end. |
| CMD-03 | Each stream 2 operation SHALL close one epoch. Validate its state, grant and final totals before side effects. Reject older final sequences or equal sequences with inconsistent totals. Apply remaining displacement once before acting. Advance to the next epoch with zero totals. Send a final Checkpoint at gesture end. Close an epoch before overflow and reconnect before epoch wrap. |
| CMD-04 | Use exactly the [button, HID, text, shortcut, media and Held encodings](../protocols/input-commands.md#reliable-operations). State 1 means down and 2 means up. Reject duplicate downs and unmatched ups. Never interpret content as executable instructions. |
| CMD-05 | A matching Held renews the [held input watchdog](../protocols/input-commands.md#held-input-safety). A mismatch, expiry, lost stream, failed injection or sustained queue overload SHALL terminate control and release session-owned input. Neither a Ping nor a Motion nor a snapshot can create a held input. |
| CMD-06 | For [clipboard operations](../protocols/input-commands.md#clipboard), use one outstanding request, sequential IDs beginning at 1 and at most 1,048,576 bytes of NUL-free UTF-8. An empty write clears text. Check the directional grant immediately before access and response. Status values are 0 success, 1 denied, 2 unavailable, 3 too large and 4 failure. Return text only on a successful read. All other results SHALL carry an explicitly empty string. Never automatically retry an uncertain write. |

## Timers and limits

**TIME-01.** Apply the earliest applicable deadline. An unrelated heartbeat cannot extend an enrollment window, an outstanding clipboard request or a held input.

| Condition | Required behavior |
| --- | --- |
| Pairing window | Expire after 300 seconds |
| Proof and desktop approval | Allow 30 seconds for proof and 60 seconds for approval after proof, both bounded by window expiry |
| Failed attempts | Five failed, abandoned or timed-out challenges per window invalidate both credentials and impose a 60-second cooldown |
| Session admission | Allow 5 seconds for Hello and Ready |
| Inbound application silence | Ping at 2 seconds and every 2 seconds thereafter, suspend input and display Unresponsive at 4 seconds, close at 8 seconds. Set the QUIC idle timeout above 8 seconds. |
| Held inputs | Send Held every 250 ms while held. Start the 1-second watchdog on first down. Cancel on final release. |
| Clipboard | Close after 10 seconds without a result. Outcome of an unanswered write remains unknown. |
| Unexpected loss | Retry immediately, then after 1, 2, 4 and 8 seconds, backing off with jitter to a 30-second maximum interval |
| Movement | Send first sample promptly. Nominal rate 120 Hz. Optional rates 60 Hz and 240 Hz. |

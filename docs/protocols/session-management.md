# Session management

[TouchDroid Protocol 1.0](protocols.md) · Frozen wire contract

A session gives one previously paired Android controller temporary access to the desktop. The [transport and identity rules](security.md) apply before admission. The shared framing rules below also apply to [pairing](pairing.md).

## Wire format

Use [proto3 binary encoding](https://protobuf.dev/programming-guides/encoding/). The tables define the schema. Each outer message has field 1 `kind` (uint32) and field 2 `body` (bytes containing the indicated protobuf message). An empty body is zero bytes. Each body lists fields **in ascending tag order starting at 1**. For example, `name:s, features:u` means tag 1 string and tag 2 uint32. Numbers in the Kind column are decimal wire values.

| Symbol | Protobuf type |
| --- | --- |
| `u`, `n` | uint32, uint64 |
| `i` | sint32 with ZigZag encoding |
| `s`, `b` | UTF-8 string, bytes |
| `M` | Embedded Motion message from [input commands](input-commands.md#message-registry) |

All fields are singular with explicit presence, including zeros and empty bodies. Reject missing or duplicate known fields, invalid UTF-8, wrong wire types, invalid lengths and out-of-range values. Ignore well-formed unknown fields within the frame limit. Names are 1–64 UTF-8 bytes without control characters. All lengths below count bytes.

### Channels and limits

| QUIC channel | Sender | Payload and maximum outer message size |
| --- | --- | --- |
| Bidirectional stream 0 | Both | Pairing or session control, 4,096 bytes |
| Client unidirectional stream 2 | Android | Ordered input, 8,192 bytes |
| Bidirectional stream 4 | Both | Clipboard requests and replies, 1,049,600 bytes |
| DATAGRAM | Android | Exactly one Motion envelope, 256 bytes |

Each stream frame starts with a four-byte unsigned big-endian outer message length, excluding the prefix. Reject zero and oversized lengths before allocating. Parse partial and coalesced reads. Datagrams have no length prefix. Stream IDs are QUIC IDs. Only stream 0 exists during pairing. The other streams open on demand after the session grant. Keep each stream open until connection teardown. Never rely on ordering across channels.

Major version 1 is fixed by ALPN. The only minor version is 0. Future minor versions may add optional fields and negotiated features. Never reuse a tag, kind or bit. Breaking changes require a new major ALPN. Do not send a new operation until both peers negotiate support.

## Session admission

A denotes Android and D denotes desktop. Session control uses stream 0 on `tdp/1`.

| Kind | Message | Direction | Body in tag order |
| --- | --- | --- | --- |
| 10 | Hello | A → D | `minor:u, name:s, features:u` |
| 11 | Ready | D → A | `minor:u, name:s, session:b, features:u, grants:u` |
| 12 | Ping | Either | `nonce:n` |
| 13 | Pong | Either | `nonce:n` copied from Ping |
| 14 | Stop | Either | `reason:u` from [close codes](#errors-and-closure) |

After mutual authentication, Android sends Hello on stream 0. The desktop checks version, trust, availability and permissions, atomically reserves the single controller slot and replies Ready. Allow five seconds for Hello and Ready. Reject additional controllers as busy. Ready includes a fresh random 16-byte session ID. Scope all streams, counters, held inputs and datagrams to this connection. No session ID is repeated in input frames. Never accept input before Ready.

Use the [features and grants table](security.md#features-and-grants) to interpret Hello and Ready. A feature must be implemented by both endpoints and granted by the desktop for the phone to use it.

## Liveness

Each endpoint sends Ping after two seconds without inbound application traffic, repeating every two seconds while silent. Echo Pong promptly. Use local monotonic time and matching nonces for RTT. At four seconds of silence show Unresponsive and suspend new input. At eight seconds close and release state. Configure QUIC idle timeout above eight seconds. Held input has the shorter deadline in [held input safety](input-commands.md#held-input-safety).

### Ping fixture

A complete stream 0 Ping with nonce 1 is `00 00 00 06 08 0c 12 02 08 01` in hexadecimal. The first four bytes encode a six-byte envelope. Receivers must also accept equivalent protobuf field ordering.

## Pause and revocation

Stop accepting commands immediately on pause, permission change, screen lock, revocation or disconnect. Release only session-owned held inputs, clear pending work and close the connection. Resume or grant changes require a fresh Hello and Ready. Forgetting a device deletes its trust entry and prevents automatic re-enrollment. Revoking on the desktop takes effect even if the phone is offline.

## Reconnect

On unexpected loss, discard queued commands and gesture state. Retry a trusted reachable desktop immediately, then after 1, 2, 4, 8 and at most 30 seconds between attempts, with jitter. Re-resolve addresses as needed. Never replay keys, clipboard operations or clicks. Stop automatic retries after explicit disconnect, revocation, identity mismatch or incompatible protocol. A paused desktop must become available again before retry.

When the address changes, use [device discovery](device-discovery.md#android-resolution) to find the endpoint again. The new connection starts its own input epochs and clipboard request IDs.

## Errors and closure

Stop is best effort on session stream 0. Use the same numeric reason as the QUIC application close code, including during pairing where Stop is unavailable. Transport and TLS failures retain their native errors. Local cleanup must not wait for peer acknowledgment.

| Code | Meaning |
| --- | --- |
| 0 | Normal completion or user disconnect |
| 1 | Unsupported version, feature or required transport capability |
| 2 | Authentication or pairing failed, expired or denied |
| 3 | Controller or pairing slot busy |
| 4 | Paused or desktop locked |
| 5 | Permissions changed or operation forbidden |
| 6 | Malformed message, wrong stream, invalid state or unknown kind |
| 7 | Timeout, stale hold or inconsistent held state |
| 8 | Trust revoked |
| 9 | Receiver failure or overload |
| 10 | Pairing cooldown |

Fail closed on invalid reliable messages, unexpected stream termination and protocol violations. Discard malformed datagrams without changing input state. Close on repeated abuse. Unsupported clipboard operations use Result when well formed. Never return detailed pairing failure information or raw command payloads in errors. Only expose rejection details locally.

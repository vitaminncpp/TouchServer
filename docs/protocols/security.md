# Security

[TouchDroid Protocol 1.0](protocols.md) · Frozen wire contract

The desktop checks the connection’s purpose, verifies the peer’s identity and enforces the permissions granted to that device.

## Transport

Android initiates [QUIC v1](https://www.rfc-editor.org/rfc/rfc9000) from an ephemeral port. Use [TLS 1.3 for QUIC](https://www.rfc-editor.org/rfc/rfc9001). Offer exactly one application protocol (ALPN) per connection.

| ALPN | Allowed purpose |
| --- | --- |
| `tdp-pair/1` | Establish trust during a locally opened pairing window. No input or clipboard access. |
| `tdp/1` | Mutually authenticated session with an already paired device. |

- Disable session resumption and 0-RTT in v1. Require a fresh handshake on reconnect. Never replay application commands. Close on a change of local network and rediscover on an allowed network.
- A session requires [QUIC DATAGRAM](https://www.rfc-editor.org/rfc/rfc9221). The desktop advertises `max_datagram_frame_size` of at least 260 bytes. Android checks this before starting a session. Missing support is an incompatibility.

## Device identity

Both peers present an X.509 leaf certificate and prove possession of the corresponding persistent ECDSA P-256 signing key in the initial TLS handshake. Require the client certificate. Use SHA-256 signatures, valid certificate dates and digital-signature key usage. Self-signed device certificates are allowed. The device ID is the 32-byte SHA-256 digest of the DER SubjectPublicKeyInfo of the actual leaf certificate. Use this ID for pinning. Names, addresses and certificate subjects never establish trust.

- Generate one installation key per local user. Protect it using [Android Keystore](https://developer.android.com/privacy-and-security/keystore) or [Windows CNG](https://learn.microsoft.com/en-us/windows/win32/seccng/key-storage-and-retrieval). Store trusted peer IDs, labels and grants locally.
- On `tdp/1`, verify the selected desktop pin and enrolled phone pin before admitting application traffic. A changed key requires explicit new pairing. Certificate renewal with the same key preserves trust.
- Only the isolated pairing endpoint may accept a provisional peer identity. Bind enrollment to the certificates on that connection as specified in [pairing](pairing.md#proof-and-approval). Never silently switch a failed session to pairing.

## Trust decisions

| Event | Required behavior |
| --- | --- |
| Unknown phone requests control | Refuse the session. Enrollment requires the separate [pairing exchange](pairing.md). |
| Known certificate key at a new IP | Verify the pin again during the fresh handshake. A changed address alone does not require pairing. |
| Previously trusted name with a new key | Stop automatic reconnect. Require explicit pairing before trusting the replacement. |
| Desktop owner revokes a phone | Delete its trust entry and [end any active session](session-management.md#pause-and-revocation). |
| Authenticated phone sends a forbidden operation | Enforce grants before any side effect. Follow [error handling](session-management.md#errors-and-closure) for command rejection. |

## Features and grants

Features and grants use the same bitmask. Ready.features is the intersection of advertised and implemented bits. Ready.grants is the subset allowed by desktop policy. Ignore unknown feature bits, reject grants outside the intersection and check every command against current grants. Both peers must implement pointer and buttons. The desktop owner may disable any grant.

| Bit value | Feature | Initial grant on approval |
| --- | --- | --- |
| 1 | Pointer and scrolling | On |
| 2 | Mouse buttons | On |
| 4 | Physical keyboard and literal text | On |
| 8 | Named shortcuts | On |
| 16 | Media | On |
| 32 | Read desktop clipboard | Off |
| 64 | Write desktop clipboard | Off |

These permissions control protocol operations. Keyboard and pointer access can operate local applications, including their clipboard commands. Disabling direct clipboard transfer cannot isolate desktop data from an authorized keyboard user. Disabling named shortcuts also cannot prevent equivalent raw key combinations.

For example, if both sides support all seven features, the negotiated feature mask is 127. With the initial grants, the desktop returns 31. The phone can send typing commands, but both direct clipboard operations remain disabled.

## Sensitive information

Keep credentials and permanent identity out of [discovery records](device-discovery.md#availability-and-trust). Keep the [QR payload](pairing.md#qr-payload) and PIN private. Never log typed input or [clipboard contents](input-commands.md#clipboard). Only expose detailed rejection reasons locally.

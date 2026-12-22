# TouchDroid Protocol 1.0

**Status — Frozen wire contract** · Android controller ↔ desktop receiver · Local network only

The Android app discovers a desktop, pairs with it once and opens a fresh authenticated session each time the user connects. The desktop grants control to one phone at a time. Only a `Ready` message enables input.

This overview and the five linked specifications define what both applications send, accept and reject. Implementation and interoperability are unverified. The terms MUST, SHOULD and MAY follow [BCP 14](https://www.rfc-editor.org/rfc/rfc8174). Unless marked as a recommendation or an option, the rules below are required.

## Protocol documents

| Specification | What it defines | Message kinds |
| --- | --- | --- |
| [Device discovery](device-discovery.md) | Finding a desktop, resolving its address and interpreting availability | DNS-SD records |
| [Pairing](pairing.md) | QR and PIN exchanges, approval, expiry and enrollment | 1–8 |
| [Security](security.md) | Transport, certificate pinning, trust and permission bits | Applies to every connection |
| [Session management](session-management.md) | Shared framing, connection lifecycle, liveness, retries and close codes | 10–14 |
| [Input commands](input-commands.md) | Motion, button and key transitions, actions, held state and clipboard | 20–27 and 30–32 |

## Connection flow

1. **Find an endpoint.** Browse the LAN, scan a QR code or enter an address. Discovery supplies a candidate address only.
2. **Pair an unknown device.** Use `tdp-pair/1` for one proof method and desktop approval. Save the verified device identities and close the pairing connection. Previously paired devices skip this step.
3. **Start a session.** Connect with `tdp/1`, verify both pins and exchange `Hello` and `Ready`. Check the granted features before dispatching commands.
4. **Control the desktop.** Send motion as datagrams. Include the final movement totals with each ordered input so the desktop applies missed motion before executing a click.
5. **End the session.** Release session-owned inputs and discard queued commands. A reconnect starts with a fresh handshake.

## Shared decisions

| Decision | v1 contract |
| --- | --- |
| Discovery | DNS-SD over mDNS, direct QR or manual address |
| Transport | QUIC v1 with TLS 1.3 and DATAGRAM, default UDP port 5480 |
| Trust | Persistent device keys, one-time QR or PIN pairing, desktop approval |
| Session | Multiple trusted phones, one active controller per desktop |
| Encoding | Protocol Buffers, independent of Android and Windows input APIs |
| Delivery | Cumulative motion datagrams, ordered input, separate control and clipboard streams |

No account, relay or internet connection is required. Legacy discovery on UDP 5560 and Win32-shaped JSON on UDP 5559 are incompatible. Never fall back to those listeners, plaintext UDP or TCP on failure.

For implementation, start with the [wire format](session-management.md#wire-format), [permission bits](security.md#features-and-grants) and [close codes](session-management.md#errors-and-closure). Each message table defines its own payload fields.

## Interoperability checks before release

These are acceptance cases for both implementations. They have not been run against a v1 receiver.

| Scenario | Required outcome |
| --- | --- |
| Discovery blocked, reachable manual address | Pairing still verifies the actual device. A spoofed name cannot replace an existing pin. |
| Wrong QR pin, expired QR, incorrect PIN, five failed attempts | No trust or input. No secret sent to a mismatched QR destination. Cooldown applies at the limit. |
| Pairing approved, device address changes | A fresh session succeeds with the original key. A replacement key requires explicit pairing. |
| Missing DATAGRAM support, unknown major, second phone | Reject without downgrade or interrupting the active controller. |
| Split length prefix, concatenated frames, oversized body, duplicate field | Decode valid frames once. Reject invalid frames before dispatch. |
| Lost middle and final motion, reordered click, drag, simultaneous modifier | Apply final totals once in the correct epoch before each transition. |
| Disconnect while holding Ctrl and left button, lost Held, pause, revoke | Release session inputs and ignore stale events after reconnect. |
| Clipboard disabled, permission removed mid-transfer, large transfer during movement | No unauthorized transfer. Input processing remains independent. |

The [Ping fixture](session-management.md#ping-fixture) demonstrates stream framing. The [Motion fixture](input-commands.md#motion-fixture) demonstrates an unprefixed datagram.

**Engineering targets, outside wire compatibility.** On healthy local Wi-Fi, measure RTT under 10 ms, receiver processing under 1 ms and p95 touch-to-injection under 20 ms. Measure end-to-end timing with calibrated clocks or external instrumentation. Test Android API 23 and Windows 10 build 17763 before promising support. Verify library support for mutual certificates, pairing and DATAGRAM on each target. Library selection, OS support and observed latency remain unverified.

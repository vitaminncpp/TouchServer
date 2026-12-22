# Pairing

[TouchDroid Protocol 1.0](protocols.md) · Frozen wire contract

Pairing saves the identities of the phone and desktop. It requires a pairing window opened on the desktop, proof by **one** method and explicit desktop approval. Input becomes available only after a separate [session grant](session-management.md#session-admission).

## Pairing window

A local desktop action opens one five-minute window with a fresh random 16-byte window ID, a random 32-byte QR secret and a uniformly random six-digit decimal PIN. Preserve leading zeros. Use an OS cryptographic random generator. Allow one attempt at a time. A failed proof, abandoned challenge or attempt timeout counts toward a global five-attempt limit per window. After five failures invalidate both credentials and impose a 60-second cooldown before reopening. Also rate-limit handshakes per source. Expiry, dismissal or success invalidates both credentials immediately.

## QR payload

The QR payload is ASCII `touchdroid://pair/v1?host=H&port=P&id=D&window=W&secret=S&expires=T`. H is a percent-encoded IP literal without brackets, P is the decimal UDP port (1–65535), D is the desktop ID, W the window ID, S the QR secret and T the decimal Unix expiry in seconds. D, W and S use unpadded [base64url](https://www.rfc-editor.org/rfc/rfc4648#section-5). Reject missing, duplicate or malformed parameters. The desktop's monotonic expiry is authoritative. Keep this URI inside the scanner and out of logs, browser history and analytics.

The QR field `id` identifies the desktop's [certificate key](security.md#device-identity). The `window` field identifies a single pairing window. The secret is valid only for that window.

## Message registry

All messages below use pairing stream 0. A denotes Android and D denotes desktop. Use the shared [wire format](session-management.md#wire-format) and [pairing transport](security.md#transport).

| Kind | Message | Direction | Body in tag order |
| --- | --- | --- | --- |
| 1 | PairStart | A → D | `name:s, method:u` (1 QR, 2 PIN) |
| 2 | Challenge | D → A | `window:b` (16 bytes) |
| 3 | QrProof | A → D | `secret:b` (32 bytes) |
| 4 | PinShareA | A → D | `pA:b` (65 bytes) |
| 5 | PinShareB | D → A | `pB:b` (65 bytes) |
| 6 | PinConfirmA | A → D | `cA:b` (32 bytes) |
| 7 | PinConfirmB | D → A | `cB:b` (32 bytes) |
| 8 | Paired | D → A | `name:s` (desktop label) |

## Proof and approval

Android opens `tdp-pair/1`, sends PairStart and receives Challenge. Abort if proof exchange takes over 30 seconds or the window closes.

Choose the branch indicated by `PairStart.method`.

- **QR** — Android verifies the desktop certificate pin against D from the QR **before sending any secret** and checks the returned window against W. Send QrProof over that connection only. The desktop compares the secret in constant time.
- **PIN** — Exchange kinds 4, 5, 6, 7 in order using a maintained implementation of [RFC 9382 SPAKE2](https://www.rfc-editor.org/rfc/rfc9382) with mutual key confirmation. Use the profile below. Never send the PIN or a reusable PIN verifier. Each attempt needs a fresh user action on Android.

After successful proof, reserve the window exclusively for this peer. Show its label and fingerprint on the desktop. Require local approval for **both** methods within 60 seconds and before expiry. Denial closes the window. No permissions are granted by a label or by scanning alone.

On approval the desktop saves the presented phone pin and approved permissions, consumes the window and sends Paired. Android saves the verified desktop pin on receipt. Finish the pairing stream gracefully and open a fresh `tdp/1` connection. If completion is lost, allow explicit re-pairing. Re-pairing cannot expand permissions without approval.

| Method | Successful message sequence on stream 0 |
| --- | --- |
| QR | PairStart → Challenge → QrProof → desktop approval → Paired |
| PIN | PairStart → Challenge → PinShareA → PinShareB → PinConfirmA → PinConfirmB → desktop approval → Paired |

Desktop approval is a local action. It has no separate wire message.

## PIN interoperability profile

Use SPAKE2-P256-SHA256-HKDF-HMAC with the RFC's fixed M and N and uncompressed SEC1 points. Role A is Android, role B is desktop. The two RFC identities are the raw phone and desktop certificate IDs respectively, taken locally from this TLS connection.

Associated data is ASCII `tdp-pair/1` followed by the raw window ID. For the RFC password mapping use [scrypt](https://www.rfc-editor.org/rfc/rfc7914) on the six ASCII digits with the window ID as salt, N = 16384, r = 8, p = 1 and 40 output bytes. Interpret as unsigned big-endian and reduce modulo the P-256 subgroup order.

Use the RFC transcript, key schedule and full confirmation tags. Verify each confirmation before continuing. Discard transient pairing keys and secrets. TLS carries session data.

## Failure and retry

If proof fails, do not enroll the peer. Use the [application close codes](session-management.md#errors-and-closure) for authentication failure, busy or cooldown. Pairing connections cannot send a session Stop. Never expose detailed failure reasons to the remote peer.

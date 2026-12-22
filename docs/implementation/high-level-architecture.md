# High-level architecture

[Implementation guide](README.md) · TouchDroid 1.0 · Proposed design

The Windows receiver runs inside the packaged WinUI 3 application in the signed-in user's interactive session. The application owns the receiver for its entire lifetime. Closing the window to the tray leaves the receiver running. Exit stops it. The design needs neither a Windows service nor a separately launched input process.

The Android app selects a desktop, captures user intent and maintains one foreground control session. Each endpoint enforces the [frozen protocol](../specifications/protocol-specification.md). Only Windows authorizes and applies desktop effects.

## Components and trust boundaries

```mermaid
flowchart LR
    subgraph Phone["Android controller"]
        A["Devices and settings"] --> B["Connection coordinator"]
        C["Touchpad and keyboard"] --> E["Gesture and command encoder"]
        B --> F["Client protocol engine"]
        E --> F
        K["Android Keystore"] --- F
    end
    subgraph PC["Windows receiver"]
        D["Discovery publisher"]
        G["QUIC listener and decoder"] --> H["Pairing and session controller"]
        H --> I["Authorized input dispatcher"]
        I --> J["Windows input adapter"]
        H --> L["Clipboard worker"]
        M["WinUI and tray"] <--> H
        N["Trust store and CNG"] --- H
        H --> D
    end
    D -. "DNS-SD service records" .-> B
    F <-->|"QUIC with TLS 1.3"| G
```

The diagram shows logical ownership. Datagrams and streams share one authenticated session connection. Enrollment has its own short-lived connection. Discovery can suggest an address but cannot grant control.

## Module responsibilities

| Module | Owns | Boundary |
| --- | --- | --- |
| Desktop application host | Startup, single receiver instance, window, tray, lock and network notifications | Translates local actions into receiver commands. Publishes snapshots to the UI. |
| Network manager | Eligible interfaces, listener lifetime, firewall observations, DNS-SD registration | Advertises only after a successful bind. Withdraws obsolete records and closes sessions when the network changes. |
| Protocol engine | QUIC connection state, stream framing, envelope validation and typed messages | Rejects invalid channel, direction, size or phase before routing to the application. Exposes no raw socket to the UI. |
| Pairing controller | One local window, proof deadlines, attempt count and approval | Has access to the trust store. Has no input or clipboard interface. |
| Session controller | Peer pin, one controller slot, negotiated features, grant mask, liveness and termination | Owns the decision to admit, suspend or revoke control. No input before Ready. |
| Input dispatcher | Current epoch, final applied totals, fractional remainders, outstanding transitions and hold deadline | Serializes pointer, keyboard and media effects. Only the Windows adapter translates commands to native input. |
| Clipboard worker | One request, size limit, timeout and explicit result | Revalidates access before the OS operation and before returning data. Never blocks motion. |
| Android coordinator | Discovery results, selected peer, authentication, foreground state and retry policy | Exposes current grants to the UI and cancels the old session before switching PCs. |
| Android gesture encoder | Touch interpretation, cumulative motion, ordered operations and Held snapshots | Converts user actions into platform-independent commands. Clears transient state on loss or cancellation. |

## Code boundaries

Keep the existing solution and Android project independently buildable. Introduce a portable C++ protocol library with a versioned schema and golden messages. Initially keep the source with the desktop project and publish a versioned source archive for the Android build. Record the same revision and checksum in both builds. Avoid dependencies on a sibling checkout or a developer's drive path.

| Proposed unit | Responsibility | Dependency rule |
| --- | --- | --- |
| `protocol` | Proto3 schema, generated types, limits, validation, state transitions and binary fixtures | No WinUI, Android, OS input or socket APIs |
| `transport` | QUIC adapter, connection events, timers, socket integration and platform signing callbacks | Emits validated protocol events. Never injects input. |
| `receiver` | Desktop policy, control slot, dispatch, watchdog and cleanup | Uses abstract clock, identity, storage, input and clipboard interfaces for tests |
| `windows` | WinUI host, network profiles, platform keys, persistence, input, tray and clipboard | Supplies concrete Windows adapters |
| `android` | Kotlin UI, discovery, lifecycle, gestures and thin native bridge | Supplies platform signing and networking adapters. Keeps screen objects out of native state. |

These names describe proposed units. They are not yet projects or directories. Keep generated transport types out of view models. The shared library reduces encoder drift, while independent binary fixtures catch errors that a shared encoder and decoder could otherwise accept together.

## Runtime behavior

### Startup and admission

1. Start the tray and local controls. Load the user identity, paired peers, policy and settings. If identity or trust storage is unavailable, fail closed and report the local problem.
2. Determine lock state and network eligibility. Bind UDP on approved interfaces, register the active endpoint and publish the resulting state. Keep local controls responsive if binding fails.
3. Route enrollment and control to separate handlers by ALPN. A verified QR or PIN proof still requires local approval. Persist the accepted peer before returning Paired. Start control using a fresh mutually authenticated connection.
4. Validate Hello and reserve the controller slot atomically. A competing phone receives busy. Create fresh session state, return Ready and expose the effective grant mask. The UI reports Connected only after admission.

### Input and concurrency

Use one owner for transport I/O and timers and one serialized desktop executor for command application. Keep the UI thread, clipboard access, credential storage and pairing work off the input path. Deliver immutable state snapshots to WinUI. Never wait for a window repaint to acknowledge or apply a command.

- **Motion.** Android sends the first sample promptly and coalesces subsequent samples into the latest cumulative totals. On Windows, keep at most the newest pending sample per active epoch. Drop stale, duplicate and future datagrams. Apply differences with widened arithmetic.
- **Transitions.** Preserve stream 2 order. Validate the complete command and its final motion snapshot before applying either. Flush the remaining authorized displacement once before a click, release or other transition. Then advance the epoch. Bound the queue and end the session on sustained overload.
- **Held input.** Use a monotonic deadline independent of UI and network activity. Only a matching Held snapshot renews the watchdog. On expiry, invalidate control and release session-owned inputs even if the phone still answers Ping.
- **Clipboard.** Execute requests independently on stream 4. Tag each job with its local session generation. A late completion from an earlier session cannot deliver data to a new controller. Wait for a successful write result before a dependent paste.

For exact units and timing, use the [motion rules](../protocols/input-commands.md#motion-and-ordering) and [timers](../specifications/protocol-specification.md#timers-and-limits).

### Local stop and recovery

Treat pause, lock, revocation and permission changes as high-priority local actions. Invalidate the active session generation before processing additional queued work. Serialize this decision with the final permission check at each OS effect. Cancel pending motion, reject stale callbacks, release owned inputs, then close the connection and publish status. Do not wait for peer acknowledgment. An in-flight OS call may already have taken effect.

| Event | Retained state | Next action |
| --- | --- | --- |
| Window closes in tray mode | Current receiver and session | Continue control and retain tray commands |
| Disconnect or phone backgrounds | Paired identities and settings | Fresh admission before further input |
| Pause or desktop lock | Saved trust and settings | Close enrollment and control. Resume only when locally eligible. |
| Forget phone | Other peers and their grants | Require explicit enrollment for that phone |
| Network changes | Saved pins, no pending commands | Re-evaluate interfaces, rediscover and verify the original key |
| Exit | Persisted data only | Withdraw records, close listener, stop workers and remove tray icon |

Persist public peer pins, labels, grants and local preferences separately from OS-managed private keys. Keep pairing material, counters, clipboard payloads, held state and session handles volatile. Limit diagnostics to state transitions, local reason codes, queue depth, drop counts and timing. Follow [POL-03](../specifications/product-specification.md#permissions) for redaction.

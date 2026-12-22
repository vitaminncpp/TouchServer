# TouchDroid 1.0 specifications

**Baseline 1.0 · Frozen 22 December 2026 · Android controller and Windows receiver**

The freeze defines the product to build and the communication format both applications must implement. Implementation, interoperability and performance remain unverified.

| Document | Authority |
| --- | --- |
| [Product specification](product-specification.md) | User-visible behavior, platform targets, settings, permissions and scope |
| [Communication protocol specification](protocol-specification.md) | Selected standards, message registry, delivery requirements and deadlines |
| [Acceptance criteria](acceptance-criteria.md) | Qualification procedures and evidence required for release |
| [TouchDroid Protocol 1.0](../protocols/protocols.md) | Incorporated wire definitions, field semantics, pairing profile, error codes and binary fixtures |
| [Baseline checksums](baseline.sha256) | Content identifiers for the four specification documents and six incorporated protocol documents |

## Interpretation

SHALL and SHALL NOT identify mandatory requirements and prohibitions. SHOULD identifies a recommendation. MAY identifies an option. A performance objective is a measurement target. Examples and visual mockups are informative.

The product specification governs first-party behavior. The incorporated protocol definitions govern byte-level interoperability. The communication specification identifies the precise profile used by the product. Acceptance cases verify these requirements without changing them. If two normative documents disagree, record the discrepancy and reconcile it in a versioned revision before claiming conformance.

## Decisions settled in this baseline

| Topic | Decision |
| --- | --- |
| Feature scope | Both first-party apps implement all seven capabilities. The wire protocol permits a smaller peer supporting pointer and buttons. |
| Application traffic | QUIC over UDP 5480 by default. mDNS uses UDP 5353. The TCP label in the desktop mockups does not authorize a TCP listener. |
| Approval and privacy | The user opens pairing and approves the phone on the desktop. Direct clipboard read and write have separate grants, both initially off. |
| Receiver lifecycle | The receiver runs in the signed-in user's session. Launch at sign-in is opt-in. Closing to the tray is initially enabled. Smoothing is initially disabled. |
| Input safety | Backgrounding the controller ends control. Lock, revocation and permission changes require fresh admission. |
| Performance reporting | Use median RTT and 95th-percentile processing and touch-to-injection measurements. Platform support requires qualification. |

The [light](../design/touchdroid_desktop_overview_winui_3.html) and [dark](../design/touchdroid_desktop_overview_dark_winui_3.html) desktop mockups illustrate the interface. Example addresses, connection status and toggle positions do not override the requirements.

## Revision control

Keep requirement IDs stable. Record changes with their rationale, affected IDs, compatibility impact and updated acceptance cases. Do not silently replace a frozen requirement. Issue a revised baseline and retain the prior revision in version history. An incompatible wire change requires a new major ALPN. Compatible additions require negotiated support. Never reuse message kinds, tags or feature bits.

The checksum manifest uses paths relative to this directory. Compute SHA-256 over UTF-8 text after normalizing CRLF and CR line endings to LF. Preserve all other bytes, including the final newline. The manifest excludes itself. A mismatch identifies changed source text and requires review before treating it as this baseline.

# TouchDroid implementation guide

**Design draft · Targets the [frozen 1.0 specifications](../specifications/README.md)**

Build one Windows receiver per signed-in user and a foreground Android controller. Share the protocol implementation between them. Keep device discovery, operating system credentials, user interfaces and input injection behind platform-specific interfaces.

| Read first | What it covers |
| --- | --- |
| [Desktop implementation plan](desktop-implementation-plan.md) | Windows phase checklists, dependencies, subtasks and completion evidence |
| [Phase 01 build and test record](phase-01-build.md) | Prerequisites, build commands, adapter ownership and local verification evidence |
| [Phase 02.1 transport qualification](phase-02-transport.md) | Windows QUIC and TLS test commands, dependency pins, results and unverified targets |
| [Phase 02.2 enrollment and serialization](phase-02-enrollment.md) | PIN provider, QR scan cards, protobuf version pair and Windows results |
| [Phase 03 desktop codec report](phase-03-codec.md) | Shared source revision, binary fixtures, consumer build and AC-06 results |
| [Phase 04 host test record](phase-04-host.md) | WinUI simulation, session protection, tray, startup and test commands |
| [Phase 05 Windows profiles](phase-05-profiles.md) | Signing identity, protected peers, restart checks and the outstanding two-user test |
| [Phase 06 private networking](phase-06-network.md) | QUIC listener, DNS-SD, Copy IP and the outstanding phone and private LAN checks |
| [Phase 07 QR and PIN enrollment](phase-07-pairing.md) | Pairing window, `td_pin` SPAKE2-P256 staticlib, QR bitmap, approval UI and loopback QUIC tests |
| [Phase 08 session management](phase-08-sessions.md) | Single-controller admission, effective grants, heartbeats, local termination and x64 Debug results |
| [Phase 09 input ordering and recovery](phase-09-input.md) | Input worker, negotiated permissions, queue limits, one-second hold watchdog and recording adapter results |
| [Phase 10 Windows input](phase-10-windows-input.md) | Native adapter, input safety regressions, x64 results and outstanding physical-device checks |
| [Phase 11 independent clipboard transfers](phase-11-clipboard.md) | Stream 4 clipboard worker, Win32 adapter, x64 test results and remaining AC-14 checks |
| [Phase 12 WinUI and recovery](phase-12-winui.md) | Live UI, local controls, failure recovery, accessibility, packaged regression tests and physical-device evidence |
| [High-level architecture](high-level-architecture.md) | Component diagram, proposed modules, ownership, concurrency, admission, dispatch and teardown |
| [Technology stack, APIs and libraries](technology-stack.md) | Current project settings, proposed Windows and Android APIs, third-party candidates and compatibility risks |
| [Product requirements](../specifications/product-specification.md) | Required behavior and permissions for both apps |
| [Wire specification](../specifications/protocol-specification.md) | Protocol selection, messages, timers and failure semantics |
| [Acceptance criteria](../specifications/acceptance-criteria.md) | Evidence required before release |

## Current project state

The [desktop solution](../../TouchDroid.slnx) contains the WinUI application and MSIX packaging project. [App startup](../../TouchDroid/TouchDroid/App.xaml.cpp) redirects repeat activations to the [WinUI host](../../TouchDroid/TouchDroid/MainWindow.xaml). The [network worker](../../native/windows/src/network.cpp) binds QUIC on one eligible private interface and registers DNS-SD. Ordinary packages use the live receiver. The opt-in Debug host fixture uses a separate package identity with no listener. The [Windows profile](../../native/windows/include/touchdroid/profile.hpp) supplies a persistent signing identity and protected peer records. The [portable codec](../../native/protocol/README.md), [Rust SPAKE2-P256 PIN provider](../../native/pin/src/lib.rs) and Nayuki QR renderer are linked into the [network worker](../../native/windows/src/network.cpp) for `tdp-pair/1` enrollment over stream 0 with local approval and WinUI QR/PIN display. The [Phase 08 session controller](phase-08-sessions.md) handles `tdp/1` Hello and Ready. The [Windows input adapter](phase-10-windows-input.md) and [independent clipboard transfers](phase-11-clipboard.md) are linked into [DesktopNetwork.cpp](../../TouchDroid/TouchDroid/DesktopNetwork.cpp). The desktop advertises `feature_all` (127) and defaults new grants to 31. Automated x64 checks passed. Controlled Windows and physical-phone checks remain open. The default two-argument listener keeps `implemented_features = 0` for simulation and isolated tests. The original TouchServer repository remains a behavioral reference. Do not ship its legacy listener alongside v1.

## Implementation sequence

Start with a small Android-to-Windows connection test using a recording input adapter. Prove the transport, certificate handling and protocol boundary before enabling any desktop effects. The steps below identify when each capability becomes testable. Full acceptance runs against the integrated release builds.

| Step | Deliverable | Evidence to proceed |
| --- | --- | --- |
| 1. Qualify native dependencies | Build the candidate QUIC and TLS stack on both target families. Evaluate a compatible PIN provider in parallel with the transport work. | A physical phone and desktop authenticate with OS-held test keys and exchange stream data and a datagram. Verify rejected pins, incompatible peers and the minimum OS targets. Record library versions and remaining platform gaps. |
| 2. Establish the wire contract | Define the proto3 schema, strict validation, state machines, fake clock and recording adapter. | All 24 messages round-trip. The independent Ping and Motion fixtures and malformed frames satisfy AC-06. |
| 3. Connect and enroll | Add the Windows application host, private-interface listener, discovery, paired-device storage, manual entry, QR and PIN paths. | AC-02 through AC-05 cover the discovery and identity paths. Pairing connections cannot reach an input adapter. |
| 4. Admit and revoke | Add the single controller slot, grant enforcement, connection status, local controls, liveness and reconnect behavior. | AC-07, AC-08 and AC-10 pass against the recording adapter, including loss during a held input. |
| 5. Apply input | Connect Android gestures and the Windows input adapter. Add keyboard, media and clipboard behind their own permissions. | AC-11 through AC-14 pass on real devices. Repeat lock, pause, disconnect and revocation checks against the native adapter. |
| 6. Qualify the release | Complete tray, startup, packaging, diagnostics and the full platform matrix. | Run AC-01 through AC-15, including persisted settings and measured latency. Report blocked configurations separately. |

## Open implementation decisions

- **Transport and signing.** The Windows preview links ngtcp2 with BoringSSL. Confirm mutual TLS with Android Keystore and Windows CNG keys, QUIC DATAGRAM and all minimum OS and architecture targets before selecting versions.
- **PIN provider.** Pakery 0.6.2 passed the [Windows host profile checks](phase-02-enrollment.md#pin-provider). Application binding and Android interoperability remain open. Both QR and PIN enrollment are required for release.
- **Distribution.** The [1.0.0 protocol archive](phase-03-codec.md#revision-and-distribution) passed an independent Windows consumer build. Verify the same checksum and run the fixtures in Android before integrating the shared library.

Implementation choices can change within the frozen requirements. A missing library capability does not authorize lowering authentication requirements, dropping a platform silently or changing the wire protocol.

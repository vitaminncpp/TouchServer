# TouchDroid implementation guide

**Design draft · Targets the [frozen 1.0 specifications](../specifications/README.md)**

Build one Windows receiver per signed-in user and a foreground Android controller. Share the protocol implementation between them. Keep device discovery, operating system credentials, user interfaces and input injection behind platform-specific interfaces.

| Read first | What it covers |
| --- | --- |
| [Desktop implementation plan](desktop-implementation-plan.md) | Windows phase checklists, dependencies, subtasks and completion evidence |
| [Phase 01 build and test record](phase-01-build.md) | Prerequisites, build commands, adapter ownership and local verification evidence |
| [High-level architecture](high-level-architecture.md) | Component diagram, proposed modules, ownership, concurrency, admission, dispatch and teardown |
| [Technology stack, APIs and libraries](technology-stack.md) | Current project settings, proposed Windows and Android APIs, third-party candidates and compatibility risks |
| [Product requirements](../specifications/product-specification.md) | Required behavior and permissions for both apps |
| [Wire specification](../specifications/protocol-specification.md) | Protocol selection, messages, timers and failure semantics |
| [Acceptance criteria](../specifications/acceptance-criteria.md) | Evidence required before release |

## Current project state

The [desktop solution](../../TouchDroid.slnx) contains the WinUI application and MSIX packaging project. [App startup](../../TouchDroid/TouchDroid/App.xaml.cpp) activates an [empty main window](../../TouchDroid/TouchDroid/MainWindow.xaml). The application host, receiver and protocol library below are proposed work. The original TouchServer repository remains a behavioral reference. Do not ship its legacy listener alongside v1.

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

- **Transport and signing.** The first candidate is ngtcp2 with BoringSSL. Confirm mutual TLS with Android Keystore and Windows CNG keys, QUIC DATAGRAM and all minimum OS and architecture targets before selecting versions.
- **PIN provider.** A maintained implementation of the precise [SPAKE2 profile](../protocols/pairing.md#pin-interoperability-profile) remains unqualified. Both QR and PIN enrollment are required for release.
- **Distribution.** The proposed C++ core needs reproducible packaging for the two project trees. Validate the native build, artifact provenance and independent fixture tests before introducing a release dependency.

Implementation choices can change within the frozen requirements. A missing library capability does not authorize lowering authentication requirements, dropping a platform silently or changing the wire protocol.

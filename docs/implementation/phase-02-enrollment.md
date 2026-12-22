# Phase 02.2 enrollment and serialization

[Desktop plan](desktop-implementation-plan.md#phase-02-qualify-dependencies-before-committing-to-the-stack) · [Qualification project](../../tests/qualification/CMakeLists.txt) · [Build script](../../tools/build-desktop.ps1)

## Decisions

| Area | Windows result | Remaining work |
| --- | --- | --- |
| Protobuf | Select **protoc 37.1 and C++ lite 7.37.1** from the same release for Phase 03. Explicit presence and inspection of raw tags passed. | The [Phase 03 codec](phase-03-codec.md) now uses this version pair. |
| PIN | **Pakery 0.6.2** passed the P-256 profile and independent RFC confirmation checks on the x64 Rust host. Keep it as a candidate. | Qualify the Rust binding, packaging, supported targets and Android peer before application adoption. |
| QR | **Nayuki 1.8.0** rendered eight cards that **ZXing Core 3.6.0** read offline on the desktop. | Scan the same cards with a physical Android camera while offline. No Android peer appeared in the local ADB inventory. |

These are isolated development tests. The WinUI app, packaging and default build have no new dependencies. No live pairing window, user credentials or desktop input were involved.

## Reproduce

Use the [Phase 01 build prerequisites](phase-01-build.md#prerequisites), a JDK with `JAVA_HOME` set, and a Rust MSVC toolchain with Cargo. Run sequentially from the solution directory. The host must be able to run the Windows x64 protoc executable.

```powershell
./tools/build-desktop.ps1 -Job Qualification -Platform x64 -Configuration Release -RequireExecution -SaveTestCards
./tools/build-desktop.ps1 -Job Qualification -Platform x86 -Configuration Release -RequireExecution
./tools/build-desktop.ps1 -Job Qualification -Platform ARM64 -Configuration Release
```

Only the explicit Qualification job builds these probes. First use downloads the pinned archives and Cargo dependencies. For an offline run, populate `artifacts/qualification/` with the five files below, run `cargo fetch --locked --manifest-path tests/qualification/Cargo.toml` while connected and set `$env:CARGO_NET_OFFLINE='true'` for the test run. CMake reuses archives that match the required SHA-256. The renderer and reader communicate through a local pipe. The scanner uses no network service.

The C++ executables target the chosen architecture. The JDK scanner and separate Rust tests always run on the build host. Set `-RequireExecution` on native ARM64 to reject skipped CTest execution. Logs live in `artifacts/<platform>-Release/qualification-*.log` and `pin-host.log`.

## Local evidence

22–23 December 2026 · desktop base `14191ed` plus this change · Windows 10 build 19045 x64 · MSVC 19.52.37032 · Windows SDK 10.0.26100.0 · CMake 4.3.1-msvc1 · JDK 25.0.1 · Cargo 1.99.1. Release builds used C++17 and static libraries. The executable columns record SHA-256 prefixes. Each PE machine type matched its target.

| Target | Protobuf | QR | td_presence | td_qr |
| --- | --- | --- | --- | --- |
| x64 | 3/3 passed | 8/8 passed | `33ccf7bba8997882` | `7fc0ef14b636b135` |
| x86 under Windows compatibility | 3/3 passed | 8/8 passed | `971245f76902c01b` | `74eddfdd5ba6200d` |
| ARM64 | Cross-built | Cross-built | `560476772427a527` | `a43de8af29542540` |

The x64 host PIN suite passed 3/3. Its repeated runs during x86 and ARM64 jobs provide no additional target coverage. The x64 native suite passed 7/7 and the transport suite passed 8/8.

### Serialization

The original two-message probe now uses the [shared schema](../../native/protocol/touchdroid_v1.proto) with proto3 optional fields. The [C++ tests](../../tests/qualification/wire.cpp) verify the generator version at configuration and the runtime version at compilation. The first consumer compile failed with C1083 because generated code includes `utf8_validity.h`. Linking the bundled `utf8_validity` target explicitly fixed the include path.

An absent field remained distinguishable from a present zero or empty byte string. The [Ping fixture](../protocols/session-management.md#ping-fixture) and a reordered version with an unknown field both gave nonce 1. The tag reader rejected duplicate kind, body and nonce fields, a wrong wire type, missing body and truncation. The generated parser alone kept the last duplicate nonce. The probe only covers varint and length-delimited fields in these fixtures.

### PIN provider

The [PIN tests](../../tests/qualification/profile.rs) use the published [Pakery provider](https://docs.rs/pakery-spake2/0.6.2/pakery_spake2/) and its P-256 suite. The transport candidate's [BoringSSL SPAKE2 API](https://github.com/google/boringssl/blob/ed9209cff8b5a2fbc6c10050f29b3355048bda85/include/openssl/curve25519.h) caps shares at 32 bytes. The [TouchDroid profile](../protocols/pairing.md#pin-interoperability-profile) requires 65-byte uncompressed shares.

- The first [RFC 9382 Appendix B vector](https://www.rfc-editor.org/rfc/rfc9382#appendix-B) matched both shares and both 32-byte confirmations. Only this published vector enables deterministic scalar inputs in the test code.
- Independent Python `hashlib.scrypt` and unsigned big-endian reduction fixtures matched the six-digit synthetic input with leading zeros. The mapping used the 16-byte window as salt, N 16384, r 8, p 1 and 40 output bytes, left-padded for Pakery's 64-byte reduction API.
- The separate TouchDroid test used fresh provider shares, phone then desktop IDs, and `tdp-pair/1` followed by the raw window as associated data. Both confirmations passed in order. A changed PIN, swapped IDs and changed associated data prevented acceptance. Both verifiers rejected changed and truncated tags.

The published vector checks the provider independently. Both sides of the TouchDroid-specific run use Pakery. The test-only deterministic API must remain outside any product binding. Enforce the 65-byte uncompressed form before passing incoming shares to the provider.

### QR cards and outstanding camera test

The [C++ renderer](../../tests/qualification/qr.cpp) uses medium error correction, four pixels per module, a four-module white quiet zone and separate light and dark surrounds. The [Java scanner](../../tests/qualification/Scan.java) builds the expected URI independently and compares the entire decoded text in memory. All cases use port 65535, a ten-digit expiry, unpadded base64url fields and synthetic data.

| Host form | Literal characters | URI bytes | Square width |
| --- | --- | --- | --- |
| IPv4 | 15 | 199 | 284 px |
| Expanded IPv6 | 39 | 237 | 300 px |
| IPv6 with dotted IPv4 suffix | 45 | 241 | 300 px |
| Link-local IPv6 | 7 | 195 | 284 px |

With `-SaveTestCards` the x64 run writes eight synthetic PNGs to `artifacts/e-x64/cards/`. Display each at its original size and scan with the offline in-app phone reader. Compare against the same fixture values, recording only card name, phone model, app revision and pass or fail. Do not open the URI in a browser or attempt enrollment. Record optical failures by address and theme. Desktop decoding alone cannot close this check.

## Pinned inputs

The desktop maintainers own the [CMake pins](../../tests/qualification/CMakeLists.txt) and [Cargo lockfile](../../tests/qualification/Cargo.lock). Rerun qualification when updating them. Keep the protobuf generator and runtime together. Abseil follows the version in that release's dependency manifest.

| Cache file and source | License | SHA-256 |
| --- | --- | --- |
| [protobuf.tar.gz](https://github.com/protocolbuffers/protobuf/tree/v37.1) | BSD-3-Clause, bundled utf8_range MIT | `8925a1372fbf57fdacf5968eb957f8f0812b25bbe4a683021cee06ce1073fad7` |
| [protoc.zip](https://github.com/protocolbuffers/protobuf/releases/tag/v37.1) | BSD-3-Clause | `45c8ba4bd45cee831504da9a1bd410e5c50e3a48bf658553de5586071e7640c0` |
| [abseil.tar.gz](https://github.com/abseil/abseil-cpp/tree/20250814.1) | Apache-2.0 | `1692f77d1739bacf3f94337188b78583cf09bab7e420d2dc6c5605a4f86785a1` |
| [qr.tar.gz](https://github.com/nayuki/QR-Code-generator/tree/v1.8.0) | MIT | `2ec0a4d33d6f521c942eeaf473d42d5fe139abcfa57d2beffe10c5cf7d34ae60` |
| [zxing.jar](https://repo.maven.apache.org/maven2/com/google/zxing/core/3.6.0/) | Apache-2.0 | `79f35eddfe9d72b3a0c84324a712d6fd4c14263e34cff15cb2ab1f3fad6e5392` |

[Pakery](https://github.com/djx-y-z/pakery) core, crypto and SPAKE2 0.6.2 and [scrypt 0.11.0](https://crates.io/crates/scrypt/0.11.0) use MIT or Apache-2.0. Cargo verifies their package checksums from the lockfile. The [development manifest](../../tests/qualification/Cargo.toml) enables P-256 and balanced SPAKE2.

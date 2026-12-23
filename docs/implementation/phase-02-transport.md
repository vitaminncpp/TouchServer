# Phase 02.1 Windows transport qualification

[Desktop plan](desktop-implementation-plan.md#phase-02-qualify-dependencies-before-committing-to-the-stack) · [Probe source](../../tests/quic/probe.cpp) · [CNG fixture](../../tests/quic/identity.cpp)

**Decision — keep evaluating ngtcp2 with BoringSSL.** The two Windows endpoints can complete fresh, mutually authenticated QUIC v1 handshakes over IPv4 loopback and exchange the required transport payloads. Android Keystore interoperability, Windows build 17763 and native ARM64 execution remain open. Phase 02 ran outside the app. The [Phase 06 Windows preview](phase-06-network.md) now links these pinned libraries.

## Reproduce

Use the [Phase 01 tools](phase-01-build.md#prerequisites) and PowerShell 7 from the solution directory. Run the targets sequentially. On an ARM64 machine add `-RequireExecution` to the last command.

```powershell
./tools/build-desktop.ps1 -Job Transport -Platform x64 -Configuration Release -RequireExecution
./tools/build-desktop.ps1 -Job Transport -Platform x86 -Configuration Release -RequireExecution
./tools/build-desktop.ps1 -Job Transport -Platform ARM64 -Configuration Release
```

The Transport job enables the [original probes](../../tests/quic/CMakeLists.txt) and the Phase 06 listener tests in the [Windows build](../../native/windows/CMakeLists.txt). The first configure downloads both archives from GitHub and verifies SHA-256 before extraction. For offline setup put matching `ngtcp2.tar.gz` and `boringssl.tar.gz` in `artifacts/qualification/`. Build trees are under `artifacts/listener-<architecture>` with Win32 for x86. Local logs are in `artifacts/<platform>-Release/quic-*.log`.

| Source | License | Archive SHA-256 |
| --- | --- | --- |
| [ngtcp2 v1.27.0](https://github.com/ngtcp2/ngtcp2/tree/v1.27.0) | [MIT](https://github.com/ngtcp2/ngtcp2/blob/v1.27.0/COPYING) | `d06512282a247c4cceff43e0ccd97f1c911e972ca2da1686461834a2662d6141` |
| [BoringSSL ed9209cff8b5a2fbc6c10050f29b3355048bda85](https://github.com/google/boringssl/tree/ed9209cff8b5a2fbc6c10050f29b3355048bda85) | [Apache 2.0 and support code notices](https://github.com/google/boringssl/blob/ed9209cff8b5a2fbc6c10050f29b3355048bda85/LICENSE) | `046965cfd80e906a0fdb0226570ecd59432b75e8db82ccd91e93eb169bbd9fe8` |

The desktop transport maintainer should update the pins together using the [ngtcp2 workflow](https://github.com/ngtcp2/ngtcp2/blob/v1.27.0/.github/workflows/build.yml) and rerun the matrix. Both libraries build statically with C11 and C++17. The probe requires CMake 3.28 or newer and the script uses the Visual Studio 18 2026 generator. The build enables only the ngtcp2 library and BoringSSL backend, disables upstream tests and sets `OPENSSL_NO_ASM=ON` to avoid a NASM dependency. Assembly-enabled builds and performance remain untested.

## Local evidence

22 December 2026 · desktop baseline `14191ed` plus this change · Windows 10 build 19045 x64 · MSVC 19.52.37032 · SDK 10.0.26100.0 · CMake 4.3.1-msvc1. Both endpoints run in the same test executable. No phone participated.

| Release target | Build | CTest | Probe executable SHA-256 prefix |
| --- | --- | --- | --- |
| x64 | Passed | 8/8 passed | `9d4e8c1560cd46c4` |
| x86 | Passed | 8/8 passed under Windows x86 compatibility | `36cb0c3605918492` |
| ARM64 | Cross-built | Pending ARM64 host | `92655f6d303abac6` |

The initial x86 compile rejected generic integer pointers for CNG handles (C2664). Using the SDK handle types fixed it. The existing x64 Release native suite also passed 7/7.

| CTest case | Expected and observed on x64 and x86 |
| --- | --- |
| `pair` | Two fresh TLS 1.3 handshakes with `tdp-pair/1`, no DATAGRAM requirement, bidirectional stream 0 only. |
| `control` | Two fresh handshakes with `tdp/1`, desktop receive limit 260, bidirectional streams 0 and 4, client-to-server stream 2 and the exact unprefixed [Motion fixture](../protocols/input-commands.md#motion-fixture). |
| `missing-cert` | Server TLS alert `certificate_required` for a client without a certificate. |
| `desktop-pin`, `peer-pin` | The side configured with the wrong SPKI pin detected the mismatch and rejected the certificate. |
| `version` | Server TLS alert `no_application_protocol` for `tdp/2`. |
| `no-datagram`, `small-datagram` | The client read the negotiated desktop receive limit of 0 or 259 and rejected control before sending any stream data. |

Both peers use anonymous, non-exportable CNG P-256 keys. Windows encodes and hashes each local SPKI independently of BoringSSL's peer leaf parser. Each successful handshake requires external signing, certificate and pin verification, the expected ALPN, no session reuse and no accepted early data. Reconnects reuse contexts and identities with new sockets and connection IDs.

## Remaining checks

- Repeat with a physical Android client using its platform signing key, including changed pins and missing certificates. The Windows pairing fixture uses prearranged pins. It does not implement provisional trust, proof or approval.
- Run on Windows build 17763 and native ARM64. Record results before adopting the pair. Test network loss, backpressure and expiry under load separately.
- The streams carry single-byte markers. Exercise framed messages and admission in later phases. The probe binds ephemeral loopback ports only and has no discovery, desktop input or clipboard adapter.

# Phase 03 desktop codec report

[Implementation plan](desktop-implementation-plan.md#phase-03-implement-the-portable-protocol-boundary) · [AC-06 binary checks](../specifications/acceptance-criteria.md#binary-checks) · [Library contract](../../native/protocol/README.md)

**The Windows codec portion of AC-06 passed.** The desktop and simulated Android sender ran in one test process. Android execution, live transport integration and the Phase 09 ordering checks remain separate.

## Revision and distribution

The first shared revision is `touchdroid-wire-1.0.0`. Build it from the desktop source root with Python 3 and [package-protocol.py](../../tools/package-protocol.py).

```powershell
python tools/package-protocol.py
Get-FileHash -Algorithm SHA256 artifacts/protocol/touchdroid-wire-1.0.0.zip
```

Two consecutive packaging runs produced the same 83,154-byte ZIP. SHA-256 values for the tested revision follow.

| Input | SHA-256 |
| --- | --- |
| Source archive | `1e5286576819fcd18de67ad36ae084eaa6ed21f6f61affa0266186f7d09a00ce` |
| [Proto3 schema](../../native/protocol/touchdroid_v1.proto) | `5b9f4adc8d402dbb6c4d0948585532e7b5fd91a4ba6d6fccbb14bc8385304aca` |
| [Fixtures and tests](../../native/protocol/tests/codec_tests.cpp) | `158181fc46c12f020fa7746779470fa138f7909e47900125e51c1755feb2bc14` |

The archive root contains CMakeLists.txt, dependencies.cmake, touchdroid_v1.proto, README.md and LICENSE. Public headers and the registry are under `include/touchdroid`, codec source under `src` and tests under `tests`. The packager normalizes newlines and fixes timestamps and file modes. It writes an adjacent checksum file. The build regenerates messages with host protoc 37.1 and uses the [pinned lite runtime and Abseil](../../native/protocol/dependencies.cmake). Generated files, downloaded libraries and signing material stay outside the ZIP.

For the independent consumer check, a separate CMake project used an isolated build tree with prebuilt pinned dependencies. The source tree held the extracted ZIP contents and a small consumer project. There was no reference to the desktop solution or a sibling project. The consumer enabled `TD_PROTOCOL_TESTS`, added the extracted directory with `add_subdirectory` and linked only `touchdroid::wire`. It encoded Ping with nonce 1 and compared the complete ten bytes with the published fixture. All seven tests passed, including the six library suites.

## Windows build and verification

23 December 2026 · desktop base `14191ed` plus this change · Windows 10 build 19045 x64 · MSVC 19.52.37032 · Windows SDK 10.0.26100.0 · CMake 4.3.1-msvc1 · C++17 Release. Run sequentially with the [desktop build script](../../tools/build-desktop.ps1). The Protocol job uses the same CMake build directory as Qualification and does not require Java or Cargo.

```powershell
./tools/build-desktop.ps1 -Job Protocol -Configuration Release -Platform x64 -RequireExecution
./tools/build-desktop.ps1 -Job Protocol -Configuration Release -Platform x86 -RequireExecution
./tools/build-desktop.ps1 -Job Protocol -Configuration Release -Platform ARM64
```

| Target | CTest | PE machine | Test executable SHA-256 prefix |
| --- | --- | --- | --- |
| x64 | 6/6 passed | 8664 | `725c1d1565db7f42` |
| x86 under Windows compatibility | 6/6 passed | 014c | `69465cb7ec840436` |
| ARM64 | Cross-built only | aa64 | `52ad0e1a2e3b641e` |

The x64 qualification suite passed 11/11 with the shared schema. The Rust PIN host suite passed 3/3 and the native receiver suite passed 7/7. The initial unknown-field fixture used assigned Motion tags and correctly failed. Moving the extra fields to tags 8–12 and recompiling both executable targets resolved the fixture error.

## Expected and observed behavior

| CTest suite | Passing checks |
| --- | --- |
| wire.fixtures | The independent [Ping](../protocols/session-management.md#ping-fixture) and [Motion](../protocols/input-commands.md#motion-fixture) bytes and reordered equivalents decode with the expected values, including both explicit zero scroll fields. |
| wire.registry | All 24 assigned kinds match the [registry](../../native/protocol/include/touchdroid/registry.inc). Canonical round-trips preserve the bytes in all 27 legal directions. Wrong channels, disallowed stages, reversed one-way traffic and unknown stream IDs fail. |
| wire.framing | Every split of the Ping prefix and body, concatenated frames, a trailing partial prefix, caller-controlled state changes, early stream opening and unexpected end behave as specified. A failed reader cannot deliver later frames. |
| wire.bounds | Zero and excessive lengths fail. Exact envelope maxima pass for streams 0, 2 and 4 and Motion. Field tests distinguish names, literal text, clipboard text and fixed-length credentials from envelope limits. |
| wire.malformed | Missing and repeated known fields, duplicate embedded Motion fields, wire type mismatches, integer overflow, truncation, malformed UTF-8, bad groups and unknown kinds fail. Well-formed extra fields survive validation. Invalid datagrams return an empty drop event. |
| wire.values | Version and required feature incompatibility use code 1. Other invalid reliable messages use code 6. Checks cover grants, IDs, enum ranges, HID and held ordering, sequence-zero totals, clipboard correlation and result text. |

The [codec](../../native/protocol/src/codec.cpp) emits typed events without invoking transport, UI, clipboard or input adapters. The connection owner must apply close events, reject repeated datagram abuse and supply the current proof or session step. Certificate and proof verification, authorization, grant changes, input history, held-state reconciliation and clipboard sequencing remain with the integration phases. AC-06 binary check 5 needs Phase 09. A physical Android consumer still needs to run checks 1–4 using this same revision.

# Phase 01 build and test record

[Desktop checklist](desktop-implementation-plan.md#phase-01-establish-the-windows-build-and-test-harness) · Windows receiver

## Prerequisites

| Component | Baseline |
| --- | --- |
| Visual Studio | Visual Studio 2026 Community 18.13.12514.329 with MSBuild 18.13.2, C++ desktop workload, Windows App SDK C++ and MSIX packaging tools including DesktopBridge targets. Use the full Visual Studio MSBuild for the [solution](../../TouchDroid.slnx). |
| Compiler | MSVC 14.52.37025, v145 C++20 for the WinUI app, including x64, x86 and ARM64 build tools. The [app project](../../TouchDroid/TouchDroid/TouchDroid.vcxproj) also defines a v143 C++17 path for earlier Visual Studio versions, unverified here. |
| Windows SDK | Install 10.0.26100.0 as targeted by the [packaging project](../../TouchDroid/TouchDroid%20%28Package%29/TouchDroid%20%28Package%29.wapproj). The app and package target a minimum OS build of 17763. |
| NuGet | Use MSBuild-integrated restore with RestorePackagesConfig enabled for the native app and PackageReference for packaging. Restore the exact [native package list](../../TouchDroid/TouchDroid/packages.config), including Windows App SDK 2.7.2, C++/WinRT 3.1.261203.4, WIL 1.0.260126.7, SDK BuildTools 10.0.28000.3231 and MSIX BuildTools 1.7.251221100. |
| Development deployment | The packaging project points to TouchDroid.vcxproj and disables package signing. Use the generated AppX layout on a development-enabled Windows host with matching Windows App Runtime 2 and VCLibs framework dependencies. No signing key belongs in source. |
| Portable tests | Use the Visual Studio bundled CMake and CTest (4.3.1-msvc1 here) with the Visual Studio 18 2026 generator. The system CMake 4.0.3 on this host lacks that generator. |

## Repeat a build

From the folder containing TouchDroid.slnx, use PowerShell 7 and [build-desktop.ps1](../../tools/build-desktop.ps1).

```powershell
./tools/build-desktop.ps1 -Platform x64 -Configuration Debug
./tools/build-desktop.ps1 -Job Native -Platform x86 -Configuration Release -RequireExecution
./tools/build-desktop.ps1 -Job Package -Platform ARM64 -Configuration Release
```

- The default job runs native tests and builds the unsigned MSIX. Use Native for headless testing or Package for the WinUI solution alone. No job registers packages, starts the app or communicates with a phone.
- The script locates Visual Studio 2026 through vswhere. Pass `-Fresh` to reset a stale CMake configuration. On an x64 host the ARM64 native job cross-compiles only. Use `-RequireExecution` to reject a skipped run.
- Restore uses the configured NuGet sources. For an offline build, supply `-RestoreConfigFile` with a local NuGet.Config containing a package source for the pinned archives. Keep machine-specific source paths out of the project.
- Run package builds sequentially within a given source tree. Both the app and MSIX project can request the same XAML generation and compilation. The script uses one MSBuild node. Isolate concurrent builds in separate checkouts.
- MSIX files appear under `TouchDroid/TouchDroid (Package)/AppPackages`. CMake output, raw local logs and a limited diagnostics report go under `artifacts/<platform>-<configuration>`. Keep raw logs local.
- The [desktop workflow](../../.github/workflows/desktop.yml) uses separate runners for each configuration with an ARM64 runner for ARM64 test execution. Only the stage, target, exit status and selected diagnostic codes are retained for failed jobs, for seven days. The workflow was parsed locally. No hosted job was dispatched.

## Ownership and shutdown

| Resource | Owner | Lifetime and cleanup |
| --- | --- | --- |
| [Protocol values](../../native/protocol/include/touchdroid/protocol.hpp) | Caller of the portable library | Value types only. Channel labels do not assign wire values. |
| [Clock, identity and trust store](../../native/receiver/include/touchdroid/ports.hpp) | Future Windows application host, test fixture today | Borrowed by each receiver. Destroy host services after all receivers stop. |
| [Peer](../../native/transport/include/touchdroid/peer.hpp) | One receiver runtime | Transfer unique ownership at construction. Detach on stop before adapter calls, then close once. |
| Input ledger and clipboard work | Same [receiver runtime](../../native/receiver/src/runtime.cpp) | Cancel clipboard work, release owned input and close the peer. Explicit stop and destruction share the same idempotent cleanup. |
| WinUI and packaging | Existing application and packaging projects | Continue to own the window and package entry point. No CMake test target or simulated adapter ships in the package. |

The portable targets are independent of the WinUI solution. Host integration and real OS adapters are later phases. This phase uses CTest with a small [native test executable](../../tests/runtime_tests.cpp) and [in-memory adapters](../../tests/fakes.hpp). Checks remain active in Release. This avoids introducing a test framework dependency before library qualification. The suite covers monotonic time, peer queues, recorded movement, clipboard cancellation, trust changes, repeated stop and destructor cleanup.

## Local evidence

Windows 10 build 19045, x64, 22 December 2026. Android peer and live input were unnecessary. The new desktop directory had no Git metadata. Two clean source-only workspaces excluded previous binaries, generated XAML, NuGet extraction directories and user files. Their 25 application inputs matched the source tree byte for byte. The application snapshot digest was `642f7d5a350832c6e84d81b04bbf6989785b3bfeacad839b63157b42e9106130`.

Restore succeeded with the 17 local NuGet archives. Parallel MSBuild initially produced C1041 in the shared PDB. A subsequent x64 Release build against that working tree reported C1001 during link-time generation. A separate clean serial build and a follow-up package job both succeeded with the original optimization settings.

### Development launch

The host already had a registered TouchDroid development layout. Re-registering the same identity left that location active. For the smoke test, the clean x64 Debug package was unpacked and registered with a unique temporary identity in the extracted manifest. The application executable and XAML were unchanged. No project manifest, installed framework or signing configuration was changed.

The clean layout registered with status OK. The process from that directory presented a responding top-level window titled **TouchDroid**. The [source window](../../TouchDroid/TouchDroid/MainWindow.xaml) contains an empty Grid. A normal window close completed within 15 seconds. The temporary registration was removed. This checks development activation and exit, not a signed installation, an upgrade or real input functionality.

### Build and test matrix

Each MSIX passed archive integrity, manifest architecture and executable machine-type checks. The native test binary also matched each target. The development test used byte-identical TouchDroid.exe and MainWindow.xbf from the x64 Debug MSIX.

| Target | Unsigned MSIX bytes | Native CTest | Window launch | SHA-256 prefix |
| --- | --- | --- | --- | --- |
| x64 Debug | 980652 | 7/7 passed | Verified | `4fcaeac99ce6ee19` |
| x64 Release | 601010 | 7/7 passed | Not run | `bb021b9e3f9fb9fa` |
| x86 Debug | 929835 | 7/7 passed | Not run | `39e9d766317618de` |
| x86 Release | 603845 | 7/7 passed | Not run | `a0ae16538c42a60c` |
| ARM64 Debug | 977027 | Cross-built only | Not run | `61f63ed9c46add46` |
| ARM64 Release | 639359 | Cross-built only | Not run | `e3a3d9ada41feae4` |

All 28 executed cases passed on the x64 host. x86 tests ran under Windows x86 compatibility. Neither ARM64 test execution nor ARM64 package installation was verified. The x86 MSIX was built but not installed. No phone, real input injection or clipboard access was involved.

The native source, build script and workflow digest is `baff5005774cb3039ff6531b73ed56434a4c73e50ba4675550b20cf04089bc0e`. Both snapshot digests use SHA-256 over sorted relative paths with forward slashes, each followed by a zero byte and the binary SHA-256 of its file. The native set includes the root CMakeLists.txt, native and tests trees, build-desktop.ps1 and desktop.yml. The application set includes TouchDroid.slnx, project-level files excluding user and cache files, and package images.

A temporary failing CMake configuration emitted a synthetic private label and MSB1234. The retained report contained the target, failed step, exit status and MSB1234 without the label or paths. Both CI job matrices parsed with three architectures and two configurations. These are local checks only.

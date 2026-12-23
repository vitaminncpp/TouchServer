# Phase 05 Windows identity and preferences

[Desktop plan](desktop-implementation-plan.md#phase-05-establish-identity-pairing-records-and-preferences) · [Native Windows adapter](../../native/windows/src/profile.cpp) · [WinUI integration](../../TouchDroid/TouchDroid/DesktopProfile.cpp)

**One exit check remains.** A second Windows security token failed to open the first user's key or unprotect their synthetic records. That token had no working persistent key storage or per-user DPAPI profile. The positive test with two independently usable Windows profiles remains open.

## What persists

- **Signing identity.** The package family selects a named user key in the Microsoft Software Key Storage Provider. The adapter checks the ECDSA P-256 algorithm and non-exportable policy. It creates a self-signed SHA-256 leaf with digital-signature usage. On reopen, it verifies the self-signature and a fresh signature made by the persistent handle. The device ID is the SHA-256 digest of the leaf's DER SubjectPublicKeyInfo. Settings shows that ID as the public key fingerprint, which stays stable through certificate renewal. [Windows key creation](https://learn.microsoft.com/en-us/windows/win32/api/ncrypt/nf-ncrypt-ncryptcreatepersistedkey) and [certificate issuance](https://learn.microsoft.com/en-us/windows/win32/api/wincrypt/nf-wincrypt-certcreateselfsigncertificate) supply the platform operations.
- **Protected records.** Package LocalState contains `identity.tdp`. [Current-user DPAPI](https://learn.microsoft.com/en-us/windows/win32/api/dpapi/nf-dpapi-cryptprotectdata) protects a versioned snapshot of the public leaf and peer records. Every peer has a 32-byte pin, a seven-bit grant mask and a 1–64 byte UTF-8 label without control characters. The decoder rejects duplicate pins, invalid fields, unsupported versions, trailing data and truncated input. Local limits are 4,096 peers and a 1 MiB sealed file.
- **Commit behavior.** The sole writer holds a file lease. It writes a sealed sibling file, flushes and closes it, then [replaces the destination](https://learn.microsoft.com/en-us/windows/win32/api/winbase/nf-winbase-movefileexw) before publishing the new in-memory snapshot. A pending file is never trusted on restart. Wrong keys, unreadable data and incomplete existing identities fail closed. The app has no automatic identity reset. An expired certificate can be renewed in Settings using the original key. Replacing the key requires a new enrollment.
- **Preferences.** Package LocalSettings retains pause, tray mode and cursor smoothing. Windows StartupTask remains authoritative for launch at sign-in. A new profile starts unpaused with tray mode enabled, smoothing off, startup off and pairing closed. The sample phone's mask or forgotten state uses a separate preview preference. Restoring the sample never inserts a trusted peer.
- **Data handling.** Profile operations run off the UI thread with admission blocked until completion. Errors use fixed messages. The profile format has no fields for pairing secrets, PINs, typed text, key sequences or clipboard payloads. The app has no crash upload, analytics or settings export path. The smoke report records fixed check names and pass/fail only. This review covers app-owned diagnostics. It does not claim control over external debugger or operating system dumps.

## Local verification

The baseline was `8c5e751183c1` plus Phase 05 working changes on Windows 10 build 19045 x64, Visual Studio 2026 and Windows App SDK 2.7.2. Tests used temporary keys, synthetic records and the Phase 04 in-process sample phone. No phone or live listener was involved.

| Check | Observed result |
| --- | --- |
| [Native suites](../../tests/profile_tests.cpp) | x64 and x86 Release each passed 9/9. ARM64 Release cross-built only. |
| Restart and renewal | A child process reopened the same device ID, renewed the leaf and kept the ID and grants. The parent saw the child's offline grant change and removal. All seven grant bits round-tripped independently. |
| Failure and corruption | An open handle denying replacement forced save, forget and renewal to fail. Both snapshots stayed unchanged. A partial pending file was ignored. Tampering, invalid versions, invalid masks, truncation and trailing bytes were rejected. These are fault-injection checks, without a physical power cut. |
| Identity lifecycle | A real expired test leaf blocked access until same-key renewal. Missing key, missing store and key mismatch failed closed. Fresh provisioning with a different key yielded a different ID with no peers. |
| [Host model](../../tests/host_tests.cpp) | Admission stayed closed before readiness. Losing profile readiness ended pairing and control. Unlock and resume could not override the profile gate. |
| [Packaged test](../../tests/host_smoke.hpp) | 24/24 checks passed on two launches of a temporary x64 Debug registration. Windows reported sign-in launch disabled both times. Pause, tray, smoothing and sample permissions persisted. The device selector loaded the synthetic pin, edited its grants and forgot it while preserving the sample. Session, tray and exit checks passed. The test removed the disposable key and registration. The standard build then clarified the public key fingerprint label. |
| Cross-user denial | The second token could read the encrypted fixture file, but could neither decrypt it nor open the named CNG key. The source removed its test key and fixture. Full two-profile verification remains outstanding. |

The standard unsigned x64 Debug package SHA-256 is `f481bed6aa6ba13364a4eb33fd674b7024b1138ce0c45b3c771ff47bb9d4eab5`. The executable and both compiled XAML files matched the normal build. The executable excluded smoke instrumentation.

## Reproduce

Run the [native matrix and isolated smoke commands](phase-04-host.md#reproduce) from the Windows repository. The [host test script](../../tools/test-desktop-host.ps1) activates its temporary registration twice, checks both reports and removes the registration. It does not turn on sign-in launch.

For the outstanding two-profile test, use two signed-in test accounts on one Windows machine. Make an empty shared test directory readable by the second account. Use synthetic data only. In the first account run the following from the repository root.

```powershell
$test = '.\artifacts\x64-Release\native\tests\Release\td_profile_tests.exe'
& $test publish $sharedTestDirectory
```

While the publisher holds the profile for 60 seconds, run the same binary under the second account with the path of the new `td-profile-{GUID}` directory.

```powershell
& $test isolate $publishedFixtureDirectory
```

Require successful exit from both commands. The second account must reject the first store, provision its own identity under the same alias, obtain a different ID, and reopen only its own peer. The narrower `deny` mode exercises just the refusal checks. Do not mark the phase exit complete from that result alone.

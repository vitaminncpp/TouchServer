# Technology stack, APIs and libraries

[Implementation guide](README.md) · [Architecture](high-level-architecture.md)

**Existing** means declared in a project file. **Proposed** means recommended for implementation. **Evaluate** means a candidate must pass a compatibility test before adoption. **Open** means no implementation has been qualified. The [product and wire specifications](../specifications/README.md) remain authoritative.

## Build baseline

| Area | Status | Selection and integration |
| --- | --- | --- |
| Windows | Existing | [Visual Studio solution](../../TouchDroid.slnx), MSBuild, WinUI 3, C++/WinRT and separate MSIX packaging. The [native project](../../TouchDroid/TouchDroid/TouchDroid.vcxproj) selects C++17 with v143 or C++20 with v145. Minimum Windows build 17763, project platforms x86, x64 and ARM64. |
| Windows packages | Existing | [NuGet packages](../../TouchDroid/TouchDroid/packages.config) include Windows App SDK 2.7.2, C++/WinRT 3.1.261203.4 and Windows Implementation Library 1.0.260126.7. Treat these as the checked-in versions. No separate web or AI runtime is required by the receiver design. |
| Android | Existing | The Android project's `app/build.gradle.kts` declares minimum API 23, compile and target SDK 37, Kotlin JVM target 21, View Binding, AndroidX and Material Components. Retain the existing UI toolchain. |
| Portable core | Proposed | Use a C++17 public interface and CMake targets for shared source. Build static libraries for the Windows application. On Android use [Gradle externalNativeBuild](https://developer.android.com/studio/projects/gradle-external-native-builds), the NDK and a small [JNI bridge](https://developer.android.com/ndk/guides/jni-tips). Test dependency compiler requirements separately. |
| Tests | Proposed | [GoogleTest](https://github.com/google/googletest) for C++ state machines, fake clocks and platform adapters. Use the Android project's JUnit 4 and AndroidX instrumentation dependencies for controller behavior. |

## Shared protocol and transport

The [Phase 06 Windows preview](phase-06-network.md) builds the [pinned transport libraries](../../native/windows/quic-dependencies.cmake) statically for QUIC. Windows loopback passed. Release selection still requires the physical Android and Windows target matrix.

| Responsibility | Status | API or library | Decision criteria |
| --- | --- | --- | --- |
| Wire encoding | [Windows tested](phase-02-enrollment.md#serialization) | protoc 37.1 with C++ lite 7.37.1 and explicit [proto3 field presence](https://protobuf.dev/programming-guides/proto3/) | Maintain one schema for the [24 message kinds](../specifications/protocol-specification.md#message-registry). Pin generator and C++ runtime to an [exact matching release](https://protobuf.dev/support/cross-version-runtime-guarantee/). |
| QUIC | Evaluate | [ngtcp2](https://github.com/ngtcp2/ngtcp2), its [connection API](https://nghttp2.org/ngtcp2/programmers-guide.html) and [DATAGRAM writer](https://nghttp2.org/ngtcp2/ngtcp2_conn_writev_datagram.html) | Exercise client and server ALPN, bidirectional and unidirectional streams, DATAGRAM, expiry timers and backpressure. The application owns UDP I/O and scheduling. No HTTP/3 layer is required. |
| TLS | Evaluate | `libngtcp2_crypto_boringssl` and [BoringSSL external private-key callbacks](https://boringssl.googlesource.com/boringssl/+/HEAD/include/openssl/ssl.h) | Build the upstream-tested revision pair. Prove mandatory client certificates, separate pairing and control verification, access to actual peer SPKI, and signing through CNG and Android Keystore. Disable session resumption and 0-RTT. |
| PIN enrollment | [Evaluate](phase-02-enrollment.md#pin-provider) | Pakery 0.6.2, an [RFC 9382 SPAKE2](https://www.rfc-editor.org/rfc/rfc9382) provider supporting the [exact TouchDroid PIN profile](../protocols/pairing.md#pin-interoperability-profile) | Demonstrate compatible P-256 profile, role identities, associated data, password mapping and both confirmation steps with independent fixtures. A similarly named API or SPAKE2+ alone is insufficient. Do not implement a custom PAKE. |
| QR enrollment | [Evaluate](phase-02-enrollment.md#qr-cards-and-outstanding-camera-test) | [Nayuki QR Code generator](https://github.com/nayuki/QR-Code-generator) 1.8.0 in C++ and [CameraX](https://developer.android.com/media/camera/camerax) with [ZXing Core QRCodeReader](https://zxing.github.io/zxing/apidocs/com/google/zxing/qrcode/QRCodeReader.html) 3.6.0 on Android | Scan the complete [pairing URI](../protocols/pairing.md#qr-payload) offline, including IPv6. Keep it within the app. Confirm camera-denied behavior and rendering in light and dark themes. |

### Compatibility decisions

**Why evaluate a shared QUIC implementation first?** The Windows minimum is an important constraint. [MsQuic's platform guide](https://github.com/microsoft/msquic/blob/main/docs/Platforms.md) requires Windows 11 or Windows Server 2022 for its default Schannel configuration. Its OpenSSL build is an alternative to investigate if the shared stack fails qualification. It still needs proof of protected-key integration and platform coverage. No alternate transport is negotiated on the network.

**Why validate before decoding?** Standard protobuf decoding can merge repeated occurrences of singular fields or retain the [last value](https://protobuf.dev/programming-guides/encoding/#last-one-wins). TouchDroid rejects duplicate known fields. Check frame bounds first. Use a bounded tag reader with the schema's known field numbers and wire types to validate the envelope, typed body and embedded Motion before passing bytes to the generated parser. Preserve support for reordered fields and well-formed unknown fields.

**How are device keys handled?** Each endpoint supplies certificate data and an opaque signing handle to TLS. The provider calls platform signing APIs during the handshake. Check signature formats and verify both directions with real keys on target hardware. Keep signing callbacks away from the rendering and input threads. A dependency requiring a private key exported to a file fails qualification.

## Windows adapters

| Component | Proposed API | Integration responsibility |
| --- | --- | --- |
| Application host | Windows App SDK [AppInstance](https://learn.microsoft.com/en-us/windows/apps/windows-app-sdk/applifecycle/applifecycle-single-instance), [DispatcherQueue.TryEnqueue](https://learn.microsoft.com/en-us/windows/windows-app-sdk/api/winrt/microsoft.ui.dispatching.dispatcherqueue.tryenqueue) | Redirect repeat launches to the existing instance. Marshal status updates to WinUI and handle queue shutdown. |
| Tray and startup | [Shell_NotifyIconW](https://learn.microsoft.com/en-us/windows/win32/api/shellapi/nf-shellapi-shell_notifyiconw), [StartupTask](https://learn.microsoft.com/en-us/uwp/api/windows.applicationmodel.startuptask) | The [Windows host](phase-04-host.md) uses the window handle for tray events, declares startup disabled in the package and displays the effective OS setting. |
| Session lock | [WTSRegisterSessionNotification](https://learn.microsoft.com/en-us/windows/win32/api/wtsapi32/nf-wtsapi32-wtsregistersessionnotification) | Observe `WM_WTSSESSION_CHANGE` independently of main-window visibility. Check initial lock state and unregister on shutdown. |
| Network and firewall | [INetworkListManager](https://learn.microsoft.com/en-us/windows/win32/api/netlistmgr/nn-netlistmgr-inetworklistmanager), [INetFwPolicy2](https://learn.microsoft.com/en-us/windows/win32/api/netfw/nn-netfw-inetfwpolicy2), Winsock UDP | Match eligible private interfaces to bound addresses. Inspect effective firewall state, show unknown when unverified and avoid silently widening network access. |
| Discovery | [DnsServiceRegister](https://learn.microsoft.com/en-us/windows/win32/api/windns/nf-windns-dnsserviceregister) and [DnsServiceDeRegister](https://learn.microsoft.com/en-us/windows/win32/api/windns/nf-windns-dnsservicederegister) | Publish the actual listener port and TXT state per eligible interface. Verify IPv6, record updates, interface changes and API availability on the minimum build. |
| Identity and settings | Windows CNG, [NCryptSignHash](https://learn.microsoft.com/en-us/windows/win32/api/ncrypt/nf-ncrypt-ncryptsignhash), per-user [DPAPI](https://learn.microsoft.com/en-us/windows/win32/api/dpapi/nf-dpapi-cryptprotectdata) | The [Windows profile](phase-05-profiles.md) uses a non-exportable key and atomically replaces the sealed certificate and peer snapshot. Preferences live in package LocalSettings and Windows StartupTask. |
| Desktop input | [SendInput](https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-sendinput) | Translate approved commands into mouse, keyboard, Unicode and media events. Check inserted counts, including partial results. Respect integrity boundaries. The API cannot reliably identify UIPI as the cause of a failure. |
| Clipboard | [Win32 clipboard functions](https://learn.microsoft.com/en-us/windows/win32/dataxchg/using-the-clipboard), `CF_UNICODETEXT` | On the clipboard worker, perform bounded UTF-8 and UTF-16 conversion, release clipboard ownership promptly and handle contention within the request deadline. |

## Android adapters

| Component | Proposed API | Integration responsibility |
| --- | --- | --- |
| Local discovery | [NsdManager](https://developer.android.com/reference/android/net/nsd/NsdManager), [local network permissions](https://developer.android.com/privacy-and-security/local-network-permission) | Browse and resolve the TouchDroid service. Gate API-specific discovery methods. On Android 17 with target SDK 37 handle `ACCESS_LOCAL_NETWORK` for in-app browsing and direct connections. |
| Network selection | [ConnectivityManager.NetworkCallback](https://developer.android.com/reference/android/net/ConnectivityManager.NetworkCallback), [Network](https://developer.android.com/reference/android/net/Network) | Keep discovery and UDP on the selected LAN, preserve IPv6 scope and terminate stale connections on network loss. Check API level before calling newer methods. |
| Identity and preferences | [Android Keystore](https://developer.android.com/privacy-and-security/keystore), [KeyGenParameterSpec](https://developer.android.com/reference/android/security/keystore/KeyGenParameterSpec), [DataStore](https://developer.android.com/topic/libraries/architecture/datastore) | Sign through a persistent key alias. Keep trusted public pins and settings in app-private storage. Never pass private-key bytes through JNI. |
| Gestures and lifecycle | [MotionEvent](https://developer.android.com/reference/android/view/MotionEvent), AndroidX lifecycle and View Binding | Track pointer IDs, cancellation and foreground state. Pass typed samples and ordered operations to the native encoder. Avoid one UI callback per incoming network packet. |
| Clipboard | [ClipboardManager](https://developer.android.com/reference/android/content/ClipboardManager) | Limit transfers to explicit foreground actions with the relevant grant. Suppress dependent paste until a successful write response. |

## Dependency policy

Before adopting a candidate, record its upstream source, license, pinned release or commit, artifact checksum, target architectures, build flags and update owner. Package the same tested protocol revision in both products. Keep native symbols private to the application and exercise release builds with Android shrinking enabled. Re-run the [qualification plan](README.md#implementation-sequence) on dependency updates.

# Phase 06 Windows private networking

[Desktop checklist](desktop-implementation-plan.md#phase-06-bring-up-private-network-listening-and-discovery) · [AC-02](../specifications/acceptance-criteria.md) · [Discovery contract](../protocols/device-discovery.md)

**Desktop checks passed on x64. AC-02 remains open.** Windows reported only a public profile and ADB listed no authorized phone. The tests kept the existing network categories and firewall policy. A private LAN and physical peer are still needed to measure end-to-end discovery and removal.

## What runs

- The [WinUI host](../../TouchDroid/TouchDroid/DesktopNetwork.cpp) starts in private network mode. Settings lets the user select a simulation, which closes live sockets. Only simulation offers a sample controller. Copy IP uses the selected address, including the Windows scope on link-local IPv6. A phone needs its own interface scope.
- The [listener](../../native/windows/src/network.cpp) maps Network List Manager connections to up Ethernet or Wi-Fi adapters by LUID. It selects one unambiguous private network by interface metric, then alias. It binds one preferred address per available family exclusively on UDP 5480. Both binds must succeed when both families are present. Packets must arrive on the selected interface at the bound destination from an on-link source. There is no wildcard, TCP or legacy fallback.
- A network event triggers a fresh selection. Polling every two seconds also detects changes. On network replacement the worker retires discovery, drops in-flight handshakes, closes the sockets and starts a new generation. Pause, lock, suspend, identity writes and exit tear down the worker. Resume starts closed to pairing.
- Firewall inspection is read-only. A verified rule requires an enabled private firewall, the executable, private-only inbound UDP, the actual port, LocalSubnet and no ambiguous restrictions or possible deny. A global [inbound block](https://learn.microsoft.com/en-us/windows/win32/api/netfw/nf-netfw-inetfwpolicy2-get_blockallinboundtraffic) or matching unrestricted deny reports Blocked. Missing policy evidence reports Unknown. The result describes Windows rules and cannot prove reachability across an access point.
- [DNS-SD](../../native/windows/src/discovery.cpp) uses the Windows [registration](https://learn.microsoft.com/en-us/windows/win32/api/windns/nf-windns-dnsserviceregister) and [removal](https://learn.microsoft.com/en-us/windows/win32/api/windns/nf-windns-dnsservicederegister) APIs. The request carries the selected interface, computer name, bound addresses and port. The only TXT fields are `v=1`, `os=windows`, `pair=0|1` and `state=ready|busy`. Pause withdraws the service. Registration failure leaves the unicast listener available and retries after 30 seconds.
- The [transport](../../native/windows/src/quic.cpp) uses QUIC v1 and TLS 1.3 with the [Phase 05 identity](phase-05-profiles.md). Control requires a stored peer pin. The pairing ALPN accepts a provisional client certificate only during a locally opened preview. No credentials are issued. Connections close before application admission. There are no input, clipboard, enrollment or session handlers on this path. Phase 07 adds proof and approval. Phase 08 adds admission and RTT.

## Local evidence

Source baseline `8c5e751183c1` plus Phase 05 and 06 working changes. Windows 10 build 19045 x64, VS 2026, MSVC 19.52, Windows SDK 26100 and Windows App SDK 2.7.2. The peer was the [Windows CNG probe](../../tests/quic/probe.cpp) built from the same tree with the [Phase 02 pins](phase-02-transport.md).

| Case | Expected and observed | Coverage |
| --- | --- | --- |
| Host and profile regression | All nine native tests passed, including the existing host and protected profile suites. | Pass, x64 Debug |
| Public-only machine | The real inventory found no eligible adapter. WinUI showed no live address, port, discovery or Copy IP action. | Pass, physical host |
| Mixed profiles and scope | Private won over a public adapter with a better metric. A down adapter, wrong IPv6 scope and off-link IPv4 source were rejected. | Pass, synthetic adapters |
| Exclusive bind | A real UDP 5480 conflict prevented publication. Releasing it allowed the worker to bind IPv4 and IPv6. Both ports were reusable after shutdown. | Pass, loopback |
| Discovery lifecycle | The test provider saw registration after bind, pair and busy changes, independent countdown expiry, withdrawal on a public profile, fresh generation on return and removal at shutdown. Trust stayed empty. | Pass, simulated provider |
| Discovery failure | With registration forced to fail, a local pairing preview allowed direct TLS handshakes through the worker on both 127.0.0.1 and ::1 at UDP 5480. No application data or trust was granted. | Pass, real unicast and simulated multicast failure |
| Peer checks | Fresh control handshakes with a saved test pin succeeded on both families. An unknown control peer and closed pairing attempt failed. The eight original qualification checks also passed. | Pass, 17/17 transport tests including [nine listener cases](../../tests/quic/listener_tests.hpp) |
| Firewall | Verified, blocked, missing evidence and possible conflict produced the expected policy decisions. | Pass, decision fixtures only |
| WinUI | The Copy IP data package matched the displayed sample address without changing the clipboard. Synthetic suspend released the worker. Resume rechecked the network with no controller. Simulation stopped the worker. The isolated test key and process were removed. | Pass, 29/29 checks across two launches |

The listener lifecycle test also passed five consecutive reruns. The standard unsigned x64 Debug MSIX was 2,598,374 bytes with SHA-256 `e0821f40f8933d61f7989eb7fec1c8cf3e35ac9a951c470212a0dfe5d7b25c0e`. The executable and both XBF files matched the standard build. The smoke-test marker was absent and both bundled license notices matched the repository copies.

## Reproduce

Use the [build prerequisites](phase-01-build.md) and run these jobs sequentially in PowerShell 7. The [package target](../../TouchDroid/TouchDroid/Listener.targets) and Transport job share `artifacts/listener-<architecture>`. The [dependency file](../../native/windows/quic-dependencies.cmake) checks the SHA-256 of each source archive. For an offline build, populate `artifacts/qualification/` as described in Phase 02 and restore the Windows packages in advance.

```powershell
./tools/build-desktop.ps1 -Job Native -Platform x64 -Configuration Debug -RequireExecution
./tools/build-desktop.ps1 -Job Transport -Platform x64 -Configuration Debug -RequireExecution
./tools/build-desktop.ps1 -Job Package -Platform x64 -Configuration Debug
```

For the two-launch test follow the [isolated host procedure](phase-04-host.md). It briefly selects the live network mode. Use a test machine where opening a private LAN listener is appropriate. Rebuild without the smoke flag afterward.

## Outstanding AC-02 field checks

1. Record Windows build, package revision, phone model, Android build and peer revision. Use an isolated private LAN with IPv4 and IPv6. Confirm the PTR, SRV, address and TXT records from the phone. Compare the desktop name, network, port, address and Copy IP in both themes. Inspect the effective firewall rule against the selected interface and executable.
2. Keep a public adapter up alongside the private one. Verify no service or usable listener on the public side. Change Wi-Fi and profile category, remove the private network, suspend and wake, then pause, resume and exit. Observe actual removal and fresh registration from the peer. Check pairing stays closed on restart and discovery alone never grants control.
3. Suppress multicast on the test LAN while preserving unicast. Try both addresses directly. Distinguish denied Android local-network permission from an empty browse result. Repeat authenticated manual entry and QR in Phase 07, then verify RTT after admission in Phase 08.
4. Repeat on the minimum Windows build, x86 and ARM64. The Phase 02 cross-build record covers the earlier probe only.

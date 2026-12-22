# Device discovery

[TouchDroid Protocol 1.0](protocols.md) · Frozen wire contract

Discovery tells Android which desktops are visible and which address and UDP port to try. The [security checks](security.md#device-identity) establish the identity at that address.

## Desktop advertisement

The desktop registers `_touchdroid._udp.local.` on allowed interfaces using [DNS-SD](https://www.rfc-editor.org/rfc/rfc6763) and [mDNS](https://www.rfc-editor.org/rfc/rfc6762). Default to private networks. Restrict the listener and firewall to allowed local networks, including after an interface change. Withdraw the service when stopped.

| Record | Contents |
| --- | --- |
| PTR | Service instance with a user-visible desktop name |
| SRV | Target hostname and actual UDP port, normally 5480 |
| A / AAAA | Reachable IPv4 or IPv6 addresses for the target |
| TXT | ASCII entries `v=1`, `os=windows`, `pair=0` or `pair=1`, and `state=ready`, `state=busy` or `state=paused` |

Use a lowercase platform token for other desktop platforms. Advertise `pair=1` only during an open pairing window. Ignore unknown TXT keys. Respect record expiry, interface scope and service removal.

For example, a desktop named **Studio PC** could advertise `v=1`, `os=windows`, `pair=0` and `state=ready`. A previously paired phone can try to connect. A new phone still needs the owner to open a [pairing window](pairing.md#pairing-window).

## Android resolution

| Entry point | Where Android obtains the endpoint | Next step |
| --- | --- | --- |
| Automatic discovery | Browse PTR instances, resolve SRV, then resolve the target's A or AAAA records | Use the advertised port and check the selected device's identity |
| QR scan | Read the address and port from the [pairing URI](pairing.md#qr-payload) | Verify the certificate pin and window before disclosing the secret |
| Manual entry | Use the entered IP and port, defaulting to UDP 5480 | Verify an existing pin or begin explicit pairing |

For link-local IPv6, use the selected phone interface's scope.

Android targeting SDK 37 must account for [local network permission](https://developer.android.com/privacy-and-security/local-network-permission) when browsing in-app or opening direct connections. Report permission denial separately from an empty device list.

## Availability and trust

Treat every address, status and display name as a hint. Never put credentials, permanent device IDs, connected phone names or permissions in discovery records. A service disappearing does not revoke trust or end a healthy session. A discovered desktop is **Available**. Only a completed pairing makes it **Paired**. Only a session grant makes it **Connected**.

| Observation | Interpretation |
| --- | --- |
| `state=ready` | The desktop advertises availability. Admission still requires [Hello and Ready](session-management.md#session-admission). |
| `state=busy` | Another controller may hold the slot. A competing session can receive close code 3. |
| `state=paused` | Wait for availability before retrying. |
| An instance expires during control | Remove the stale discovery result. Use session liveness to assess the connection. |
| A familiar name appears at a new address | Resolve the endpoint again and check the saved pin. A matching name alone cannot authorize it. |

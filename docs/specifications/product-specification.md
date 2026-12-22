# TouchDroid 1.0 product specification

[Specification index](README.md) · **TD-PRODUCT 1.0** · Frozen

TouchDroid lets a person use an Android device as a touchpad and keyboard for a Windows desktop on the same local network. The Windows user controls who can connect and what each phone can do.

## Product boundary

| ID | Requirement |
| --- | --- |
| PR-01 | The product SHALL comprise an Android controller and an MSIX-packaged Windows receiver with a C++/WinRT and WinUI 3 interface. The receiver SHALL operate in the signed-in user's interactive session. |
| PR-02 | Discovery, enrollment, reconnection and control SHALL work with internet access disconnected. The product SHALL require no account, cloud service, relay or external identity provider. |
| PR-03 | One desktop SHALL retain multiple paired phone identities and admit at most one active controller. One phone SHALL control at most one desktop at a time. Switching desktops SHALL terminate the previous session before sending input to the next. |
| PR-04 | Both first-party applications SHALL implement all seven features in the [permission table](#permissions). They SHALL also interoperate with a v1 peer offering only pointer and buttons. The user interface SHALL disable unavailable or denied actions. |
| PR-05 | Version 1.0 SHALL exclude internet routing, file transfer, remote screen viewing, remote shell execution, gamepad emulation, unattended sign-in, secure desktop control and legacy TouchServer compatibility. Linux and macOS receivers are outside this release. |

### Platform targets

| ID | Target | Qualification requirement |
| --- | --- | --- |
| PR-06 | Android, minimum API 26, target SDK 37 | Verify the minimum and target OS versions. Test local network access, key storage, QR scanning, PIN entry and QUIC DATAGRAM on each. |
| PR-07 | Windows Desktop, minimum build 10.0.17763.0, project platforms x86, x64 and ARM64 | Verify installation, operation and removal on each claimed architecture and the minimum supported build for that architecture. Verify mutual certificate authentication and DATAGRAM on each combination. |

These values specify development and qualification targets. A release SHALL identify only the combinations that pass [acceptance](acceptance-criteria.md). A failed target requires a recorded scope revision before it may be dropped. The protocol does not select a QUIC library.

## Windows receiver

| ID | Surface | Required behavior |
| --- | --- | --- |
| WIN-01 | Overview | Show receiver state, desktop name, active local address, UDP port and firewall status. Copy IP SHALL copy the selected address. Display the admitted phone's name, address, granted capabilities and most recent measured round-trip time in milliseconds. Display an unavailable value until measured. |
| WIN-02 | Receiver lifecycle | Start listening on launch on an eligible private network unless locally paused. With no eligible network or a failed bind, show the cause and advertise no usable listener. A paused receiver SHALL stop pairing and input immediately and terminate the session. Resume SHALL require fresh admission. |
| WIN-03 | Local controls | Disconnect SHALL end control and retain pairing. Forget SHALL remove trust and terminate that phone's session. Pause SHALL apply to all phones. Exit SHALL stop listening, withdraw discovery and release held inputs. All four actions SHALL remain available without a responsive phone. |
| WIN-04 | Quick pairing | Keep enrollment closed until the local user opens it. Show the QR, six-digit PIN and remaining validity. Display the requesting phone's label and fingerprint after successful proof. Require explicit Allow or Reject for either method. Hide expired or consumed credentials. |
| WIN-05 | Paired devices | List trusted devices by label with a distinguishing fingerprint and connection state. Allow individual grant changes and removal while offline. Changing a grant SHALL invalidate the affected session before another command can execute. |
| WIN-06 | Input and gestures | Apply pointer and scroll input independently of the UI rendering thread. Optional cursor smoothing SHALL preserve cumulative displacement and finish pending displacement before an ordered transition. Discard pending motion on cancellation or teardown. |
| WIN-07 | Settings and tray | Provide launch at sign-in, minimize to tray and cursor smoothing settings. When tray mode is enabled, closing the window SHALL retain receiver state. The tray SHALL allow reopening, pause or resume, and exit. With tray mode disabled, closing the main window SHALL exit. |
| WIN-08 | Local protection | Screen lock SHALL terminate active control and pairing. The receiver SHALL refuse admission until unlocked. It SHALL respect OS input restrictions and report injection failure locally. It SHALL never elevate an incoming command. |
| WIN-09 | Presentation | Support light and dark system themes. Display actual runtime values. A firewall rule SHALL be shown as active only when verified against the selected private network and UDP listener. |

## Android controller

| ID | Surface | Required behavior |
| --- | --- | --- |
| AND-01 | Devices | Show discovered and saved desktops, distinguish availability from trust, and offer QR scan and manual IP entry. Distinguish local network permission denial, no results, unreachable host, incompatible peer and authentication failure. Camera denial SHALL leave manual discovery and PIN entry available. |
| AND-02 | Connection | Show Connected only after a valid Ready. Until admission, disable command entry. During Unresponsive or reconnecting states, suppress new commands and discard gestures that cannot be delivered. Offer explicit disconnect and local removal of saved trust. |
| AND-03 | Touchpad | One-finger movement SHALL generate relative pointer displacement. Two-finger movement SHALL generate horizontal and vertical scrolling. A tap with tap-to-click enabled SHALL produce one left click. Left and right controls SHALL support press and release. Moving while a button is held SHALL permit dragging. |
| AND-04 | Keyboard | Support literal UTF-8 entry, physical key transitions, Ctrl and Alt modifiers, Esc, Tab and the six [named shortcuts](../protocols/input-commands.md#reliable-operations). Modifier state SHALL remain visible. Literal text SHALL never be interpreted as a shortcut. |
| AND-05 | Media | Provide play/pause, next, previous, stop, volume up, volume down and mute toggle when granted. Each activation SHALL produce one corresponding action. |
| AND-06 | Clipboard | Provide user-initiated plain-text read and write separately. A paste dependent on a write SHALL wait for its success. A failed or uncertain write SHALL suppress that paste. No background clipboard synchronization is permitted. |
| AND-07 | Settings | Persist pointer speed, tap-to-click, reverse scrolling, number row and clipboard shortcut visibility locally. Increasing pointer speed SHALL increase displacement for equal movement. Reverse scrolling SHALL invert both scroll axes only. Shortcut visibility SHALL never change grants. |
| AND-08 | Interruption | On touch cancellation, release outstanding phone-owned inputs or end the session. On backgrounding or phone lock, terminate active control and clear pending gestures. Returning to the foreground SHALL require a fresh session before input. |

## Permissions

**POL-01.** The desktop SHALL enforce the following seven independent grants per device before dispatch. The initial settings apply on first approval unless the owner changes them. The effective grant mask SHALL also be restricted to negotiated features.

| Bit value | Permission | Initial setting | Authorized operations |
| --- | --- | --- | --- |
| 1 | Pointer and scrolling | On | Relative displacement and scrolling |
| 2 | Mouse buttons | On | Left, right, middle, back and forward transitions |
| 4 | Keyboard and text | On | Physical keys and literal text |
| 8 | Named shortcuts | On | Copy, paste, cut, undo, redo and select all |
| 16 | Media | On | Seven media actions |
| 32 | Read desktop clipboard | Off | Transfer desktop text to phone |
| 64 | Write desktop clipboard | Off | Transfer phone text to desktop |

**POL-02.** The interface SHALL distinguish local copy/paste shortcuts from direct data transfer. Disabling direct transfer cannot prevent an authorized keyboard user from operating desktop applications. Permission labels SHALL reflect that distinction.

**POL-03.** Both applications SHALL store installation keys in platform-protected storage. They SHALL keep paired identities, settings and grants local. Logs, analytics and crash reports SHALL exclude private keys, PINs, pairing URIs, pairing secrets, typed content, key sequences and clipboard data.

## Initial settings

**CFG-01.** The following values SHALL apply to a new profile. Subsequent launches SHALL honor saved choices and operating system restrictions. When the OS disallows a setting, the interface SHALL show its effective state.

| Setting | Initial value |
| --- | --- |
| Windows network scope and port | Private local networks, UDP 5480 |
| Launch at Windows sign-in | Off until enabled by the user |
| Minimize to tray | On |
| Cursor smoothing | Off |
| Pairing window | Closed |
| Android pointer speed | 6 on an integer scale of 1–10 |
| Tap to click, number row and clipboard shortcut visibility | On |
| Reverse scrolling | Off |
| Motion transmission | 120 Hz nominal during movement |

## Performance objectives

**PERF-01.** On healthy local Wi-Fi, the performance objectives are round-trip time below 10 ms, desktop processing below 1 ms and 95th-percentile touch-to-injection time below 20 ms. The [measurement procedure](acceptance-criteria.md#performance-measurement) defines the sampling boundaries. These are product targets and have no effect on wire compatibility.

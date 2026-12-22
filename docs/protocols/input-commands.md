# Input commands

[TouchDroid Protocol 1.0](protocols.md) · Frozen wire contract

Android recognizes gestures locally. Send relative movement, scroll, button transitions, keys and actions. Never transmit Win32 flags, native structures, shell commands or executable content.

Before processing input, require [session admission](session-management.md#session-admission) and the corresponding [permission grants](security.md#features-and-grants). Use the common [wire format](session-management.md#wire-format) for all channels. A denotes Android and D denotes desktop.

## Message registry

Android sends all kinds in this table to the desktop. Clipboard traffic has a [separate registry](#clipboard).

| Kind | Message | Channel | Body in tag order |
| --- | --- | --- | --- |
| 20 | Motion | DATAGRAM | `epoch:n, seq:n, x:i, y:i, scrollX:i, scrollY:i, timeUs:n` |
| 21 | Checkpoint | Stream 2 | `end:M` |
| 22 | Button | Stream 2 | `end:M, button:u, state:u` |
| 23 | Key | Stream 2 | `end:M, usage:u, state:u` |
| 24 | Text | Stream 2 | `end:M, text:s` |
| 25 | Shortcut | Stream 2 | `end:M, action:u` |
| 26 | Media | Stream 2 | `end:M, action:u` |
| 27 | Held | Stream 2 | `end:M, buttons:u, keys:b` |

## Motion and ordering

Each reliable input frame closes exactly one epoch. Its `end` is the embedded Motion **body** for that epoch. This orders each click, drag, modifier transition and gesture boundary relative to the cursor even when the reliable stream overtakes a datagram.

1. Start epoch 1 at sequence 0 and zero totals. Each new sample increases the sequence. Totals are signed cumulative displacements **within this epoch**. Positive X moves right and positive Y moves down. One pointer unit is 1/256 of a nominal desktop pixel before local acceleration. Preserve fractional remainders across epochs. Scroll uses 120 units per detent, positive right and up. `timeUs` is the Android monotonic microseconds elapsed since Ready, for diagnostics only. No synchronized clocks are required.
2. Send the first movement promptly. Coalesce pending samples to the newest totals, normally at 120 Hz (60 or 240 Hz optional). Never build a queue of obsolete motion or retransmit a datagram. If the pointer grant is absent all totals must stay zero and motion datagrams are forbidden.
3. On a datagram, accept only the current epoch and a strictly newer sequence. Drop old, duplicate and future datagrams. Apply the difference between received and last applied totals in widened arithmetic. Save the new totals and sequence. A later sample or checkpoint recovers skipped displacement.
4. At gesture end send Checkpoint even if the last datagram was sent. Before **every** reliable operation, freeze the latest totals as its `end`, then start a new epoch on Android. No separate checkpoint is needed for that operation. With no movement use sequence 0 and zero totals. Close the epoch before any counter or total would overflow. Reconnect before epoch wrap.
5. Validate the complete reliable frame, permissions, epoch and state before side effects. Its final sequence must be at least the last applied sequence. Equal sequences require equal totals. Apply any remaining displacement exactly once, perform the operation and advance to the next epoch with zero totals. A checkpoint has no further effect. Serialize this processing with datagrams, independently of the UI thread.

### Packet loss example

For example, Android sends cumulative X positions 5, 12, 16 and 22 pixels. Losing the second packet produces applied changes of +5, +11 and +6. If a Button arrives after 16 carrying a final 22, apply +6 before the button transition. A later datagram for that closed epoch has no effect. This preserves protocol displacement. OS acceleration can still affect the final screen position.

### Motion fixture

A Motion datagram for epoch 1, sequence 1, X = −1, Y = 2, zero scroll and timeUs = 3 is `08 14 12 0e 08 01 10 01 18 01 20 04 28 00 30 00 38 03`. Receivers must also accept equivalent protobuf field ordering.

## Reliable operations

| Operation | Wire values and behavior |
| --- | --- |
| Button | 1 left, 2 right, 3 middle, 4 back, 5 forward. State 1 down, 2 up. A click is down then up. |
| Key | USB HID Keyboard/Keypad usage page 0x07, usage IDs 0x04–0x73 or 0xE0–0xE7. State 1 down, 2 up. The desktop handles key repeat. Reject unsupported mappings. |
| Text | Literal UTF-8, 1–4,096 bytes, no NUL. Insert as text without using the clipboard or interpreting shortcuts. |
| Shortcut | 1 copy, 2 paste, 3 cut, 4 undo, 5 redo, 6 select all. Map to the local platform. |
| Media | 1 play/pause, 2 next, 3 previous, 4 stop, 5 volume up, 6 volume down, 7 toggle mute. |
| Held | Button bit mask with bit `button − 1` set for each held button. Keys are strictly ascending, unique, one-byte HID usages. Report only session-owned inputs. |

## Held input safety

Track held keys and buttons per session. Reject duplicate downs and unmatched ups. Never release an unrelated local key as part of cleanup. On touch cancellation or backgrounding, send outstanding releases or end the session.

While anything is held, Android sends Held every 250 ms on the ordered input stream. Start a one-second watchdog on the first down. Renew on a matching Held, cancel when nothing remains held. A mismatched snapshot, expired watchdog, lost stream or failed input injection ends the session and releases held inputs immediately. A snapshot never creates a down event. Ping and motion cannot extend a hold. Bound input queues and disconnect on sustained overload instead of executing a delayed backlog.

For example, if a phone disappears while holding Ctrl and the left button, the one-second watchdog releases both and ends the session. The desktop cannot wait for the [eight-second session timeout](session-management.md#liveness).

## Clipboard

Clipboard is optional plain UTF-8 text on stream 4. Each operation requires an explicit user action and the corresponding directional grant. No background synchronization, files, images or HTML. Do not log clipboard contents or typed input.

| Kind | Message | Direction | Body in tag order |
| --- | --- | --- | --- |
| 30 | Read | A → D | `request:n` |
| 31 | Write | A → D | `request:n, text:s` |
| 32 | Result | D → A | `request:n, status:u, text:s` |

Start request IDs at 1 and increment by one. Permit one outstanding request. Recheck trust and grants immediately before reading, writing or returning data. Limit text to 1,048,576 bytes without NUL. An empty write clears text.

Status 0 means success, 1 denied, 2 unavailable, 3 too large, 4 failed. Echo the request ID. Return text only for a successful read, otherwise return the explicitly present empty string.

On timeout after ten seconds close the session. A missing response leaves write outcome unknown. Never retry automatically. Wait for a successful Write result before sending a dependent paste.

For failure handling across all channels, see [errors and closure](session-management.md#errors-and-closure).

# TouchDroid wire 1.0.0

A C++17 library for TD-WIRE 1.0. The source archive contains this CMake project, its dependency pins, the proto3 schema, headers, implementation, desktop-neutral fixtures and license. No desktop solution, Android project or sibling checkout is required.

## Build

Use CMake 3.28 or newer, C11 and C++17 compilers. On Windows the project downloads the pinned x64 host generator. Elsewhere install protoc 37.1 on the host or set `TD_HOST_PROTOC` to the path to that executable. Android cross-builds must run protoc on the host. The generated sources and static protobuf-lite runtime are built for the target.

```sh
cmake -S . -B build
cmake --build build --config Release --parallel 4
ctest --test-dir build -C Release --no-tests=error --output-on-failure
```

To embed the extracted tree call `add_subdirectory(path/to/touchdroid-wire-1.0.0)` and link `touchdroid::wire`. Tests are on by default only in a standalone build. Override with `TD_PROTOCOL_TESTS`. The project builds the pinned protobuf and Abseil sources. Use one copy of those targets per build.

For offline builds set `TD_ARCHIVE_CACHE` to a directory containing `abseil.tar.gz`, `protobuf.tar.gz` and, when using the bundled Windows tool, `protoc.zip`. URLs and SHA-256 checksums are in dependencies.cmake. Generated sources and third-party archives are excluded from this distribution.

## Connection boundary

Include `<touchdroid/codec.hpp>`. Each authenticated connection owns its context and one StreamReader per incoming reliable stream. Supply the actual sender, never Party::either. The caller selects the initial stage from the negotiated ALPN and controls transitions.

- Pairing starts at pair_start, then challenge. Select qr_proof or share_a, share_b, confirm_a, confirm_b according to the method. Only local approval after proof allows Paired at approval. No commands or Stop on pairing connections.
- Control starts at hello, then ready, then active. Supply the negotiated feature intersection for Ready. Stop is valid throughout control. Only active sessions carry Ping, Pong, input or clipboard. Pass the outstanding clipboard ID and read/write direction for Result. Set pending only after a successful request, and clear it after completion or teardown.
- Call `consume(input, context)` with a string view over received bytes. It advances the view. On incomplete, wait for more. On delivered, validate the operation against live state, update the context, then consume any remaining bytes. On close, terminate the entire connection with the returned reason and discard all readers. Unexpected stream termination uses `unexpected_end()`. Avoid logging payloads.
- Use `datagram(bytes, context)` for a complete unprefixed message. A dropped event carries no command or close reason. The connection owner handles repeated abuse, deadlines, permissions, enrollment proofs, request sequencing, input ordering and held state.
- `encode(message, context)` returns a fully framed packet or no value. The packet's channel selects stream 0 (control or pairing), 2 (ordered input), 4 (clipboard) or a datagram. Do not serialize the channel enum.

The registry describes each kind's direction, channel, permitted stages and ordered field types. The validation pass checks tags before protobuf merges singular fields. Numeric layouts use u for uint32, n for uint64 and i for sint32. Length-delimited layouts use s for UTF-8, b for bytes and M for embedded Motion. Keep touchdroid_v1.proto, registry.inc and tests in sync.

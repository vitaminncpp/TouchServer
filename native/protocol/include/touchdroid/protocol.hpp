#pragma once

#include <array>
#include <cstdint>
#include <vector>

namespace touchdroid::protocol {
using Bytes = std::vector<std::uint8_t>;
using DeviceId = std::array<std::uint8_t, 32>;

// Logical channels only. These enum values are never serialized.
enum class Channel { control, ordered_input, clipboard, motion };

struct Envelope {
    Channel channel;
    Bytes payload;
};

struct PointerDelta {
    std::int32_t x;
    std::int32_t y;
};
} // namespace touchdroid::protocol

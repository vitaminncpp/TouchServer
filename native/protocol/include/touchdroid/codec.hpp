#pragma once

#include <touchdroid/protocol.hpp>
#include <touchdroid_v1.pb.h>

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <variant>

namespace touchdroid::protocol {
namespace v1 = ::touchdroid::wire::v1;

enum class Party { android, desktop, either };
// The connection owner supplies the expected step. Only the selected proof
// branch can follow Challenge. Each admission and each pairing use a new owner.
enum class Stage {
    pair_start, challenge, qr_proof, share_a, share_b, confirm_a, confirm_b,
    approval, hello, ready, active, closed
};

struct PendingClipboard {
    std::uint64_t request;
    bool read;
};

struct Context {
    Party sender;
    Stage stage;
    std::optional<PendingClipboard> pending = std::nullopt;
    // Optional during isolated decoding. Admission supplies the negotiated mask.
    std::optional<std::uint32_t> negotiated_features = std::nullopt;
};

enum class Kind : std::uint32_t {
#define TD_KIND(id, type, ...) type = id,
#include <touchdroid/registry.inc>
#undef TD_KIND
};

using Message = std::variant<std::monostate
#define TD_KIND(id, type, ...) , v1::type
#include <touchdroid/registry.inc>
#undef TD_KIND
>;

struct Rule {
    Kind kind;
    Party sender;
    Channel channel;
    std::uint32_t stages;
    std::string_view fields;
    bool allows(Context context) const noexcept;
};

const Rule* lookup(std::uint32_t kind) noexcept;
const Rule* describe(const Message& message) noexcept;
std::size_t envelope_limit(Channel channel) noexcept;

struct Packet {
    Channel channel;
    std::string bytes; // Includes the stream prefix only on reliable channels.
};
std::optional<Packet> encode(const Message& message, Context context);

enum class Status { incomplete, delivered, close, dropped };
enum class CloseCode : std::uint32_t { incompatible = 1, malformed = 6 };
struct Event {
    Status status;
    std::optional<CloseCode> reason;
    Message message;
};

Event datagram(std::string_view bytes, Context context);

// One instance per inbound QUIC stream. consume removes at most one frame
// from input. Update context after delivery, then feed any remaining bytes.
// A reliable error is terminal. Discard the reader during connection teardown.
class StreamReader {
public:
    explicit StreamReader(std::uint64_t stream_id);
    ~StreamReader();
    Event consume(std::string_view& input, Context context);
    Event unexpected_end();

private:
    Event fail(CloseCode reason);
    std::optional<Channel> channel_;
    std::optional<CloseCode> failure_;
    std::array<std::uint8_t, 4> prefix_{};
    std::size_t prefix_used_ = 0;
    std::size_t expected_ = 0;
    std::string buffer_;
};
} // namespace touchdroid::protocol

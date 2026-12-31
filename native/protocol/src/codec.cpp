#include <touchdroid/codec.hpp>
#include <utf8_validity.h>

#include <algorithm>
#include <iterator>
#include <type_traits>
#include <utility>

namespace touchdroid::protocol {
namespace {
using View = std::string_view;

// Stream 4 can hold up to a MiB of plaintext. clear() alone leaves the
// previous contents in a reusable string allocation.
void erase_text(std::string& text) noexcept {
    volatile char* p = text.data();
    for (std::size_t i = 0; i < text.size(); ++i) p[i] = 0;
}

struct EnvelopeCleanup {
    v1::Envelope& envelope;
    Channel channel;
    ~EnvelopeCleanup() {
        if (channel == Channel::clipboard && envelope.has_body())
            erase_text(*envelope.mutable_body());
    }
};
constexpr std::uint32_t at(Stage stage) { return 1u << static_cast<unsigned>(stage); }
constexpr auto control_stages = at(Stage::hello) | at(Stage::ready) | at(Stage::active);
constexpr Rule rules[] = {
#define TD_KIND(id, type, sender, channel, stages, layout) \
    {Kind::type, Party::sender, Channel::channel, stages, layout},
#include <touchdroid/registry.inc>
#undef TD_KIND
};
static_assert(std::size(rules) == 24 && std::variant_size_v<Message> == 25);

bool utf8(View s) {
    return utf8_range::IsStructurallyValid({s.data(), s.size()});
}

// Read without narrowing. Generated uint32 parsers can discard excess high bits.
// Views never outlive the supplied envelope and lengths never drive allocation here.
bool varint(View& in, std::uint64_t& value) {
    value = 0;
    for (unsigned shift = 0; shift < 64 && !in.empty(); shift += 7) {
        const auto b = static_cast<unsigned char>(in.front());
        in.remove_prefix(1);
        if (shift == 63 && b > 1) return false;
        value |= std::uint64_t(b & 127) << shift;
        if (!(b & 128)) return true;
    }
    return false;
}

bool tag(View& in, std::uint32_t& field, unsigned& type) {
    std::uint64_t raw;
    if (!varint(in, raw) || raw < 8 || raw > UINT32_MAX) return false;
    field = static_cast<std::uint32_t>(raw >> 3);
    type = raw & 7;
    return true;
}

bool block(View& in, View& data) {
    std::uint64_t n;
    if (!varint(in, n) || n > in.size()) return false;
    data = in.substr(0, static_cast<std::size_t>(n));
    in.remove_prefix(data.size());
    return true;
}

bool skip_unknown(View& in, std::uint32_t number, unsigned type, unsigned depth = 0) {
    std::uint64_t ignored;
    View bytes;
    switch (type) {
    case 0: return varint(in, ignored);
    case 1:
    case 5: {
        const unsigned width = type == 1 ? 8 : 4;
        if (in.size() < width) return false;
        in.remove_prefix(width);
        return true;
    }
    case 2: return block(in, bytes);
    case 3: // Legacy groups must balance and respect protobuf's recursion bound.
        if (depth >= 100) return false;
        for (;;) {
            std::uint32_t child;
            unsigned wire;
            if (!tag(in, child, wire)) return false;
            if (wire == 4) return child == number;
            if (!skip_unknown(in, child, wire, depth + 1)) return false;
        }
    default: return false;
    }
}

bool scan(View in, View layout) {
    std::uint32_t seen = 0;
    while (!in.empty()) {
        std::uint32_t field;
        unsigned type;
        if (!tag(in, field, type)) return false;
        if (field > layout.size()) {
            if (!skip_unknown(in, field, type)) return false;
            continue;
        }
        const auto bit = 1u << (field - 1);
        if (seen & bit) return false;
        seen |= bit;
        const char expected = layout[field - 1];
        if (expected == 'n' || expected == 'u' || expected == 'i') {
            std::uint64_t n;
            if (type != 0 || !varint(in, n) || (expected != 'n' && n > UINT32_MAX))
                return false;
        } else {
            View bytes;
            if (type != 2 || !block(in, bytes)) return false;
            if (expected == 's' && !utf8(bytes)) return false;
            if (expected == 'M' && !scan(bytes, lookup(static_cast<unsigned>(Kind::Motion))->fields))
                return false;
        }
    }
    return seen == (1u << layout.size()) - 1;
}

bool name_valid(View name) {
    if (name.empty() || name.size() > 64 || !utf8(name)) return false;
    // Unicode Cc comprises C0, DEL and C1 (C2 80 through C2 9F in UTF-8).
    unsigned char previous = 0;
    for (unsigned char c : name) {
        if (c < 32 || c == 127 || (previous == 0xc2 && c >= 0x80 && c <= 0x9f))
            return false;
        previous = c;
    }
    return true;
}

bool text_valid(View text, std::size_t limit) {
    return text.size() <= limit && text.find('\0') == View::npos && utf8(text);
}

bool hid(std::uint32_t k) {
    return (k >= 4 && k <= 0x73) || (k >= 0xe0 && k <= 0xe7);
}

bool motion_valid(const v1::Motion& m) {
    return m.epoch() != 0 && (m.seq() != 0 ||
        (m.x() == 0 && m.y() == 0 && m.scroll_x() == 0 && m.scroll_y() == 0));
}

// Stateful grant, epoch and held-input checks belong to the session dispatcher.
bool valid(const Message& message, Context context) {
    switch (describe(message)->kind) {
    case Kind::PairStart: {
        const auto& m = std::get<v1::PairStart>(message);
        return name_valid(m.name()) && (m.method() == 1 || m.method() == 2);
    }
    case Kind::Challenge: return std::get<v1::Challenge>(message).window().size() == 16;
    case Kind::QrProof: return std::get<v1::QrProof>(message).secret().size() == 32;
    case Kind::PinShareA: {
        const auto& share = std::get<v1::PinShareA>(message).p_a();
        return share.size() == 65 && share[0] == 4;
    }
    case Kind::PinShareB: {
        const auto& share = std::get<v1::PinShareB>(message).p_b();
        return share.size() == 65 && share[0] == 4;
    }
    case Kind::PinConfirmA: return std::get<v1::PinConfirmA>(message).c_a().size() == 32;
    case Kind::PinConfirmB: return std::get<v1::PinConfirmB>(message).c_b().size() == 32;
    case Kind::Paired: return name_valid(std::get<v1::Paired>(message).name());
    case Kind::Hello: return name_valid(std::get<v1::Hello>(message).name());
    case Kind::Ready: {
        const auto& m = std::get<v1::Ready>(message);
        const auto known = m.features() & 127u;
        return name_valid(m.name()) && m.session().size() == 16 &&
               !(m.grants() & ~known) &&
               (!context.negotiated_features || known == (*context.negotiated_features & 127u));
    }
    case Kind::Ping:
    case Kind::Pong: return true;
    case Kind::Stop: return std::get<v1::Stop>(message).reason() <= 10;
    case Kind::Motion: {
        const auto& m = std::get<v1::Motion>(message);
        return motion_valid(m) && m.seq() != 0;
    }
    case Kind::Checkpoint: return motion_valid(std::get<v1::Checkpoint>(message).end());
    case Kind::Button: {
        const auto& m = std::get<v1::Button>(message);
        return motion_valid(m.end()) && m.button() >= 1 && m.button() <= 5 &&
               (m.state() == 1 || m.state() == 2);
    }
    case Kind::Key: {
        const auto& m = std::get<v1::Key>(message);
        return motion_valid(m.end()) && hid(m.usage()) && (m.state() == 1 || m.state() == 2);
    }
    case Kind::Text: {
        const auto& m = std::get<v1::Text>(message);
        return motion_valid(m.end()) && !m.text().empty() && text_valid(m.text(), 4096);
    }
    case Kind::Shortcut: {
        const auto& m = std::get<v1::Shortcut>(message);
        return motion_valid(m.end()) && m.action() >= 1 && m.action() <= 6;
    }
    case Kind::Media: {
        const auto& m = std::get<v1::Media>(message);
        return motion_valid(m.end()) && m.action() >= 1 && m.action() <= 7;
    }
    case Kind::Held: {
        const auto& m = std::get<v1::Held>(message);
        if (!motion_valid(m.end()) || m.buttons() > 31) return false;
        unsigned last = 0;
        for (unsigned char key : m.keys()) {
            if (!hid(key) || key <= last) return false;
            last = key;
        }
        return true;
    }
    case Kind::Read: return !context.pending && std::get<v1::Read>(message).request() != 0;
    case Kind::Write: {
        const auto& m = std::get<v1::Write>(message);
        return !context.pending && m.request() && text_valid(m.text(), 1048576);
    }
    case Kind::Result: {
        const auto& m = std::get<v1::Result>(message);
        return context.pending && m.request() && context.pending->request == m.request() &&
               m.status() <= 4 && text_valid(m.text(), 1048576) &&
               (m.text().empty() || (context.pending->read && m.status() == 0));
    }
    }
    return false;
}

bool compatible(const Message& message) {
    if (auto m = std::get_if<v1::Hello>(&message))
        return m->minor() == 0 && (m->features() & 3) == 3;
    if (auto m = std::get_if<v1::Ready>(&message))
        return m->minor() == 0 && (m->features() & 3) == 3;
    return true;
}

Event close_event(CloseCode reason = CloseCode::malformed) {
    return {Status::close, reason, {}};
}

Event decode(View bytes, Channel channel, Context context) {
    if (bytes.size() > envelope_limit(channel) || !scan(bytes, "ub")) return close_event();
    v1::Envelope envelope;
    EnvelopeCleanup cleanup{envelope, channel};
    if (!envelope.ParseFromArray(bytes.data(), static_cast<int>(bytes.size())))
        return close_event();
    const auto* rule = lookup(envelope.kind());
    if (!rule || rule->channel != channel || !rule->allows(context) ||
        !scan(envelope.body(), rule->fields)) return close_event();

    Message message;
    switch (rule->kind) {
#define TD_KIND(id, type, ...) case Kind::type: \
        if (!message.emplace<v1::type>().ParseFromString(envelope.body())) return close_event(); \
        break;
#include <touchdroid/registry.inc>
#undef TD_KIND
    }
    if (!compatible(message)) return close_event(CloseCode::incompatible);
    if (!valid(message, context)) {
        if (auto w = std::get_if<v1::Write>(&message)) erase_text(*w->mutable_text());
        if (auto r = std::get_if<v1::Result>(&message)) erase_text(*r->mutable_text());
        return close_event();
    }
    return {Status::delivered, std::nullopt, std::move(message)};
}
} // namespace

bool Rule::allows(Context context) const noexcept {
    return (context.sender == Party::android || context.sender == Party::desktop) &&
           (sender == Party::either || sender == context.sender) &&
           context.stage < Stage::closed && (stages & at(context.stage));
}

const Rule* lookup(std::uint32_t kind) noexcept {
    for (const auto& rule : rules)
        if (static_cast<std::uint32_t>(rule.kind) == kind) return &rule;
    return nullptr;
}

const Rule* describe(const Message& message) noexcept {
    const auto index = message.index();
    return index && index <= std::size(rules) ? &rules[index - 1] : nullptr;
}

std::size_t envelope_limit(Channel channel) noexcept {
    switch (channel) {
    case Channel::control: return 4096;
    case Channel::ordered_input: return 8192;
    case Channel::clipboard: return 1049600;
    case Channel::motion: return 256;
    }
    return 0;
}

std::optional<Packet> encode(const Message& message, Context context) {
    const auto* rule = describe(message);
    if (!rule || !rule->allows(context) || !compatible(message) || !valid(message, context))
        return std::nullopt;
    const auto limit = envelope_limit(rule->channel);
    v1::Envelope envelope;
    EnvelopeCleanup cleanup{envelope, rule->channel};
    envelope.set_kind(static_cast<std::uint32_t>(rule->kind));
    auto body = envelope.mutable_body();
    bool serialized = std::visit([&](const auto& m) {
        using T = std::decay_t<decltype(m)>;
        if constexpr (std::is_same_v<T, std::monostate>) return false;
        else return m.ByteSizeLong() <= limit && m.SerializeToString(body);
    }, message);
    if (!serialized || !scan(*body, rule->fields) || envelope.ByteSizeLong() > limit)
        return std::nullopt;
    std::string bytes;
    if (rule->channel != Channel::motion) {
        const auto n = envelope.ByteSizeLong();
        for (int shift : {24, 16, 8, 0}) bytes.push_back(static_cast<char>((n >> shift) & 255));
    }
    if (!envelope.AppendToString(&bytes)) return std::nullopt;
    return Packet{rule->channel, std::move(bytes)};
}

Event datagram(View bytes, Context context) {
    auto result = decode(bytes, Channel::motion, context);
    if (result.status != Status::delivered) return {Status::dropped, std::nullopt, {}};
    return result;
}

StreamReader::StreamReader(std::uint64_t stream_id) {
    switch (stream_id) {
    case 0: channel_ = Channel::control; break;
    case 2: channel_ = Channel::ordered_input; break;
    case 4: channel_ = Channel::clipboard; break;
    default: failure_ = CloseCode::malformed;
    }
}

StreamReader::~StreamReader() {
    if (channel_ == Channel::clipboard) erase_text(buffer_);
}

Event StreamReader::fail(CloseCode reason) {
    if (!failure_) failure_ = reason;
    if (channel_ == Channel::clipboard) erase_text(buffer_);
    buffer_.clear();
    return close_event(*failure_);
}

Event StreamReader::unexpected_end() {
    return fail(CloseCode::malformed);
}

Event StreamReader::consume(View& input, Context context) {
    if (failure_) return close_event(*failure_);
    if (context.stage == Stage::closed ||
        (*channel_ != Channel::control && context.stage != Stage::active) ||
        (*channel_ == Channel::ordered_input && context.sender != Party::android))
        return fail(CloseCode::malformed);

    while (prefix_used_ < prefix_.size() && !input.empty()) {
        prefix_[prefix_used_++] = static_cast<std::uint8_t>(input.front());
        input.remove_prefix(1);
    }
    if (prefix_used_ != prefix_.size()) return {Status::incomplete, std::nullopt, {}};
    if (!expected_) {
        for (auto b : prefix_) expected_ = (expected_ << 8) | b;
        if (!expected_ || expected_ > envelope_limit(*channel_))
            return fail(CloseCode::malformed);
        buffer_.reserve(expected_);
    }
    const auto n = std::min(expected_ - buffer_.size(), input.size());
    if (n) {
        buffer_.append(input.data(), n);
        input.remove_prefix(n);
    }
    if (buffer_.size() < expected_) return {Status::incomplete, std::nullopt, {}};

    auto result = decode(buffer_, *channel_, context);
    if (result.reason) return fail(*result.reason);
    if (*channel_ == Channel::clipboard) erase_text(buffer_);
    buffer_.clear();
    prefix_used_ = expected_ = 0;
    return result;
}
} // namespace touchdroid::protocol

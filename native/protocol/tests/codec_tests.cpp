#include <touchdroid/codec.hpp>

#include <array>
#include <cstdio>
#include <stdexcept>
#include <string_view>

namespace {
using namespace touchdroid::protocol;
using namespace std::literals;
using View = std::string_view;
using std::string;
constexpr Party A = Party::android, D = Party::desktop;
constexpr Context active{A, Stage::active};
constexpr Context result_context{D, Stage::active, PendingClipboard{1, true}};

#define CHECK(test) do { if (!(test)) throw std::runtime_error( \
    "check failed on line " + std::to_string(__LINE__)); } while (false)

string prefix(std::uint32_t length) {
    string out;
    for (int shift : {24, 16, 8, 0}) out += static_cast<char>(length >> shift);
    return out;
}

string frame(View body) { return prefix(static_cast<std::uint32_t>(body.size())) + string(body); }

Event stream(std::uint64_t id, View data, Context context = active) {
    StreamReader reader(id);
    auto e = reader.consume(data, context);
    if (e.status == Status::delivered) CHECK(data.empty());
    return e;
}

void closed(const Event& event, CloseCode code = CloseCode::malformed) {
    CHECK(event.status == Status::close && event.reason == code && event.message.index() == 0);
}
void dropped(const Event& event) {
    CHECK(event.status == Status::dropped && !event.reason && event.message.index() == 0);
}

void fixtures() {
    for (View bytes : {"\x00\x00\x00\x06\x08\x0c\x12\x02\x08\x01"sv,
                       "\x00\x00\x00\x06\x12\x02\x08\x01\x08\x0c"sv}) {
        const auto event = stream(0, bytes);
        CHECK(event.status == Status::delivered);
        const auto& ping = std::get<v1::Ping>(event.message);
        CHECK(ping.has_nonce() && ping.nonce() == 1);
    }
    for (View bytes : {
        "\x08\x14\x12\x0e\x08\x01\x10\x01\x18\x01\x20\x04\x28\x00\x30\x00\x38\x03"sv,
        "\x12\x0e\x38\x03\x30\x00\x28\x00\x20\x04\x18\x01\x10\x01\x08\x01\x08\x14"sv}) {
        const auto event = datagram(bytes, active);
        CHECK(event.status == Status::delivered);
        const auto& m = std::get<v1::Motion>(event.message);
        CHECK(m.has_epoch() && m.epoch() == 1 && m.has_seq() && m.seq() == 1);
        CHECK(m.has_x() && m.x() == -1 && m.has_y() && m.y() == 2);
        CHECK(m.has_scroll_x() && m.scroll_x() == 0 && m.has_scroll_y() && m.scroll_y() == 0);
        CHECK(m.has_time_us() && m.time_us() == 3);
    }
}

// Build test bytes independently of generated messages or the codec registry.
string number(std::uint64_t n) {
    string out;
    while (n >= 128) {
        out.push_back(static_cast<char>(128 | (n & 127)));
        n >>= 7;
    }
    out.push_back(static_cast<char>(n));
    return out;
}

string u(unsigned tag, std::uint64_t value) { return number(tag * 8) + number(value); }
string b(unsigned tag, View value) {
    return number(tag * 8 + 2) + number(value.size()) + string(value);
}
string envelope(unsigned kind, View body) { return u(1, kind) + b(2, body); }

const string motion = u(1, 1) + u(2, 1) + u(3, 1) + u(4, 4) + u(5, 0) + u(6, 0) + u(7, 3);
const string end_motion = b(1, motion);
const string ping = frame(envelope(12, u(1, 1)));

struct Sample {
    unsigned kind;
    Context context;
    Channel channel;
    string body;
};

string unhex(View text) {
    string bytes;
    auto digit = [](char ch) { return ch <= '9' ? ch - '0' : ch - 'a' + 10; };
    for (std::size_t i = 0; i < text.size(); i += 2)
        bytes.push_back(static_cast<char>(digit(text[i]) * 16 + digit(text[i + 1])));
    return bytes;
}

void registry() {
    constexpr auto control = Channel::control, input = Channel::ordered_input;
    constexpr auto clipboard = Channel::clipboard;
    const string label = b(1, "Phone");
    const string hello = u(1, 0) + b(2, "Desktop");
    // Shares and tags from RFC 9382 Appendix B. Only the provider checks points.
    const Sample samples[] = {
        {1, {A, Stage::pair_start}, control, label + u(2, 1)},
        {2, {D, Stage::challenge}, control, b(1, string(16, 'w'))},
        {3, {A, Stage::qr_proof}, control, b(1, string(32, 'q'))},
        {4, {A, Stage::share_a}, control, b(1, unhex(
            "04a56fa807caaa53a4d28dbb9853b9815c61a411118a6fe516a8798434751470"
            "f9010153ac33d0d5f2047ffdb1a3e42c9b4e6be662766e1eeb4116988ede5f912c"))},
        {5, {D, Stage::share_b}, control, b(1, unhex(
            "0406557e482bd03097ad0cbaa5df82115460d951e3451962f1eaf4367a420676"
            "d09857ccbc522686c83d1852abfa8ed6e4a1155cf8f1543ceca528afb591a1e0b7"))},
        {6, {A, Stage::confirm_a}, control, b(1, unhex(
            "58ad4aa88e0b60d5061eb6b5dd93e80d9c4f00d127c65b3b35b1b5281fee38f0"))},
        {7, {D, Stage::confirm_b}, control, b(1, unhex(
            "d3e2e547f1ae04f2dbdbf0fc4b79f8ecff2dff314b5d32fe9fcef2fb26dc459b"))},
        {8, {D, Stage::approval}, control, label},
        {10, {A, Stage::hello}, control, hello + u(3, 127)},
        {11, {D, Stage::ready}, control, hello + b(3, string(16, 's')) + u(4, 127) + u(5, 31)},
        {12, active, control, u(1, 0)},
        {13, active, control, u(1, UINT64_MAX)},
        {14, active, control, u(1, 0)},
        {20, active, Channel::motion, motion},
        {21, active, input, end_motion},
        {22, active, input, end_motion + u(2, 5) + u(3, 2)},
        {23, active, input, end_motion + u(2, 0xe7) + u(3, 1)},
        {24, active, input, end_motion + b(2, "\xf0\x9f\x91\x8b")},
        {25, active, input, end_motion + u(2, 6)},
        {26, active, input, end_motion + u(2, 7)},
        {27, active, input, end_motion + u(2, 31) + b(3, "\x04\x73\xe0\xe7")},
        {30, active, clipboard, u(1, 1)},
        {31, active, clipboard, u(1, 1) + b(2, "")},
        {32, result_context, clipboard, u(1, 1) + u(2, 0) + b(3, "read")}
    };
    static_assert(std::size(samples) == 24);
    unsigned exchanges = 0;
    for (const auto& s : samples) {
        const auto payload = envelope(s.kind, s.body);
        const auto framed = frame(payload);
        const bool both = s.kind >= 12 && s.kind <= 14;
        const bool unreliable = s.channel == Channel::motion;
        const auto id = s.channel == control ? 0 : s.channel == input ? 2 : 4;
        auto receive = [&](Context c) {
            return unreliable ? datagram(payload, c) : stream(id, framed, c);
        };
        auto reject = [&](Context c) {
            if (unreliable) dropped(receive(c));
            else closed(receive(c));
        };
        for (auto sender : {A, D}) {
            auto ctx = s.context;
            ctx.sender = sender;
            if (sender != s.context.sender && !both) {
                reject(ctx);
                continue;
            }
            const auto event = receive(ctx);
            CHECK(event.status == Status::delivered);
            CHECK(describe(event.message) == lookup(s.kind));
            const auto packet = encode(event.message, ctx);
            CHECK(packet && packet->channel == s.channel);
            // Exact re-encoding of canonical fixtures checks every tag and value.
            CHECK(packet->bytes == (unreliable ? payload : framed));
            ctx.stage = Stage::closed;
            CHECK(!encode(event.message, ctx));
            ++exchanges;
        }
        auto wrong = s.context;
        wrong.stage = wrong.stage == Stage::active ? Stage::challenge : Stage::active;
        reject(wrong);
        for (int stream_id : {0, 2, 4, 6})
            if (unreliable || stream_id != id) closed(stream(stream_id, framed, s.context));
        if (!unreliable) dropped(datagram(payload, s.context));
    }
    CHECK(exchanges == 27);
    CHECK(!lookup(0) && !lookup(9) && !lookup(255) && !describe(Message{}));
}

void framing() {
    for (std::size_t split = 0; split < ping.size(); ++split) {
        StreamReader reader(0);
        View head = View(ping).substr(0, split), tail = View(ping).substr(split);
        CHECK(reader.consume(head, active).status == Status::incomplete && head.empty());
        CHECK(reader.consume(tail, active).status == Status::delivered && tail.empty());
        CHECK(reader.consume(tail, active).status == Status::incomplete);
        closed(reader.unexpected_end());
    }
    const auto joined = ping + ping + ping.substr(0, 3);
    View input = joined;
    StreamReader reader(0);
    CHECK(reader.consume(input, active).status == Status::delivered && input.size() == ping.size() + 3);
    CHECK(reader.consume(input, active).status == Status::delivered && input.size() == 3);
    CHECK(reader.consume(input, active).status == Status::incomplete && input.empty());
    closed(reader.unexpected_end());
    input = ping;
    closed(reader.consume(input, active));
    CHECK(input.size() == ping.size());

    const auto invalid = prefix(0) + ping;
    input = invalid;
    StreamReader blocked(0);
    closed(blocked.consume(input, active));
    CHECK(input == ping);
    closed(blocked.consume(input, active));
    CHECK(input == ping);

    // A coalesced pair of proof messages must use the caller's updated stage.
    const auto messages = frame(envelope(1, b(1, "Phone") + u(2, 1))) +
                          frame(envelope(3, b(1, string(32, 'q'))));
    input = messages;
    StreamReader pair(0);
    CHECK(pair.consume(input, {A, Stage::pair_start}).status == Status::delivered);
    CHECK(pair.consume(input, {A, Stage::qr_proof}).status == Status::delivered && input.empty());
    closed(stream(2, ""sv, {A, Stage::hello}));
    closed(stream(4, ""sv, {A, Stage::ready}));
    closed(stream(1, ""sv));
    dropped(datagram(ping, active));
}

string padded(unsigned kind, View body, std::size_t size) {
    auto out = envelope(kind, body);
    for (unsigned header = 2; header <= 6; ++header) {
        const auto field = b(9, string(size - out.size() - header, 'p'));
        if (out.size() + field.size() == size) return out + field;
    }
    throw std::runtime_error("fixture length");
}

void bounds() {
    struct Limit { unsigned id, kind, max; string body; };
    for (const Limit& test : {Limit{0, 12, 4096, u(1, 1)},
                              Limit{2, 21, 8192, end_motion},
                              Limit{4, 30, 1049600, u(1, 1)}}) {
        auto exact = padded(test.kind, test.body, test.max);
        CHECK(stream(test.id, frame(exact)).status == Status::delivered);
        closed(stream(test.id, prefix(0)));
        closed(stream(test.id, prefix(test.max + 1)));
        closed(stream(test.id, prefix(UINT32_MAX)));
        closed(stream(test.id, frame(padded(test.kind, test.body, test.max + 1))));
    }
    CHECK(datagram(padded(20, motion, 256), active).status == Status::delivered);
    dropped(datagram(padded(20, motion, 257), active));
    dropped(datagram({}, active));
    for (auto size : {0u, 1u, 64u, 65u}) {
        const auto e = stream(0, frame(envelope(1, b(1, string(size, 'a')) + u(2, 2))),
                              {A, Stage::pair_start});
        if (size == 1 || size == 64) CHECK(e.status == Status::delivered);
        else closed(e);
    }
    for (auto size : {0u, 1u, 4096u, 4097u}) {
        const auto e = stream(2, frame(envelope(24, end_motion + b(2, string(size, 'x')))));
        if (size == 1 || size == 4096) CHECK(e.status == Status::delivered);
        else closed(e);
    }
    for (auto size : {0u, 1048576u, 1048577u}) {
        string text(size, 'x');
        auto write = stream(4, frame(envelope(31, u(1, 1) + b(2, text))));
        auto result = stream(4, frame(envelope(32, u(1, 1) + u(2, 0) + b(3, text))), result_context);
        if (size <= 1048576) {
            CHECK(write.status == Status::delivered && result.status == Status::delivered);
            CHECK(encode(write.message, active) && encode(result.message, result_context));
        } else {
            closed(write);
            closed(result);
        }
    }
    for (auto kind : {2u, 3u, 4u, 5u, 6u, 7u}) {
        const auto* rule = lookup(kind);
        const Context ctx{rule->sender, static_cast<Stage>(kind - 1)};
        const auto length = kind == 2 ? 16 : kind == 4 || kind == 5 ? 65 : 32;
        for (int n : {0, length - 1, length + 1})
            closed(stream(0, frame(envelope(kind, b(1, string(n, 4)))), ctx));
    }
}

void malformed() {
    const auto canonical = envelope(12, u(1, 1));
    for (const auto& bad : {
        u(1, 12), b(2, u(1, 1)), envelope(12, ""), envelope(9, u(1, 1)),
        canonical + u(1, 12), canonical + b(2, ""), envelope(12, u(1, 1) + u(1, 2)),
        u(1, 12) + u(2, 1), envelope(12, b(1, "")), canonical + u(0, 1),
        canonical + number(8 * 3 + 6), canonical + number(8 * 3 + 4),
        canonical + number(8 * 3 + 3) + number(8 * 4 + 4),
        canonical + string("\x19\x01", 2), canonical + string("\x1d\x01", 2),
        canonical + string("\x1a\xff\xff\xff\xff\x0f", 6),
        canonical + string("\x80", 1), canonical + number(std::uint64_t{1} << 32),
        canonical + string(101, '\x1b') + string(101, '\x1c'),
        u(1, UINT64_C(0x10000000c)) + b(2, u(1, 1)),
        envelope(12, string("\x08") + string(9, '\x80') + string("\x02"))})
        closed(stream(0, frame(bad)));

    const auto unknown = u(8, 123) + b(9, "") + string("\x51") + string(8, 'q') +
                         string("\x5d") + string(4, 'r') + string("\x63\x08\x01\x64");
    CHECK(stream(0, frame(canonical + unknown + unknown)).status == Status::delivered);
    CHECK(stream(0, frame(envelope(12, unknown + u(1, 0)))).status == Status::delivered);
    for (const auto& invalid : {motion + u(1, 1), motion + b(3, ""), motion.substr(2),
             motion.substr(0, 4) + u(3, UINT64_C(0x100000000)) + motion.substr(6)}) {
        dropped(datagram(envelope(20, invalid), active));
        closed(stream(2, frame(envelope(21, b(1, invalid)))));
    }
    closed(stream(2, frame(envelope(21, end_motion + end_motion))));
    dropped(datagram(envelope(20, motion) + u(1, 20), active));
    dropped(datagram(envelope(20, motion), {A, Stage::hello}));
    CHECK(datagram(envelope(20, motion + unknown), active).status == Status::delivered);
    for (View bad : {"\xc0\x80"sv, "\xed\xa0\x80"sv, "\xf4\x90\x80\x80"sv,
                     "\xf0\x9f"sv, "\x80"sv, "a\0b"sv}) {
        closed(stream(0, frame(envelope(8, b(1, bad))), {D, Stage::approval}));
        closed(stream(2, frame(envelope(24, end_motion + b(2, bad)))));
        closed(stream(4, frame(envelope(31, u(1, 1) + b(2, bad)))));
    }
}

void values() {
    auto input = [](unsigned kind, View rest) {
        return stream(2, frame(envelope(kind, end_motion + string(rest))));
    };
    for (View label : {"\n"sv, "\x7f"sv, "\xc2\x80"sv, "\xc2\x9f"sv})
        closed(stream(0, frame(envelope(8, b(1, label))), {D, Stage::approval}));
    closed(stream(0, frame(envelope(1, b(1, "Phone") + u(2, 3))), {A, Stage::pair_start}));
    closed(stream(0, frame(envelope(4, b(1, string(65, 2)))), {A, Stage::share_a}));
    auto hello = [](unsigned minor, unsigned features) {
        return stream(0, frame(envelope(10, u(1, minor) + b(2, "P") + u(3, features))),
                      {A, Stage::hello});
    };
    closed(hello(1, 127), CloseCode::incompatible);
    closed(hello(0, 2), CloseCode::incompatible);
    CHECK(hello(0, 131).status == Status::delivered);
    auto ready = [](unsigned session, unsigned features, unsigned grants) {
        return stream(0, frame(envelope(11, u(1, 0) + b(2, "D") + b(3, string(session, 'x')) +
                      u(4, features) + u(5, grants))), {D, Stage::ready, std::nullopt, 3});
    };
    CHECK(ready(16, 3, 0).status == Status::delivered);
    closed(ready(15, 3, 3));
    closed(ready(17, 3, 3));
    closed(ready(16, 3, 4));
    closed(ready(16, 131, 128));
    closed(ready(16, 7, 3));
    closed(stream(0, frame(envelope(14, u(1, 11)))));
    CHECK(stream(0, frame(envelope(14, u(1, 10))), {D, Stage::ready}).status == Status::delivered);
    closed(stream(0, frame(envelope(14, u(1, 0))), {D, Stage::approval}));
    for (auto v : {0, 6}) closed(input(22, u(2, v) + u(3, 1)));
    for (auto v : {3, 0x74, 0xdf, 0xe8}) closed(input(23, u(2, v) + u(3, 1)));
    for (auto v : {0, 3}) {
        closed(input(22, u(2, 1) + u(3, v)));
        closed(input(23, u(2, 4) + u(3, v)));
    }
    for (auto v : {0, 7}) closed(input(25, u(2, v)));
    for (auto v : {0, 8}) closed(input(26, u(2, v)));
    for (View keys : {"\x04\x04"sv, "\x05\x04"sv, "\x74"sv})
        closed(input(27, u(2, 0) + b(3, keys)));
    closed(input(27, u(2, 32) + b(3, "")));
    CHECK(input(27, u(2, 0) + b(3, "")).status == Status::delivered);
    const auto idle = u(1, 1) + u(2, 0) + u(3, 0) + u(4, 0) + u(5, 0) + u(6, 0) + u(7, 3);
    dropped(datagram(envelope(20, idle), active));
    CHECK(stream(2, frame(envelope(21, b(1, idle)))).status == Status::delivered);
    closed(stream(2, frame(envelope(21, b(1, u(1, 1) + u(2, 0) + motion.substr(4))))));
    dropped(datagram(envelope(20, u(1, 0) + motion.substr(2)), active));
    closed(stream(4, frame(envelope(30, u(1, 0)))));
    closed(stream(4, frame(envelope(30, u(1, 2))), {A, Stage::active, PendingClipboard{1, true}}));
    auto result = [](std::uint64_t id, unsigned status, View text, Context ctx) {
        return stream(4, frame(envelope(32, u(1, id) + u(2, status) + b(3, text))), ctx);
    };
    closed(result(1, 0, "", {D, Stage::active}));
    closed(result(2, 0, "", result_context));
    closed(result(1, 5, "", result_context));
    closed(result(1, 1, "data", result_context));
    closed(result(1, 0, "data", {D, Stage::active, PendingClipboard{1, false}}));
    CHECK(result(1, 4, "", result_context).status == Status::delivered);
    v1::Ping empty;
    CHECK(!encode(empty, active));
    CHECK(!encode(Message{}, active));
}

}

int main(int argc, char** argv) {
    try {
        if (argc != 2) return 2;
        View test = argv[1];
        if (test == "fixtures") fixtures();
        else if (test == "registry") registry();
        else if (test == "framing") framing();
        else if (test == "bounds") bounds();
        else if (test == "malformed") malformed();
        else if (test == "values") values();
        else return 2;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "%s\n", e.what());
        return 1;
    }
    return 0;
}

#include "touchdroid_v1.pb.h"
#include <google/protobuf/io/coded_stream.h>
#include <google/protobuf/runtime_version.h>

#include <cstdint>
#include <cstdio>
#include <stdexcept>
#include <string>
#include <string_view>

using namespace touchdroid::wire::v1;
using namespace std::literals;

namespace {
static_assert(PROTOBUF_VERSION == 7037001, "Expected C++ runtime 7.37.1");

void check(bool condition, const char* name) {
    if (!condition) throw std::runtime_error(name);
}

// Only the two wire types used by the fixtures. Phase 03 owns the full validator.
// Check both number and type before a generated parser can merge singular tags.
bool unique_tags(std::string_view bytes, bool envelope) {
    if (bytes.empty() || bytes.size() > 4096) return false;
    google::protobuf::io::CodedInputStream input(
        reinterpret_cast<const uint8_t*>(bytes.data()), static_cast<int>(bytes.size()));
    bool first = false, second = false;
    while (input.BytesUntilLimit() > 0) {
        const uint32_t tag = input.ReadTag();
        const uint32_t field = tag >> 3;
        if (!field) return false;
        if (field == 1) {
            if (first || tag != 8) return false;
            first = true;
        } else if (envelope && field == 2) {
            if (second || tag != 18) return false;
            second = true;
        }

        if ((tag & 7) == 0) {
            uint64_t ignored;
            if (!input.ReadVarint64(&ignored)) return false;
        } else if ((tag & 7) == 2) {
            int length;
            if (!input.ReadVarintSizeAsInt(&length) || !input.Skip(length)) return false;
        } else {
            return false;
        }
    }
    return first && (!envelope || second);
}

void presence() {
    Envelope envelope;
    check(!envelope.has_kind() && !envelope.has_body(), "absent envelope fields");
    envelope.set_kind(0);
    envelope.set_body("");
    Envelope parsed;
    check(parsed.ParseFromString(envelope.SerializeAsString()) &&
          parsed.has_kind() && parsed.kind() == 0 &&
          parsed.has_body() && parsed.body().empty(), "zero and empty presence");
    Ping ping;
    check(!ping.has_nonce(), "absent nonce");
    ping.set_nonce(0);
    check(ping.SerializeAsString() == std::string("\x08\x00", 2), "present zero nonce");
}

void ping_fixture() {
    // Independent stream-0 fixture after removing its four-byte length.
    for (auto bytes : {"\x08\x0c\x12\x02\x08\x01"sv,
                       "\x12\x02\x08\x01\x18\x00\x08\x0c"sv}) {
        Envelope envelope;
        Ping ping;
        check(unique_tags(bytes, true) && envelope.ParseFromArray(bytes.data(),
              static_cast<int>(bytes.size())) && envelope.kind() == 12, "envelope tags");
        check(unique_tags(envelope.body(), false) && ping.ParseFromString(envelope.body()) &&
              ping.has_nonce() && ping.nonce() == 1, "ping nonce");
    }
}

void raw_tags() {
    check(!unique_tags("\x08\x0c\x08\x0d\x12\x00"sv, true), "duplicate kind");
    check(!unique_tags("\x08\x0c\x12\x00\x12\x00"sv, true), "duplicate body");
    check(!unique_tags("\x08\x0c\x10\x01"sv, true), "wrong body wire type");
    check(!unique_tags("\x08\x0c\x12\x02\x08"sv, true), "short body");
    check(!unique_tags("\x08\x0c"sv, true), "absent body");
    constexpr auto duplicate = "\x08\x01\x08\x02"sv;
    check(!unique_tags(duplicate, false), "duplicate nonce");
    // Demonstrate the information loss if the pre-check is skipped.
    Ping merged;
    check(merged.ParseFromArray(duplicate.data(), static_cast<int>(duplicate.size())) &&
          merged.nonce() == 2, "generated last-value behavior");
}
} // namespace

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    try {
        std::string_view name = argv[1];
        if (name == "presence") presence();
        else if (name == "ping") ping_fixture();
        else if (name == "tags") raw_tags();
        else return 2;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "Protobuf check failed: %s\n", error.what());
        return 1;
    }
    return 0;
}

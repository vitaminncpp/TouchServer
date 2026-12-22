#pragma once
#include <touchdroid/runtime.hpp>
#include <deque>
#include <map>
#include <stdexcept>
#include <utility>

namespace touchdroid::test {
struct ManualClock final : receiver::Clock {
    using Time = std::chrono::steady_clock::time_point;
    Time value{};
    Time now() const noexcept override { return value; }
    void advance(Time::duration delta) {
        if (delta < Time::duration::zero()) {
            throw std::invalid_argument("Clock cannot go backwards");
        }
        value += delta;
    }
};

struct TestIdentity final : receiver::Identity {
    protocol::DeviceId device_id() const override { return {42}; }
};

struct MemoryStore final : receiver::TrustStore {
    std::map<protocol::DeviceId, receiver::PeerRecord> records;

    std::optional<receiver::PeerRecord> find(const protocol::DeviceId& id) const override {
        const auto it = records.find(id);
        if (it == records.end()) return std::nullopt;
        return it->second;
    }
    bool save(const protocol::DeviceId& id, const receiver::PeerRecord& record) override {
        records.insert_or_assign(id, record);
        return true;
    }
    bool forget(const protocol::DeviceId& id) override {
        return records.erase(id) != 0;
    }
};

// External observation survives adapter destruction. No OS handles or sockets.
struct Trace {
    int closes{}, releases{}, cancellations{};
    std::vector<protocol::PointerDelta> movements;
};

struct MemoryPeer final : transport::Peer {
    explicit MemoryPeer(Trace& trace) : trace(trace) {}
    Trace& trace;
    bool closed{};
    std::deque<protocol::Envelope> incoming, outgoing;

    bool send(protocol::Envelope message) override {
        if (closed) return false;
        outgoing.push_back(std::move(message));
        return true;
    }
    std::optional<protocol::Envelope> try_receive() override {
        if (closed || incoming.empty()) return std::nullopt;
        auto message = std::move(incoming.front());
        incoming.pop_front();
        return message;
    }
    void close() noexcept override {
        ++trace.closes;
        closed = true;
        incoming.clear();
        outgoing.clear();
    }
};

struct RecordingInput final : receiver::Input {
    explicit RecordingInput(Trace& trace) : trace(trace) {}
    Trace& trace;
    bool move(protocol::PointerDelta delta) override {
        trace.movements.push_back(delta);
        return true;
    }
    void release_owned() noexcept override { ++trace.releases; }
};

struct MemoryClipboard final : receiver::Clipboard {
    explicit MemoryClipboard(Trace& trace) : trace(trace) {}
    Trace& trace;
    std::optional<std::string> text;
    std::optional<std::string> read_text() override { return text; }
    bool write_text(std::string_view value) override {
        text = std::string(value);
        return true;
    }
    void cancel() noexcept override {
        ++trace.cancellations;
        text.reset();
    }
};
} // namespace touchdroid::test

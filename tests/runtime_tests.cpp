#include "fakes.hpp"
#include <iostream>

namespace {
using namespace touchdroid;
using namespace touchdroid::test;
using namespace std::chrono_literals;

// Keep checks active in Release and report only static assertion labels.
void check(bool ok, const char* label) {
    if (!ok) throw std::runtime_error(label);
}

void test_clock() {
    ManualClock clock;
    const auto start = clock.now();
    clock.advance(250ms);
    bool rejected = false;
    try { clock.advance(-1ms); }
    catch (const std::invalid_argument&) { rejected = true; }
    check(rejected && clock.now() == start + 250ms, "monotonic time");
}

void test_peer() {
    Trace trace;
    MemoryPeer peer(trace);
    check(!peer.try_receive(), "empty receive");
    peer.incoming.push_back({protocol::Channel::control, {1, 2}});
    peer.incoming.push_back({protocol::Channel::motion, {3}});
    auto first = peer.try_receive();
    check(first && first->channel == protocol::Channel::control, "FIFO");
    check(peer.send(*first) && peer.outgoing.front().payload == protocol::Bytes{1, 2},
          "outgoing data");
    peer.close();
    check(!peer.try_receive() && !peer.send(*first) && peer.outgoing.empty(), "closed peer");
}

void test_input() {
    Trace trace;
    RecordingInput input(trace);
    check(input.move({-4, 8}), "record movement");
    check(trace.movements.size() == 1 && trace.movements[0].x == -4 &&
          trace.movements[0].y == 8, "signed deltas");
}

void test_clipboard() {
    Trace trace;
    MemoryClipboard clipboard(trace);
    check(!clipboard.read_text(), "initial state");
    check(clipboard.write_text("synthetic") && clipboard.read_text() == "synthetic", "copy");
    clipboard.cancel();
    check(!clipboard.read_text(), "clipboard cleanup");
}

void test_trust() {
    TestIdentity identity;
    MemoryStore store;
    const auto id = identity.device_id();
    check(!store.find(id), "unknown peer");
    check(store.save(id, {"test", 31}) && store.save(id, {"test", 3}), "save grants");
    const auto updated = store.find(id);
    check(updated && updated->grants == 3, "replace grants");
    check(store.forget(id) && !store.find(id), "forget peer");
}

void test_lifetime(bool explicit_stop) {
    ManualClock clock;
    TestIdentity identity;
    MemoryStore store;
    Trace trace;
    {
        receiver::Runtime runtime({clock, identity, store},
            std::make_unique<MemoryPeer>(trace), std::make_unique<RecordingInput>(trace),
            std::make_unique<MemoryClipboard>(trace));
        check(!runtime.stopped(), "initial lifetime");
        if (explicit_stop) {
            runtime.stop();
            runtime.stop();
            check(runtime.stopped(), "stop state");
        }
    }
    check(trace.releases == 1 && trace.closes == 1 && trace.cancellations == 1,
          "exactly one cleanup per adapter");
    check(trace.movements.empty(), "no implicit dispatch");
    check(clock.now() == ManualClock::Time{} && store.records.empty(), "host services survive");
}
} // namespace

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    const std::string_view name(argv[1]);
    try {
        if (name == "clock") test_clock();
        else if (name == "peer") test_peer();
        else if (name == "input") test_input();
        else if (name == "clipboard") test_clipboard();
        else if (name == "trust") test_trust();
        else if (name == "shutdown") test_lifetime(true);
        else if (name == "destruction") test_lifetime(false);
        else return 2;
    } catch (const std::exception& error) {
        std::cerr << "Failed check: " << error.what() << '\n';
        return 1;
    }
    return 0;
}

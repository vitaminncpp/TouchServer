#include <touchdroid/session.hpp>
#include <iostream>
#include <stdexcept>
#include <string_view>

namespace {
using namespace touchdroid;
using namespace touchdroid::receiver;
using namespace std::chrono_literals;

void check(bool ok, const char* label) {
    if (!ok) throw std::runtime_error(label);
}

AdmissionRequest base_req(protocol::DeviceId id = {1}) {
    AdmissionRequest r{};
    r.network_generation = 1;
    r.peer_id = id;
    r.peer_label = "Synthetic Phone";
    r.peer_address = "127.0.0.1";
    r.hello_minor = 0;
    r.hello_features = session::feature_all;
    r.implemented_features = session::feature_all;
    r.stored_grants = 31;
    r.eligible = true;
    r.session_id = {1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16};
    return r;
}

void test_matrix() {
    auto t0 = SessionController::Clock::now();
    SessionController ctrl;

    // 127/31
    auto r = base_req();
    auto ticket = ctrl.try_reserve(t0, r);
    check(ticket.admitted && ticket.features == 127 && ticket.grants == 31, "127/31 reserve");
    check(!ctrl.snapshot().occupied(), "not published until Ready commits");
    check(ctrl.commit_ready(t0, ticket.generation, true, 31), "commit 127/31");
    check(ctrl.snapshot().state == SessionState::connected &&
          ctrl.snapshot().features == 127 && ctrl.snapshot().grants == 31, "snapshot 127/31");
    check(ctrl.authorize(ticket.generation, session::feature_pointer, 31), "allow pointer");
    check(!ctrl.authorize(ticket.generation, session::feature_clip_read, 31), "deny clipboard read");
    check(ctrl.terminate(ticket.generation, session::close_normal), "terminate 127/31");

    // 3/3 minimum peer and desktop
    r.hello_features = session::feature_mandatory;
    r.implemented_features = session::feature_mandatory;
    r.stored_grants = 127;
    ticket = ctrl.try_reserve(t0, r);
    check(ticket.admitted && ticket.features == 3 && ticket.grants == 3, "3/3");
    check(ctrl.commit_ready(t0, ticket.generation, true, 127), "commit 3/3");
    check(!ctrl.authorize(ticket.generation, session::feature_keyboard, 127), "deny unnegotiated");
    ctrl.terminate(ticket.generation, session::close_normal);

    // Unknown feature bits ignored
    r = base_req();
    r.hello_features = 0xFFFFFF80u | 127u;
    ticket = ctrl.try_reserve(t0, r);
    check(ticket.admitted && ticket.features == 127 && ticket.grants == 31, "ignore unknown bits");
    ctrl.rollback_reservation(ticket.generation);
    check(!ctrl.slot_occupied(), "rollback frees slot");

    // Missing mandatory bits from Hello or implemented -> code 1
    for (std::uint32_t bad : {0u, 1u, 2u, 124u}) {
        r = base_req();
        r.hello_features = bad;
        ticket = ctrl.try_reserve(t0, r);
        check(!ticket.admitted && ticket.reject_code == session::close_incompatible, "missing hello mandatory");

        r = base_req();
        r.implemented_features = bad;
        ticket = ctrl.try_reserve(t0, r);
        check(!ticket.admitted && ticket.reject_code == session::close_incompatible, "missing desktop mandatory");
    }

    // Wrong minor version -> code 1
    r = base_req();
    r.hello_minor = 1;
    ticket = ctrl.try_reserve(t0, r);
    check(!ticket.admitted && ticket.reject_code == session::close_incompatible, "minor != 0");

    // Each grant disabled individually
    for (unsigned bit = 0; bit < 7; ++bit) {
        std::uint32_t mask = 127u ^ (1u << bit);
        r = base_req();
        r.stored_grants = mask;
        ticket = ctrl.try_reserve(t0, r);
        check(ticket.admitted && ticket.features == 127 && ticket.grants == mask, "grant disabled");
        check(ctrl.commit_ready(t0, ticket.generation, true, mask), "commit disabled");
        check(!ctrl.authorize(ticket.generation, 1u << bit, mask), "denied bit enforced");
        ctrl.terminate(ticket.generation, session::close_normal);
    }

    // Zero effective grants admitted, occupies slot, control allowed only
    r = base_req();
    r.stored_grants = 0;
    ticket = ctrl.try_reserve(t0, r);
    check(ticket.admitted && ticket.features == 127 && ticket.grants == 0, "zero grants admitted");
    check(ctrl.commit_ready(t0, ticket.generation, true, 0), "commit zero grants");
    check(ctrl.slot_occupied() && ctrl.authorize_control(ticket.generation), "zero grants occupies slot");
    for (unsigned bit = 0; bit < 7; ++bit)
        check(!ctrl.authorize(ticket.generation, 1u << bit, 0), "zero grants denies all ops");
    ctrl.terminate(ticket.generation, session::close_normal);

    // Ineligible peer
    r = base_req();
    r.eligible = false;
    r.ineligible_code = session::close_paused;
    ticket = ctrl.try_reserve(t0, r);
    check(!ticket.admitted && ticket.reject_code == session::close_paused, "ineligible code");

    // Failed commit rolls back automatically
    r = base_req();
    ticket = ctrl.try_reserve(t0, r);
    check(ticket.admitted && !ctrl.commit_ready(t0, ticket.generation, true, 15), "grant changed during commit");
    check(!ctrl.slot_occupied(), "slot released after failed commit");
    ticket = ctrl.try_reserve(t0, r);
    check(ticket.admitted && !ctrl.commit_ready(t0, ticket.generation, false, 31), "ineligible during commit");
    check(!ctrl.slot_occupied(), "slot released after ineligible commit");
}

void test_race() {
    auto t0 = SessionController::Clock::now();
    SessionController ctrl;
    auto a = ctrl.try_reserve(t0, base_req({1}));
    check(a.admitted, "first wins reservation");
    auto b_same = ctrl.try_reserve(t0, base_req({1}));
    check(!b_same.admitted && b_same.reject_code == session::close_busy, "duplicate pin gets busy");
    auto b_other = ctrl.try_reserve(t0, base_req({2}));
    check(!b_other.admitted && b_other.reject_code == session::close_busy, "other pin gets busy");

    check(!ctrl.rollback_reservation(a.generation + 99), "wrong owner cannot rollback");
    check(!ctrl.commit_ready(t0, a.generation + 99, true, 31), "wrong owner cannot commit");
    check(ctrl.commit_ready(t0, a.generation, true, 31), "winner commits");
    check(!ctrl.terminate(a.generation + 99, session::close_normal), "stale terminate rejected");
    check(ctrl.terminate_if_peer({2}, session::close_revoked) == 0, "unrelated peer untouched");
    check(ctrl.is_owner(a.generation), "winner still owns slot");

    // Reconnect gets a strictly new local generation.
    check(ctrl.terminate(a.generation, session::close_normal), "winner closes");
    check(!ctrl.terminate(a.generation, session::close_normal), "double terminate ignored");
    auto c = ctrl.try_reserve(t0, base_req({2}));
    check(c.admitted && c.generation != a.generation, "fresh generation");
    check(ctrl.commit_ready(t0, c.generation, true, 31), "new owner commits");
    check(!ctrl.terminate(a.generation, session::close_revoked), "old callback cannot kill new owner");
    check(ctrl.is_owner(c.generation), "new owner survives stale callback");
}

void test_liveness() {
    auto t0 = SessionController::Clock::now();
    SessionController ctrl;
    auto ticket = ctrl.try_reserve(t0, base_req());
    check(ctrl.commit_ready(t0, ticket.generation, true, 31), "commit");
    auto gen = ticket.generation;
    check(!ctrl.snapshot().rtt_ms.has_value(), "RTT unavailable initially");

    // Before/at 2s
    auto tick = ctrl.tick(t0 + 1999ms, gen);
    check(!tick.send_ping && !tick.state_changed && !tick.expired, "1999ms silent");
    tick = ctrl.tick(t0 + 2000ms, gen);
    check(tick.send_ping && !tick.state_changed && !tick.expired, "2000ms ping");
    auto n1 = tick.ping_nonce;
    ctrl.record_ping_sent(t0 + 2000ms, gen, n1);

    // Before/at 4s
    tick = ctrl.tick(t0 + 3999ms, gen);
    check(!tick.send_ping && !tick.state_changed, "3999ms connected");
    tick = ctrl.tick(t0 + 4000ms, gen);
    check(tick.send_ping && tick.state_changed &&
          ctrl.snapshot().state == SessionState::unresponsive &&
          !ctrl.authorize(gen, session::feature_pointer, 31) &&
          ctrl.authorize_control(gen), "4000ms unresponsive + ping + suspend");
    auto n2 = tick.ping_nonce;
    ctrl.record_ping_sent(t0 + 4000ms, gen, n2);

    // Before/at 6s
    tick = ctrl.tick(t0 + 5999ms, gen);
    check(!tick.send_ping && !tick.expired, "5999ms no extra ping");
    tick = ctrl.tick(t0 + 6000ms, gen);
    check(tick.send_ping && !tick.expired && tick.ping_nonce != n2, "6000ms ping");
    auto n3 = tick.ping_nonce;
    ctrl.record_ping_sent(t0 + 6000ms, gen, n3);

    // Mismatched Pong at 7999ms recovers same session, does NOT update RTT.
    bool recovered = false;
    check(!ctrl.record_pong(t0 + 7999ms, gen, 999999, recovered) && recovered, "mismatch recovers without RTT");
    check(ctrl.snapshot().state == SessionState::connected &&
          !ctrl.snapshot().rtt_ms.has_value() && ctrl.is_owner(gen), "same generation recovered");

    // Matched Pong sets RTT; duplicate reply does not overwrite it.
    auto t1 = t0 + 8000ms;
    tick = ctrl.tick(t1 + 2000ms, gen);
    check(tick.send_ping, "fresh ping after recovery");
    ctrl.record_ping_sent(t1 + 2000ms, gen, tick.ping_nonce);
    check(ctrl.record_pong(t1 + 2042ms, gen, tick.ping_nonce, recovered) && !recovered, "matched pong");
    check(ctrl.snapshot().rtt_ms == 42u, "RTT 42ms");
    check(!ctrl.record_pong(t1 + 2999ms, gen, tick.ping_nonce, recovered), "duplicate pong ignored");
    check(ctrl.snapshot().rtt_ms == 42u, "RTT unchanged after duplicate");

    // Bounded outstanding ping window evicts oldest.
    for (std::uint64_t i = 0; i < session::max_outstanding_pings + 2; ++i) {
        ctrl.record_ping_sent(t1 + 3000ms, gen, 100 + i);
    }
    check(!ctrl.record_pong(t1 + 3010ms, gen, 100, recovered), "evicted nonce ignored");
    check(ctrl.record_pong(t1 + 3015ms, gen, 100 + session::max_outstanding_pings + 1, recovered), "newest matched");
    check(ctrl.snapshot().rtt_ms == 15u, "RTT 15ms");

    // Delayed wakeup jumping straight to 6500ms -> Unresponsive + Ping.
    auto t2 = t1 + 3015ms;
    tick = ctrl.tick(t2 + 6500ms, gen);
    check(tick.state_changed && tick.send_ping && !tick.expired &&
          ctrl.snapshot().state == SessionState::unresponsive, "delayed wakeup at 6.5s");

    // Exact 8s deadline wins termination.
    ctrl.record_ping_sent(t2 + 6500ms, gen, tick.ping_nonce);
    check(!ctrl.record_inbound(t2 + 8000ms, gen) &&
          !ctrl.record_pong(t2 + 8000ms, gen, tick.ping_nonce, recovered) && !recovered &&
          ctrl.snapshot().input_suspended(), "late traffic cannot renew or recover the session");
    tick = ctrl.tick(t2 + 8000ms, gen);
    check(tick.expired && tick.expired_generation == gen &&
          tick.close_code == session::close_timeout && !ctrl.slot_occupied() &&
          !ctrl.snapshot().rtt_ms.has_value(), "8s deadline terminates and clears RTT");
}

void test_datagram_abuse() {
    auto t0 = SessionController::Clock::now();
    SessionController ctrl;
    auto ticket = ctrl.try_reserve(t0, base_req());
    check(ctrl.commit_ready(t0, ticket.generation, true, 31), "commit");
    auto gen = ticket.generation;
    for (std::size_t i = 0; i < session::max_malformed_datagrams - 1; ++i) {
        check(!ctrl.record_malformed_datagram(gen), "below threshold");
    }
    // Malformed datagrams must NOT have refreshed silence timer.
    auto tick = ctrl.tick(t0 + 2000ms, gen);
    check(tick.send_ping, "malformed datagrams did not refresh silence");
    check(ctrl.record_malformed_datagram(gen), "threshold reached");
}
} // namespace

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    const std::string_view name(argv[1]);
    try {
        if (name == "matrix") test_matrix();
        else if (name == "race") test_race();
        else if (name == "liveness") test_liveness();
        else if (name == "abuse") test_datagram_abuse();
        else return 2;
    } catch (const std::exception& error) {
        std::cerr << "Failed session check: " << error.what() << '\n';
        return 1;
    }
    return 0;
}

#pragma once
#include "listener_internal.hpp"
#include <iphlpapi.h>
#include <objbase.h>
#include <atomic>
#include <filesystem>

namespace net = touchdroid::windows::network;
using probe::require;
using namespace std::chrono_literals;

struct TestIdentity {
    std::filesystem::path path;
    std::wstring alias;
    std::shared_ptr<touchdroid::windows::Profile> profile;

    TestIdentity() {
        GUID id{};
        wchar_t value[40]{};
        require(CoCreateGuid(&id) == S_OK && StringFromGUID2(id, value, 40), "unique test ID");
        alias = L"TouchDroid.ListenerTest." + std::wstring(value);
        path = std::filesystem::temp_directory_path() / alias;
        require(std::filesystem::create_directory(path), "test directory");
        profile = std::make_shared<touchdroid::windows::Profile>(path, alias);
    }
    ~TestIdentity() {
        profile.reset();
        NCRYPT_PROV_HANDLE provider{};
        NCRYPT_KEY_HANDLE key{};
        if (!NCryptOpenStorageProvider(&provider, MS_KEY_STORAGE_PROVIDER, 0)) {
            if (!NCryptOpenKey(provider, &key, alias.c_str(), 0, NCRYPT_SILENT_FLAG))
                if (NCryptDeleteKey(key, NCRYPT_SILENT_FLAG)) NCryptFreeObject(key);
            NCryptFreeObject(provider);
        }
        std::error_code ec;
        for (auto file : {"identity.tdp", "identity.lock"}) std::filesystem::remove(path / file, ec);
        std::filesystem::remove(path, ec);
    }
};

net::Address loopback(bool ipv6) {
    net::Address address;
    address.value.ss_family = ipv6 ? AF_INET6 : AF_INET;
    if (ipv6) reinterpret_cast<sockaddr_in6&>(address.value).sin6_addr = in6addr_loopback;
    else reinterpret_cast<sockaddr_in&>(address.value).sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    DWORD index{};
    require(GetBestInterfaceEx(address.ptr(), &index) == NO_ERROR, "loopback interface");
    address.index = index;
    address.prefix = ipv6 ? 128 : 8;
    return address;
}


namespace touchdroid::windows::network {
struct TestPlatform final : Platform {
    std::atomic<bool> available{false}, announced{false}, allow_multicast{true};
    std::atomic<unsigned> publications{0};
    std::atomic<bool> pair{false}, busy{false};
    struct MockRegistration final : Announcement {
        TestPlatform& owner;
        explicit MockRegistration(TestPlatform& platform) : owner(platform) {
            owner.announced = owner.allow_multicast.load();
        }
        ~MockRegistration() override { owner.announced = false; }
        Publication status() const override {
            return owner.announced ? Publication::published : Publication::failed;
        }
    };
    std::vector<Adapter> adapters() override {
        Adapter a;
        a.name = L"Synthetic LAN";
        a.alias = L"Test";
        a.private_only = available.load();
        a.up = true;
        a.v4 = loopback(false);
        a.v6 = loopback(true);
        return {a};
    }
    Firewall firewall(Adapter const&, unsigned) override { return Firewall::unknown; }
    std::unique_ptr<Announcement> publish(Adapter const& adapter, Records const& data) override {
        require(adapter.private_only && data.port == 5480, "publish only private bound port");
        ++publications;
        pair = data.pair == L"1";
        busy = data.state == L"busy";
        return std::make_unique<MockRegistration>(*this);
    }
};

struct ListenerTest {
    static void run() {
        TestIdentity desktop;
        auto platform = std::make_shared<TestPlatform>();
        auto conflict = std::make_unique<Socket>(loopback(false), default_port);
        require(!conflict->error, "reserve exclusive test port");
        {
            Listener listener(desktop.profile, [] {}, platform);
            auto wait = [&](auto condition) {
                auto deadline = std::chrono::steady_clock::now() + 4s;
                while (!condition(listener.snapshot()) && std::chrono::steady_clock::now() < deadline)
                    std::this_thread::sleep_for(10ms);
                return condition(listener.snapshot());
            };
            require(wait([](auto s) { return s.state == LinkState::no_private_network && !s.port; }),
                    "ignore public LAN");
            platform->available = true;
            listener.refresh();
            require(wait([](auto s) { return s.state == LinkState::port_in_use && !s.port; }) &&
                    !platform->publications, "no announcement after bind failure");
            conflict.reset();
            listener.refresh();
            auto online = [](auto s) { return s.state == LinkState::listening &&
                s.port == default_port && s.ipv4 == L"127.0.0.1" && s.ipv6 == L"::1" &&
                s.discovery == Publication::published; };
            require(wait(online) && platform->announced && !platform->pair, "announce after binding");
            auto id = listener.snapshot().generation;
            listener.advertise(id, 1, true);
            require(wait([&](auto s) { return online(s) && platform->busy && platform->pair; }),
                "pair and busy state change");
            listener.advertise(id, 300, true);
            require(wait([&](auto s) { return online(s) && platform->busy && !platform->pair; }),
                "pair flag expires independently of dispatcher and cannot be extended");
            platform->available = false;
            listener.refresh();
            require(wait([](auto s) { return s.state == LinkState::no_private_network &&
                s.address().empty() && s.discovery == Publication::off; }) && !platform->announced,
                "withdraw on private to public transition");
            platform->available = true;
            listener.refresh();
            require(wait(online) && listener.snapshot().generation != id && !platform->pair && !platform->busy,
                "resume starts a fresh generation");
            listener.advertise(id, 300, true);
            auto fresh = listener.snapshot().generation;
            listener.advertise(fresh, 0, true);
            require(wait([&](auto s) { return online(s) && platform->busy && !platform->pair; }),
                "only the current generation may change discovery");
            platform->allow_multicast = false;
            listener.refresh();
            require(wait([](auto s) { return s.discovery == Publication::failed &&
                s.state == LinkState::listening && s.port == default_port; }),
                "direct listener survives discovery failure");
            auto failed = listener.snapshot();
            listener.advertise(failed.generation, 30, false);
            require(wait([&](auto s) { return platform->pair && s.discovery == Publication::failed; }),
                "pairing window open locally despite discovery failure");
            for (bool ipv6 : {false, true}) {
                probe::Identity phone;
                auto context = probe::context(false, &phone);
                probe::Socket destination;
                destination.address = loopback(ipv6).value;
                destination.length = ipv6 ? sizeof(sockaddr_in6) : sizeof(sockaddr_in);
                auto port = htons(static_cast<u_short>(failed.port));
                if (ipv6) reinterpret_cast<sockaddr_in6&>(destination.address).sin6_port = port;
                else reinterpret_cast<sockaddr_in&>(destination.address).sin_port = port;
                probe::Endpoint client(context.get(), phone, desktop.profile->device_id(), ipv6);
                auto original = probe::random_id();
                client.start(destination, original, probe::random_id(), original, probe::pairing, 0);
                auto deadline = std::chrono::steady_clock::now() + 2s;
                while (std::chrono::steady_clock::now() < deadline && !client.confirmed) {
                    client.send_packet();
                    try { client.receive(); }
                    catch (std::runtime_error const&) { if (!client.confirmed) throw; }
                    std::this_thread::sleep_for(1ms);
                }
                require(client.confirmed && !client.received, "direct handshake only during discovery failure");
                client.check_handshake(probe::pairing);
            }
            platform->allow_multicast = true;
            listener.refresh();
            require(wait(online), "discovery recovered");
        }
        require(!platform->announced && Socket(loopback(false), default_port).port() == default_port &&
            Socket(loopback(true), default_port).port() == default_port, "shutdown withdrew and released both ports");
        require(desktop.profile->peers().empty(), "DNS-SD never changes trust");
    }
};
} // namespace touchdroid::windows::network

void network_test(std::string_view test) {
    using namespace touchdroid::windows;
    if (test == "net-lifecycle") { net::ListenerTest::run(); return; }
    if (test == "net-policy") {
        net::Adapter public_lan;
        public_lan.up = true;
        public_lan.v4 = loopback(false);
        auto lan = public_lan;
        lan.alias = L"Private test";
        lan.private_only = true;
        lan.metric = 100;
        require(net::select_private({public_lan, lan}) == lan, "mixed adapters");
        lan.up = false;
        require(!net::select_private({lan, public_lan}).up, "no private adapter");
        auto a = loopback(true);
        a.index = 5;
        a.prefix = 64;
        auto& ip = reinterpret_cast<sockaddr_in6&>(a.value);
        InetPtonW(AF_INET6, L"fe80::1", &ip.sin6_addr);
        ip.sin6_scope_id = 5;
        auto remote = ip;
        InetPtonW(AF_INET6, L"fe80::2", &remote.sin6_addr);
        sockaddr_storage src{};
        std::memcpy(&src, &remote, sizeof(remote));
        require(a.text() == L"fe80::1%5" && a.local(src), "IPv6 link scope");
        reinterpret_cast<sockaddr_in6&>(src).sin6_scope_id = 6;
        require(!a.local(src), "reject other scope");
        auto v4 = loopback(false);
        v4.prefix = 24;
        InetPtonW(AF_INET, L"192.0.2.4", &reinterpret_cast<sockaddr_in&>(v4.value).sin_addr);
        auto other = v4.value;
        InetPtonW(AF_INET, L"198.51.100.1", &reinterpret_cast<sockaddr_in&>(other).sin_addr);
        require(!v4.local(other), "reject off-link source");
        Link link;
        link.ipv4 = v4.text();
        link.ipv6 = a.text();
        require(link.address() == L"192.0.2.4" && link.address(true) == L"fe80::1%5", "selected address");
        auto ready = net::records(L"Studio", 5480, false, false);
        auto busy = net::records(L"Studio", 5480, true, true);
        require(ready.instance == L"Studio._touchdroid._udp.local." && ready.target == L"Studio.local." &&
            ready.pair == L"0" && ready.state == L"ready" && ready.port == 5480 &&
            busy.pair == L"1" && busy.state == L"busy", "DNS-SD records");
        net::Registration refused(public_lan, ready);
        require(refused.status() == Publication::failed, "never publish public interface");
        require(net::Policy{}.result() == Firewall::unknown &&
            net::Policy{true,true}.result() == Firewall::blocked &&
            net::Policy{true,false,true}.result() == Firewall::verified &&
            net::Policy{true,false,true,true}.result() == Firewall::unknown, "firewall certainty");
        return;
    }
    if (test == "net-monitor") {
        require(SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED)), "COM");
        auto selected = net::select_private(net::enumerate());
        require(!selected.up || (selected.private_only && (selected.v4.index || selected.v6.index)),
            "inventory excludes public interfaces");
        std::puts(selected.up ? "Private adapter available" : "No eligible private adapter");
        CoUninitialize();
        return;
    }

    bool ipv6 = test == "net-ipv6";
    auto local = loopback(ipv6);
    if (test == "net-bind") {
        unsigned port{};
        {
            net::Socket first(local, 0);
            require(first.port() != 0, "bind");
            port = first.port();
            net::Socket conflict(local, port);
            require(conflict.error == WSAEADDRINUSE || conflict.error == WSAEACCES, "exclusive UDP bind");
        }
        net::Socket rebound(local, port);
        require(rebound.port() == port, "release UDP port");
        return;
    }

    TestIdentity desktop;
    probe::Identity phone;
    auto pair = test == "net-pairing" || test == "net-closed";
    if (!pair && test != "net-unknown")
        require(desktop.profile->save(phone.pin, {"Synthetic phone",31}), "seed pin");
    // No discovery registration. Direct IPv4 and IPv6 QUIC must work alone.
    net::Socket sock(local, 0);
    require(sock.port() != 0, "bind direct endpoint");
    net::Quic service(*desktop.profile, test == "net-pairing");
    auto context = probe::context(false, &phone);
    probe::Endpoint client(context.get(), phone, desktop.profile->device_id(), ipv6);
    probe::Socket destination;
    destination.address = sock.local.value;
    destination.length = sock.local.length();
    auto original = probe::random_id();
    auto protocol = pair ? probe::pairing : probe::control;
    client.start(destination, original, probe::random_id(), original, protocol, 0);
    const auto deadline = std::chrono::steady_clock::now() + 1500ms;
    while (std::chrono::steady_clock::now() < deadline && !client.confirmed) {
        client.send_packet();
        service.pump(sock);
        try { client.receive(); }
        catch (probe::Endpoint::Rejection const&) { break; }
        catch (std::runtime_error const&) {
            if (!client.confirmed) throw;
        }
        std::this_thread::sleep_for(1ms);
    }
    if (test == "net-unknown" || test == "net-closed") {
        require(!client.confirmed && !service.active(), "untrusted or closed refused");
    } else {
        require(client.confirmed, "QUIC handshake not confirmed");
        client.check_handshake(protocol);
        require(client.received == 0, "no application data");
        service.pump(sock);
        require(!service.active(), "closed before admission");
    }
    require(desktop.profile->peers().size() == (pair || test == "net-unknown" ? 0u : 1u), "no enrollment");
}

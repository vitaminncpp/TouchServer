#pragma once

#include <winsock2.h>
#include <ws2tcpip.h>
#include <mswsock.h>
#include <touchdroid/network.hpp>
#include <touchdroid/pairing.hpp>
#include <array>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace touchdroid::windows::network {
constexpr unsigned default_port = 5480;

struct Address {
    sockaddr_storage value{};
    unsigned prefix{};
    unsigned index{};
    int family() const { return value.ss_family; }
    int length() const { return family() == AF_INET ? sizeof(sockaddr_in) : sizeof(sockaddr_in6); }
    sockaddr* ptr() { return reinterpret_cast<sockaddr*>(&value); }
    std::wstring text() const;
    bool local(sockaddr_storage const& remote) const;
};

struct Adapter {
    std::wstring name, alias;
    GUID network{};
    bool private_only{}, up{};
    unsigned metric{};
    Address v4, v6;
    bool operator==(Adapter const& other) const;
};

std::vector<Adapter> enumerate();
Adapter select_private(std::vector<Adapter> adapters);
Firewall inspect_firewall(Adapter const& adapter, unsigned port);
struct Policy {
    bool enabled{}, block_all{}, exact_private_allow{}, possible_block{}, uncertain{};
    Firewall result() const noexcept;
};

struct Records {
    std::wstring instance, target, pair, state;
    unsigned port{};
};
Records records(std::wstring name, unsigned port, bool pairing, bool busy);

struct Announcement {
    virtual ~Announcement() = default;
    virtual Publication status() const = 0;
};
class Registration final : public Announcement {
    struct Operation;
    std::shared_ptr<Operation> op_;
public:
    Registration(Adapter const& adapter, Records const& records);
    ~Registration();
    Publication status() const override;
};

// Tests substitute adapter snapshots and the multicast provider. The UDP
// sockets, QUIC engine and lifetime transitions still run on the real worker.
struct Platform {
    virtual ~Platform() = default;
    virtual std::vector<Adapter> adapters() { return enumerate(); }
    virtual Firewall firewall(Adapter const& adapter, unsigned port) {
        return inspect_firewall(adapter, port);
    }
    virtual std::unique_ptr<Announcement> publish(Adapter const& adapter, Records const& data) {
        return std::make_unique<Registration>(adapter, data);
    }
};

class Socket {
    SOCKET fd_{INVALID_SOCKET};
    LPFN_WSARECVMSG receive_{};
public:
    Address local;
    int error{};
    Socket(Address address, unsigned port);
    ~Socket();
    Socket(Socket const&) = delete;
    Socket& operator=(Socket const&) = delete;
    int read(sockaddr_storage& source, unsigned char* data, int capacity);
    void send(sockaddr_storage const& destination, unsigned char const* data, int length);
    unsigned port() const;
};

class Quic {
    struct Engine;
    std::unique_ptr<Engine> engine_;
public:
    // Legacy constructor for isolated transport tests (closes before admission).
    explicit Quic(Profile& profile, bool pairing);
    // Enrollment-aware constructor driven by the listener worker.
    // No input or clipboard adapter is accessible from this class.
    Quic(Profile& profile, pairing::Window& window, std::string desktop_name,
         std::function<void()> pairing_changed);
    ~Quic();
    void pump(Socket& socket);
    size_t active() const;
    void set_pairing_open(bool open);
    void close_attempt(std::uint64_t attempt_id, std::uint64_t code);
    void close_all_pairing(std::uint64_t code);
    bool send_paired(std::uint64_t attempt_id, std::string const& desktop_name);
};
} // namespace touchdroid::windows::network

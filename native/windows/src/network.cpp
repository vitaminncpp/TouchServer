#include "listener_internal.hpp"
#include <iphlpapi.h>
#include <netlistmgr.h>
#include <netfw.h>
#include <wrl/client.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <map>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <utility>
#include <cstring>

namespace touchdroid::windows::network {
using Microsoft::WRL::ComPtr;
namespace {
void check(bool ok) { if (!ok) throw std::runtime_error("Network inspection unavailable"); }
struct Text {
    BSTR raw{};
    ~Text() { SysFreeString(raw); }
    wchar_t const* value() const { return raw ? raw : L""; }
    bool is(wchar_t const* target) const { return !_wcsicmp(value(), target); }
};
struct Variant {
    VARIANT value{};
    ~Variant() { VariantClear(&value); }
};

auto bytes(sockaddr_storage const& value) {
    if (value.ss_family == AF_INET)
        return reinterpret_cast<BYTE const*>(&reinterpret_cast<sockaddr_in const&>(value).sin_addr);
    return reinterpret_cast<BYTE const*>(&reinterpret_cast<sockaddr_in6 const&>(value).sin6_addr);
}
bool usable(sockaddr_storage const& value) {
    if (value.ss_family == AF_INET) {
        auto p = bytes(value);
        return p[0] && p[0] != 127 && p[0] < 224;
    }
    if (value.ss_family != AF_INET6) return false;
    auto& addr = reinterpret_cast<sockaddr_in6 const&>(value).sin6_addr;
    return !IN6_IS_ADDR_UNSPECIFIED(&addr) && !IN6_IS_ADDR_MULTICAST(&addr) &&
        !IN6_IS_ADDR_LOOPBACK(&addr) && !IN6_IS_ADDR_V4MAPPED(&addr);
}
bool linklocal(sockaddr_storage const& value) {
    if (value.ss_family == AF_INET) return bytes(value)[0] == 169 && bytes(value)[1] == 254;
    return IN6_IS_ADDR_LINKLOCAL(&reinterpret_cast<sockaddr_in6 const&>(value).sin6_addr);
}
} // namespace

std::wstring Address::text() const {
    if (!family()) return {};
    wchar_t buffer[INET6_ADDRSTRLEN]{};
    if (!InetNtopW(family(), bytes(value), buffer, ARRAYSIZE(buffer))) return {};
    std::wstring result(buffer);
    if (family() == AF_INET6 && linklocal(value)) result += L"%" + std::to_wstring(index);
    return result;
}

bool Address::local(sockaddr_storage const& remote) const {
    if (remote.ss_family != family() || !prefix || prefix > (family() == AF_INET ? 32u : 128u))
        return false;
    if (!usable(remote)) {
        // Loopback is used exclusively by the isolated transport tests.
        if (family() == AF_INET) return bytes(value)[0] == 127 && bytes(remote)[0] == 127;
        return IN6_IS_ADDR_LOOPBACK(&reinterpret_cast<sockaddr_in6 const&>(value).sin6_addr) &&
            IN6_IS_ADDR_LOOPBACK(&reinterpret_cast<sockaddr_in6 const&>(remote).sin6_addr);
    }
    if (family() == AF_INET6 && linklocal(remote) &&
        reinterpret_cast<sockaddr_in6 const&>(remote).sin6_scope_id != index) return false;
    auto a = bytes(value), b = bytes(remote);
    for (unsigned i = 0; i < prefix; i += 8) {
        unsigned bits = (std::min)(8u, prefix - i);
        if ((a[i / 8] ^ b[i / 8]) >> (8 - bits)) return false;
    }
    return true;
}

bool Adapter::operator==(Adapter const& other) const {
    auto same = [](Address const& x, Address const& y) {
        return x.index == y.index && x.prefix == y.prefix && x.text() == y.text();
    };
    return name == other.name && alias == other.alias && IsEqualGUID(network, other.network) &&
        private_only == other.private_only && up == other.up && same(v4, other.v4) && same(v6, other.v6);
}

std::vector<Adapter> enumerate() {
    ComPtr<INetworkListManager> manager;
    check(SUCCEEDED(CoCreateInstance(CLSID_NetworkListManager, nullptr, CLSCTX_ALL,
                                      IID_PPV_ARGS(&manager))));
    ComPtr<IEnumNetworkConnections> connections;
    check(SUCCEEDED(manager->GetNetworkConnections(&connections)));
    std::map<ULONG64, Adapter> known;
    for (;;) {
        ComPtr<INetworkConnection> connection;
        ULONG count{};
        check(SUCCEEDED(connections->Next(1, &connection, &count)));
        if (!count) break;
        GUID guid{};
        NET_LUID luid{};
        VARIANT_BOOL connected{};
        if (FAILED(connection->get_IsConnected(&connected)) || !connected ||
            FAILED(connection->GetAdapterId(&guid)) || ConvertInterfaceGuidToLuid(&guid, &luid)) continue;
        auto [it, first] = known.try_emplace(luid.Value);
        auto& a = it->second;
        if (!first) { a.private_only = false; continue; } // ambiguous network ownership
        ComPtr<INetwork> network;
        NLM_NETWORK_CATEGORY category{};
        Text name;
        if (SUCCEEDED(connection->GetNetwork(&network)) && SUCCEEDED(network->GetCategory(&category)) &&
            category == NLM_NETWORK_CATEGORY_PRIVATE && SUCCEEDED(network->GetName(&name.raw)) &&
            SUCCEEDED(network->GetNetworkId(&a.network))) {
            a.name = name.value();
            a.private_only = true;
        }
    }

    ULONG size = 16384;
    std::vector<BYTE> buffer;
    ULONG result{};
    for (int attempt = 0; attempt < 3; ++attempt) {
        buffer.resize(size);
        result = GetAdaptersAddresses(AF_UNSPEC, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST |
            GAA_FLAG_SKIP_DNS_SERVER, nullptr, reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buffer.data()), &size);
        if (result != ERROR_BUFFER_OVERFLOW) break;
    }
    if (result == ERROR_NO_DATA) return {};
    check(result == NO_ERROR);
    std::vector<Adapter> found;
    for (auto p = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buffer.data()); p; p = p->Next) {
        auto it = known.find(p->Luid.Value);
        if (it == known.end() || !it->second.private_only || p->OperStatus != IfOperStatusUp ||
            (p->IfType != IF_TYPE_ETHERNET_CSMACD && p->IfType != IF_TYPE_IEEE80211)) continue;
        Adapter a = it->second;
        a.up = true;
        a.alias = p->FriendlyName ? p->FriendlyName : L"";
        for (auto u = p->FirstUnicastAddress; u; u = u->Next) {
            if (u->DadState != IpDadStatePreferred || !u->OnLinkPrefixLength ||
                !u->Address.lpSockaddr || (u->Flags & IP_ADAPTER_ADDRESS_TRANSIENT)) continue;
            Address addr;
            auto family = u->Address.lpSockaddr->sa_family;
            if (family != AF_INET && family != AF_INET6) continue;
            bool v4 = family == AF_INET;
            addr.index = v4 ? p->IfIndex : p->Ipv6IfIndex;
            addr.prefix = u->OnLinkPrefixLength;
            if (!addr.index || addr.prefix > (v4 ? 32u : 128u)) continue;
            std::memcpy(&addr.value, u->Address.lpSockaddr, v4 ? sizeof(sockaddr_in) : sizeof(sockaddr_in6));
            if (!usable(addr.value)) continue;
            if (!v4 && linklocal(addr.value))
                reinterpret_cast<sockaddr_in6&>(addr.value).sin6_scope_id = addr.index;
            auto& slot = v4 ? a.v4 : a.v6;
            if (!slot.index || (linklocal(slot.value) && !linklocal(addr.value))) slot = addr;
        }
        a.metric = a.v4.index ? p->Ipv4Metric : p->Ipv6Metric;
        found.push_back(std::move(a));
    }
    return found;
}

Adapter select_private(std::vector<Adapter> adapters) {
    Adapter selected;
    for (auto& a : adapters) {
        if (!a.private_only || !a.up || (!a.v4.index && !a.v6.index)) continue;
        if (!selected.up || a.metric < selected.metric ||
            (a.metric == selected.metric && a.alias < selected.alias)) selected = std::move(a);
    }
    return selected;
}

Firewall Policy::result() const noexcept {
    if (!enabled) return Firewall::unknown;
    if (block_all) return Firewall::blocked;
    return exact_private_allow && !uncertain && !possible_block ? Firewall::verified : Firewall::unknown;
}

static bool unrestricted_identity(ComPtr<INetFwRule> const& rule) {
    ComPtr<INetFwRule3> scope;
    Text package, owner, users, remoteUsers, machines;
    long flags{};
    return SUCCEEDED(rule.As(&scope)) &&
        SUCCEEDED(scope->get_LocalAppPackageId(&package.raw)) && package.is(L"") &&
        SUCCEEDED(scope->get_LocalUserOwner(&owner.raw)) && owner.is(L"") &&
        SUCCEEDED(scope->get_LocalUserAuthorizedList(&users.raw)) && users.is(L"") &&
        SUCCEEDED(scope->get_RemoteUserAuthorizedList(&remoteUsers.raw)) && remoteUsers.is(L"") &&
        SUCCEEDED(scope->get_RemoteMachineAuthorizedList(&machines.raw)) && machines.is(L"") &&
        SUCCEEDED(scope->get_SecureFlags(&flags)) && !flags;
}

Firewall inspect_firewall(Adapter const& adapter, unsigned port) {
    if (!adapter.private_only || !adapter.up || !port) return Firewall::unknown;
    ComPtr<INetFwPolicy2> policy;
    VARIANT_BOOL enabled{}, blocked{};
    long profiles{};
    Variant excluded;
    if (FAILED(CoCreateInstance(__uuidof(NetFwPolicy2), nullptr, CLSCTX_INPROC_SERVER,
        IID_PPV_ARGS(&policy))) || FAILED(policy->get_CurrentProfileTypes(&profiles)) ||
        !(profiles & NET_FW_PROFILE2_PRIVATE) ||
        FAILED(policy->get_FirewallEnabled(NET_FW_PROFILE2_PRIVATE, &enabled)) || !enabled ||
        FAILED(policy->get_BlockAllInboundTraffic(NET_FW_PROFILE2_PRIVATE, &blocked)) ||
        FAILED(policy->get_ExcludedInterfaces(NET_FW_PROFILE2_PRIVATE, &excluded.value)) ||
        excluded.value.vt != VT_EMPTY) return Firewall::unknown;
    Policy view{true, blocked != VARIANT_FALSE};
    if (view.block_all) return view.result();
    // Verify only an unambiguous, enabled private UDP rule for this executable
    // and LocalSubnet. Never infer an allow from firewall defaults or its name.
    wchar_t path[32768]{};
    ComPtr<INetFwRules> rules;
    ComPtr<IUnknown> iterator;
    ComPtr<IEnumVARIANT> enumerator;
    if (!GetModuleFileNameW(nullptr, path, ARRAYSIZE(path)) ||
        FAILED(policy->get_Rules(&rules)) || FAILED(rules->get__NewEnum(&iterator)) ||
        FAILED(iterator.As(&enumerator))) return Firewall::unknown;
    for (;;) {
        Variant item;
        ULONG count{};
        if (FAILED(enumerator->Next(1, &item.value, &count))) return Firewall::unknown;
        if (!count) break;
        ComPtr<INetFwRule> rule;
        NET_FW_RULE_DIRECTION direction{};
        NET_FW_ACTION action{};
        long protocol{};
        if (item.value.vt != VT_DISPATCH || FAILED(item.value.pdispVal->QueryInterface(IID_PPV_ARGS(&rule))) ||
            FAILED(rule->get_Enabled(&enabled))) return Firewall::unknown;
        if (!enabled) continue;
        if (FAILED(rule->get_Direction(&direction)) || FAILED(rule->get_Protocol(&protocol)) ||
            FAILED(rule->get_Profiles(&profiles)) || FAILED(rule->get_Action(&action))) return Firewall::unknown;
        if (direction != NET_FW_RULE_DIR_IN || !(profiles & NET_FW_PROFILE2_PRIVATE) ||
            (protocol != IPPROTO_UDP && protocol != NET_FW_IP_PROTOCOL_ANY)) continue;
        Text app, ports, local, remote, types, service, remotePorts;
        Variant interfaces;
        if (FAILED(rule->get_ApplicationName(&app.raw))) return Firewall::unknown;
        if (action == NET_FW_ACTION_BLOCK) {
            view.possible_block = true;
            if ((app.is(L"") || app.is(path)) && unrestricted_identity(rule) &&
                SUCCEEDED(rule->get_LocalAddresses(&local.raw)) && local.is(L"*") &&
                SUCCEEDED(rule->get_RemoteAddresses(&remote.raw)) && remote.is(L"*") &&
                SUCCEEDED(rule->get_InterfaceTypes(&types.raw)) && types.is(L"All") &&
                SUCCEEDED(rule->get_Interfaces(&interfaces.value)) && interfaces.value.vt == VT_EMPTY &&
                SUCCEEDED(rule->get_ServiceName(&service.raw)) && service.is(L"") &&
                protocol == IPPROTO_UDP && SUCCEEDED(rule->get_LocalPorts(&ports.raw)) &&
                ports.is(std::to_wstring(port).c_str()) && SUCCEEDED(rule->get_RemotePorts(&remotePorts.raw)) &&
                remotePorts.is(L"*")) view.block_all = true;
            continue;
        }
        if (protocol == IPPROTO_UDP && profiles == NET_FW_PROFILE2_PRIVATE && app.is(path) &&
            unrestricted_identity(rule) &&
            SUCCEEDED(rule->get_LocalPorts(&ports.raw)) && ports.is(std::to_wstring(port).c_str()) &&
            SUCCEEDED(rule->get_RemotePorts(&remotePorts.raw)) && remotePorts.is(L"*") &&
            SUCCEEDED(rule->get_LocalAddresses(&local.raw)) && local.is(L"*") &&
            SUCCEEDED(rule->get_RemoteAddresses(&remote.raw)) && remote.is(L"LocalSubnet") &&
            SUCCEEDED(rule->get_ServiceName(&service.raw)) && service.is(L"") &&
            SUCCEEDED(rule->get_InterfaceTypes(&types.raw)) && types.is(L"All") &&
            SUCCEEDED(rule->get_Interfaces(&interfaces.value)) && interfaces.value.vt == VT_EMPTY)
            view.exact_private_allow = true;
    }
    return view.result();
}

Socket::Socket(Address address, unsigned port) : local(address) {
    const int af = local.family();
    if (!local.index || (af != AF_INET && af != AF_INET6) || port > 65535) {
        error = WSAEINVAL;
        return;
    }
    fd_ = socket(af, SOCK_DGRAM, IPPROTO_UDP);
    DWORD one = 1, returned{};
    u_long nonblocking = 1;
    auto set = [&](int level, int option, DWORD value) {
        return setsockopt(fd_, level, option, reinterpret_cast<char*>(&value), sizeof(value)) == 0;
    };
    if (af == AF_INET) reinterpret_cast<sockaddr_in&>(local.value).sin_port = htons(static_cast<u_short>(port));
    else reinterpret_cast<sockaddr_in6&>(local.value).sin6_port = htons(static_cast<u_short>(port));
    GUID id = WSAID_WSARECVMSG;
    int length = local.length();
    if (fd_ == INVALID_SOCKET || !set(SOL_SOCKET, SO_EXCLUSIVEADDRUSE, one) ||
        (af == AF_INET6 && (!set(IPPROTO_IPV6, IPV6_V6ONLY, one) ||
            !set(IPPROTO_IPV6, IPV6_PKTINFO, one) || !set(IPPROTO_IPV6, IPV6_UNICAST_IF, local.index))) ||
        (af == AF_INET && (!set(IPPROTO_IP, IP_PKTINFO, one) ||
            !set(IPPROTO_IP, IP_UNICAST_IF, htonl(local.index)))) ||
        WSAIoctl(fd_, SIO_GET_EXTENSION_FUNCTION_POINTER, &id, sizeof(id), &receive_,
                 sizeof(receive_), &returned, nullptr, nullptr) ||
        ioctlsocket(fd_, FIONBIO, &nonblocking) || bind(fd_, local.ptr(), length) ||
        getsockname(fd_, local.ptr(), &length)) error = WSAGetLastError();
}

Socket::~Socket() { if (fd_ != INVALID_SOCKET) closesocket(fd_); }

unsigned Socket::port() const {
    if (error) return 0;
    return ntohs(local.family() == AF_INET ? reinterpret_cast<sockaddr_in const&>(local.value).sin_port :
        reinterpret_cast<sockaddr_in6 const&>(local.value).sin6_port);
}

int Socket::read(sockaddr_storage& source, unsigned char* data, int capacity) {
    WSABUF buf{static_cast<ULONG>(capacity), reinterpret_cast<char*>(data)};
    alignas(WSACMSGHDR) char control[128]{};
    WSAMSG msg{};
    msg.name = reinterpret_cast<sockaddr*>(&source);
    msg.namelen = sizeof(source);
    msg.lpBuffers = &buf;
    msg.dwBufferCount = 1;
    msg.Control = {sizeof(control), control};
    DWORD length{};
    if (receive_(fd_, &msg, &length, nullptr, nullptr)) {
        int e = WSAGetLastError();
        if (e == WSAEWOULDBLOCK) return -1;
        if (e == WSAEMSGSIZE || e == WSAECONNRESET) return 0;
        throw std::runtime_error("UDP receive failed");
    }
    if ((msg.dwFlags & (MSG_CTRUNC | MSG_TRUNC)) || !local.local(source)) return 0;
    // Bound addresses alone do not protect weak-host interfaces. Require the
    // original interface and destination and ignore multicast/broadcast input.
    for (auto h = WSA_CMSG_FIRSTHDR(&msg); h; h = WSA_CMSG_NXTHDR(&msg, h)) {
        if (local.family() == AF_INET && h->cmsg_level == IPPROTO_IP && h->cmsg_type == IP_PKTINFO &&
            h->cmsg_len >= WSA_CMSG_LEN(sizeof(IN_PKTINFO))) {
            auto p = reinterpret_cast<IN_PKTINFO*>(WSA_CMSG_DATA(h));
            if (p->ipi_ifindex == local.index && !std::memcmp(&p->ipi_addr, bytes(local.value), 4))
                return static_cast<int>(length);
        }
        if (local.family() == AF_INET6 && h->cmsg_level == IPPROTO_IPV6 && h->cmsg_type == IPV6_PKTINFO &&
            h->cmsg_len >= WSA_CMSG_LEN(sizeof(IN6_PKTINFO))) {
            auto p = reinterpret_cast<IN6_PKTINFO*>(WSA_CMSG_DATA(h));
            if (p->ipi6_ifindex == local.index && !std::memcmp(&p->ipi6_addr, bytes(local.value), 16))
                return static_cast<int>(length);
        }
    }
    return 0;
}

void Socket::send(sockaddr_storage const& destination, unsigned char const* data, int length) {
    sendto(fd_, reinterpret_cast<char const*>(data), length, 0,
        reinterpret_cast<sockaddr const*>(&destination), local.length());
}
} // namespace touchdroid::windows::network

namespace touchdroid::windows {
using namespace network;
using namespace std::chrono;

namespace {
std::string narrow_utf8(std::wstring_view text) {
    if (text.empty()) return {};
    int needed = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                                     nullptr, 0, nullptr, nullptr);
    if (needed <= 0) return {};
    std::string out(static_cast<std::size_t>(needed), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                        out.data(), needed, nullptr, nullptr);
    return out;
}
} // namespace

struct Listener::Worker {
    struct ApprovalRequest {
        std::uint64_t attempt_id{};
        unsigned grants{};
    };
    std::shared_ptr<Profile> profile;
    std::function<void()> notify;
    std::shared_ptr<Platform> platform;
    std::mutex mutex;
    std::condition_variable wake;
    bool stop{}, recheck{}, busy{};
    bool req_open{}, req_close{};
    std::optional<ApprovalRequest> req_approve;
    std::optional<std::uint64_t> req_deny;
    bool last_open_ok{};
    bool last_approve_ok{};
    std::uint64_t command_seq{}, handled_seq{};
    steady_clock::time_point open_until{};
    Link current;
    PairingView current_pairing;
    std::thread thread;

    Worker(std::shared_ptr<Profile> p, std::function<void()> callback, std::shared_ptr<Platform> environment)
        : profile(std::move(p)), notify(std::move(callback)), platform(std::move(environment)), thread([this] { run(); }) {}
    ~Worker() {
        {
            std::lock_guard lock(mutex);
            stop = true;
        }
        wake.notify_all();
        thread.join();
    }

    void publish(Link const& next, PairingView const& pair_next, bool pair_changed) {
        bool link_changed = false;
        {
            std::lock_guard lock(mutex);
            if (stop || recheck) return;
            link_changed = next.state != current.state || next.generation != current.generation ||
                next.discovery != current.discovery || next.firewall != current.firewall;
            if (!link_changed && !pair_changed) return;
            current = next;
            current_pairing = pair_next;
        }
        notify();
    }

    void run() {
        WSADATA wsa{};
        auto hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        bool sockets = WSAStartup(MAKEWORD(2, 2), &wsa) == 0;
        try {
            check(SUCCEEDED(hr) && sockets && profile);
            monitor();
        } catch (...) {
            Link failed;
            failed.state = LinkState::failed;
            publish(failed, PairingView{}, true);
        }
        if (sockets) WSACleanup();
        if (SUCCEEDED(hr)) CoUninitialize();
    }

    void monitor() {
        wchar_t computer[MAX_COMPUTERNAME_LENGTH + 1]{};
        DWORD length = ARRAYSIZE(computer);
        check(GetComputerNameW(computer, &length) != FALSE);
        std::string desktop_name = narrow_utf8(computer);
        if (desktop_name.size() > 64) desktop_name.resize(64);
        Adapter selected;
        Link status;
        pairing::Window window;
        bool legacy_pairing{}, occupied{};
        bool active_pair_flag{};
        bool pairing_dirty = true;
        int last_pair_sec = -1, last_cool_sec = -1;
        PairingPhase last_phase = PairingPhase::closed;
        std::uint64_t last_attempt = 0;
        unsigned last_failures = 0;
        auto probe = steady_clock::now();
        auto policy = probe, retry = probe;
        std::vector<std::unique_ptr<Socket>> udp;
        std::unique_ptr<Quic> service;
        std::unique_ptr<Announcement> dns;

        auto clear = [&] {
            if (service) service->close_all_pairing(pairing::close_paused);
            window.close();
            dns.reset();
            service.reset();
            udp.clear();
            selected = {};
            auto next = status.generation + 1;
            status = {};
            status.generation = next;
            pairing_dirty = true;
            std::lock_guard lock(mutex);
            open_until = {};
            legacy_pairing = occupied = busy = active_pair_flag = false;
        };

        auto host_for_qr = [&]() -> std::string {
            auto addr = status.ipv4.empty() ? status.ipv6 : status.ipv4;
            return narrow_utf8(addr);
        };

        for (;;) {
            bool forced{}, changed{}, do_open{}, do_close{};
            std::optional<ApprovalRequest> do_approve;
            std::optional<std::uint64_t> do_deny;
            {
                std::unique_lock lock(mutex);
                wake.wait_for(lock, service ? 10ms : 250ms, [&] {
                    return stop || recheck || req_open || req_close || req_approve.has_value() ||
                        req_deny.has_value() || (steady_clock::now() < open_until) != legacy_pairing ||
                        busy != occupied;
                });
                if (stop) {
                    if (service) service->close_all_pairing(pairing::close_paused);
                    window.close();
                    break;
                }
                forced = std::exchange(recheck, false);
                do_open = std::exchange(req_open, false);
                do_close = std::exchange(req_close, false);
                do_approve = std::exchange(req_approve, std::nullopt);
                do_deny = std::exchange(req_deny, std::nullopt);
                bool open = steady_clock::now() < open_until;
                if (open != legacy_pairing || busy != occupied) {
                    legacy_pairing = open;
                    occupied = busy;
                    changed = true;
                }
            }
            auto time = steady_clock::now();
            try {
                if (forced) {
                    clear();
                    publish(status, window.view(time), true);
                }
                if (forced || time >= probe) {
                    probe = time + seconds(2);
                    auto next = select_private(platform->adapters());
                    if (!(next == selected) || !service) {
                        if (service) { clear(); publish(status, window.view(time), true); }
                        status.state = LinkState::no_private_network;
                        if (next.up) {
                            selected = next;
                            status.name = selected.name;
                            for (auto addr : {selected.v4, selected.v6}) {
                                if (!addr.index) continue;
                                auto socket = std::make_unique<Socket>(addr, default_port);
                                if (socket->error) {
                                    auto e = socket->error;
                                    clear();
                                    status.state = e == WSAEADDRINUSE || e == WSAEACCES ?
                                        LinkState::port_in_use : LinkState::failed;
                                    break;
                                }
                                status.port = socket->port();
                                udp.push_back(std::move(socket));
                            }
                            if (!udp.empty()) {
                                service = std::make_unique<Quic>(*profile, window, desktop_name, [&] {
                                    pairing_dirty = true;
                                });
                                status.ipv4 = selected.v4.text();
                                status.ipv6 = selected.v6.text();
                                status.state = LinkState::listening;
                                ++status.generation;
                                policy = retry = time;
                            }
                        }
                    }
                }

                // Process explicit local pairing commands.
                if (do_open) {
                    bool ok = false;
                    if (service && profile->ready()) {
                        auto unix_now = duration_cast<seconds>(system_clock::now().time_since_epoch()).count();
                        ok = window.open(time, unix_now, host_for_qr(), status.port, profile->device_id());
                        if (ok) { pairing_dirty = true; changed = true; }
                    }
                    std::lock_guard lock(mutex);
                    last_open_ok = ok;
                    handled_seq = command_seq;
                    wake.notify_all();
                }
                if (do_close) {
                    if (service) service->close_all_pairing(pairing::close_auth_failed);
                    window.close();
                    pairing_dirty = true;
                    changed = true;
                }
                if (do_deny) {
                    if (service) service->close_attempt(*do_deny, pairing::close_auth_failed);
                    window.cancel_pending(*do_deny);
                    pairing_dirty = true;
                    changed = true;
                }
                if (do_approve) {
                    bool ok = false;
                    Profile::Id peer_id{};
                    std::string label;
                    if (service && profile->ready() && do_approve->grants <= 127 &&
                        window.can_approve(time, do_approve->attempt_id, peer_id, label)) {
                        if (profile->save(peer_id, {label, do_approve->grants})) {
                            ok = service->send_paired(do_approve->attempt_id, desktop_name);
                            window.consume(do_approve->attempt_id);
                        } else {
                            // Never send Paired or consume trust on persistence failure.
                            service->close_attempt(do_approve->attempt_id, pairing::close_failure);
                            window.cancel_pending(do_approve->attempt_id);
                        }
                        pairing_dirty = true;
                        changed = true;
                    }
                    std::lock_guard lock(mutex);
                    last_approve_ok = ok;
                    handled_seq = command_seq;
                    wake.notify_all();
                }

                // Advance pairing timers authoritatively on the worker clock.
                std::uint64_t expired_attempt = 0;
                if (window.tick(time, &expired_attempt)) {
                    if (expired_attempt && service) {
                        auto code = window.view(time).phase == PairingPhase::cooldown
                            ? pairing::close_cooldown : pairing::close_timeout;
                        service->close_attempt(expired_attempt, code);
                    }
                    pairing_dirty = true;
                    changed = true;
                }

                bool effective_pair = window.is_open(time) || legacy_pairing;
                if (effective_pair != active_pair_flag) {
                    active_pair_flag = effective_pair;
                    changed = true;
                }
                if (changed && service) {
                    service->set_pairing_open(effective_pair);
                    if (!effective_pair) service->close_all_pairing(pairing::close_auth_failed);
                    dns.reset();
                    retry = time;
                }
                if (service) {
                    if (!profile->ready()) throw std::runtime_error("Certificate expired");
                    if (time >= policy) {
                        status.firewall = platform->firewall(selected, status.port);
                        policy = time + seconds(30);
                    }
                    if (time >= retry && (!dns || dns->status() == Publication::failed)) {
                        dns = platform->publish(selected, records(computer, status.port, active_pair_flag, occupied));
                        retry = time + seconds(30);
                    }
                    status.discovery = dns ? dns->status() : Publication::off;
                    for (auto& socket : udp) service->pump(*socket);
                }

                auto pv = window.view(time);
                bool pv_changed = pairing_dirty || pv.phase != last_phase ||
                    pv.remaining_seconds != last_pair_sec || pv.cooldown_seconds != last_cool_sec ||
                    pv.failures != last_failures ||
                    (pv.pending ? pv.pending->attempt_id : 0) != last_attempt;
                if (pv_changed) {
                    pairing_dirty = false;
                    last_phase = pv.phase;
                    last_pair_sec = pv.remaining_seconds;
                    last_cool_sec = pv.cooldown_seconds;
                    last_failures = pv.failures;
                    last_attempt = pv.pending ? pv.pending->attempt_id : 0;
                }
                publish(status, pv, pv_changed);
            } catch (...) {
                clear();
                status.state = LinkState::failed;
                publish(status, window.view(time), true);
                probe = time + seconds(2);
            }
        }
    }
};

Listener::Listener(std::shared_ptr<Profile> profile, std::function<void()> callback)
    : Listener(std::move(profile), std::move(callback), std::make_shared<Platform>()) {}
Listener::Listener(std::shared_ptr<Profile> profile, std::function<void()> callback,
                   std::shared_ptr<Platform> platform)
    : worker_(std::make_unique<Worker>(std::move(profile), std::move(callback), std::move(platform))) {}
Listener::~Listener() = default;
Link Listener::snapshot() const {
    std::lock_guard lock(worker_->mutex);
    return worker_->current;
}
PairingView Listener::pairing_snapshot() const {
    std::lock_guard lock(worker_->mutex);
    return worker_->current_pairing;
}
bool Listener::open_pairing() {
    std::unique_lock lock(worker_->mutex);
    if (worker_->stop) return false;
    auto target = ++worker_->command_seq;
    worker_->req_open = true;
    worker_->wake.notify_all();
    worker_->wake.wait(lock, [&] { return worker_->stop || worker_->handled_seq >= target; });
    return !worker_->stop && worker_->last_open_ok;
}
void Listener::close_pairing() {
    std::lock_guard lock(worker_->mutex);
    worker_->req_close = true;
    worker_->wake.notify_all();
}
bool Listener::approve_pairing(std::uint64_t attempt_id, unsigned grants) {
    std::unique_lock lock(worker_->mutex);
    if (worker_->stop || !attempt_id || grants > 127) return false;
    auto target = ++worker_->command_seq;
    worker_->req_approve = Worker::ApprovalRequest{attempt_id, grants};
    worker_->wake.notify_all();
    worker_->wake.wait(lock, [&] { return worker_->stop || worker_->handled_seq >= target; });
    return !worker_->stop && worker_->last_approve_ok;
}
void Listener::deny_pairing(std::uint64_t attempt_id) {
    std::lock_guard lock(worker_->mutex);
    worker_->req_deny = attempt_id;
    worker_->wake.notify_all();
}
void Listener::advertise(unsigned long long generation, int remaining_seconds, bool busy) {
    std::lock_guard lock(worker_->mutex);
    if (worker_->current.state != LinkState::listening || generation != worker_->current.generation) return;
    // Repeated UI renders must never extend an open window. Enforce expiry
    // even when the dispatcher cannot deliver another countdown tick.
    auto& until = worker_->open_until;
    if (remaining_seconds <= 0) until = {};
    else {
        auto deadline = steady_clock::now() + seconds((std::min)(remaining_seconds, 300));
        if (until == steady_clock::time_point{} || deadline < until) until = deadline;
    }
    worker_->busy = busy;
    worker_->wake.notify_one();
}
void Listener::refresh() {
    std::lock_guard lock(worker_->mutex);
    worker_->current = {};
    worker_->recheck = true;
    worker_->wake.notify_one();
}
} // namespace touchdroid::windows

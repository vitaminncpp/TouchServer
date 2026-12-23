#include "listener_internal.hpp"
#include <windns.h>
#include <atomic>
#include <cstring>
#include <mutex>

namespace touchdroid::windows::network {
Records records(std::wstring name, unsigned port, bool pairing, bool busy) {
    return {name + L"._touchdroid._udp.local.", name + L".local.", pairing ? L"1" : L"0",
            busy ? L"busy" : L"ready", port};
}

// The DNS client retains a context until completion. Never wait for mDNS on
// the UI thread or reference the listener from a late Windows callback.
struct Registration::Operation : std::enable_shared_from_this<Operation> {
    using Ref = std::shared_ptr<Operation>;
    using Instance = std::unique_ptr<DNS_SERVICE_INSTANCE, decltype(&DnsServiceFreeInstance)>;
    Instance instance{nullptr, DnsServiceFreeInstance};
    DNS_SERVICE_REGISTER_REQUEST request{};
    DNS_SERVICE_CANCEL cancel{};
    std::atomic<Publication> state{Publication::pending};
    std::mutex mutex;
    bool retired{};

    static void WINAPI removed(DWORD, void* context, PDNS_SERVICE_INSTANCE result) {
        std::unique_ptr<Ref> owner(static_cast<Ref*>(context));
        if (result && result != (*owner)->instance.get()) DnsServiceFreeInstance(result);
    }

    void withdraw() {
        request.pServiceInstance = instance.get();
        request.pRegisterCompletionCallback = removed;
        request.pQueryContext = new Ref(shared_from_this());
        if (DnsServiceDeRegister(&request, nullptr) != DNS_REQUEST_PENDING)
            delete static_cast<Ref*>(request.pQueryContext);
    }

    static void WINAPI completed(DWORD status, void* context, PDNS_SERVICE_INSTANCE result) {
        std::unique_ptr<Ref> owner(static_cast<Ref*>(context));
        auto& op = **owner;
        bool remove = false;
        {
            std::lock_guard lock(op.mutex);
            if (result && result != op.instance.get()) op.instance.reset(result);
            op.state = status == ERROR_SUCCESS ? Publication::published : Publication::failed;
            remove = op.retired && op.state == Publication::published;
        }
        if (remove) op.withdraw();
    }

    void stop() {
        Publication previous;
        {
            std::lock_guard lock(mutex);
            retired = true;
            previous = state.load();
        }
        if (previous == Publication::published) withdraw();
        if (previous == Publication::pending) DnsServiceRegisterCancel(&cancel);
    }
};

Registration::Registration(Adapter const& a, Records const& r) : op_(std::make_shared<Operation>()) {
    auto& op = *op_;
    unsigned index = a.v4.index ? a.v4.index : a.v6.index;
    if (!index || !a.private_only || !a.up || !r.port || r.port > 65535 ||
        (a.v4.index && a.v6.index && a.v4.index != a.v6.index)) {
        op.state = Publication::failed;
        return;
    }
    IP4_ADDRESS ip4{};
    IP6_ADDRESS ip6{};
    if (a.v4.index) ip4 = reinterpret_cast<sockaddr_in const&>(a.v4.value).sin_addr.s_addr;
    if (a.v6.index) std::memcpy(&ip6, &reinterpret_cast<sockaddr_in6 const&>(a.v6.value).sin6_addr, 16);
    PCWSTR keys[]{L"v", L"os", L"pair", L"state"};
    PCWSTR values[]{L"1", L"windows", r.pair.c_str(), r.state.c_str()};
    op.instance.reset(DnsServiceConstructInstance(r.instance.c_str(), r.target.c_str(),
        a.v4.index ? &ip4 : nullptr, a.v6.index ? &ip6 : nullptr,
        static_cast<WORD>(r.port), 0, 0, 4, keys, values));
    if (!op.instance) { op.state = Publication::failed; return; }
    op.instance->dwInterfaceIndex = index;
    auto& request = op.request;
    request.Version = DNS_QUERY_REQUEST_VERSION1;
    request.InterfaceIndex = index;
    request.pServiceInstance = op.instance.get();
    request.pRegisterCompletionCallback = Operation::completed;
    request.pQueryContext = new Operation::Ref(op_);
    if (DnsServiceRegister(&request, &op.cancel) != DNS_REQUEST_PENDING) {
        delete static_cast<Operation::Ref*>(request.pQueryContext);
        op.state = Publication::failed;
    }
}

Registration::~Registration() { op_->stop(); }
Publication Registration::status() const { return op_->state.load(); }
} // namespace touchdroid::windows::network

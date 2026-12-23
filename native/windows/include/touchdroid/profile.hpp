#pragma once

#include <touchdroid/ports.hpp>
#include <filesystem>
#include <map>
#include <memory>

namespace touchdroid::windows {
// The desktop owns one profile. Serialize mutations on the storage worker.
// Neither exported private keys nor transport/session state belong here.
class Profile final : public receiver::Identity, public receiver::TrustStore {
public:
    using Id = protocol::DeviceId;
    using Record = receiver::PeerRecord;
    using Records = std::map<Id, Record>;
    using Bytes = protocol::Bytes;

    // directory must be private to this installation. key_name is package-scoped.
    // A partial existing identity is an error, never an invitation to replace it.
    Profile(std::filesystem::path directory, std::wstring key_name);
    ~Profile() override;
    Profile(Profile const&) = delete;
    Profile& operator=(Profile const&) = delete;

    bool ready() const noexcept;
    bool renew();
    Id device_id() const override;
    Bytes const& certificate() const;
    // Raw P-256 signature for the platform TLS adapter, given a SHA-256 digest.
    std::array<std::uint8_t, 64> sign_digest(Id const& digest) const;

    Records const& peers() const;
    // Thread-safe copy of the committed trust snapshot.
    Records peers_snapshot() const;
    std::optional<Record> find(Id const& id) const override;
    bool save(Id const& id, Record const& record) override;
    bool forget(Id const& id) override;
    // Blocks or unblocks a single pin during coordinated edits or after failed persistence.
    void set_pin_blocked(Id const& id, bool blocked);
    bool is_pin_blocked(Id const& id) const noexcept;
    bool storage_healthy() const noexcept;

private:
    struct Storage;
    std::unique_ptr<Storage> store_;
};
} // namespace touchdroid::windows

#pragma once

#include <openssl/ssl.h>
#include <openssl/x509.h>

#include <windows.h>
#include <ncrypt.h>

#include <array>
#include <cstdint>
#include <stdexcept>

namespace probe {
inline void require(bool passed, const char* stage) {
    if (!passed) throw std::runtime_error(stage);
}

using Pin = std::array<uint8_t, 32>;
Pin checked_pin(X509* leaf);

// Only anonymous test keys. Neither the store nor the packaged app is involved.
struct Identity {
    Identity();
    Identity(const Identity&) = delete;
    Identity& operator=(const Identity&) = delete;
    ~Identity();

    bool sign(uint8_t* out, size_t* length, size_t capacity,
              const uint8_t* input, size_t size) const;
    bssl::UniquePtr<X509> leaf;
    Pin pin{};

private:
    NCRYPT_PROV_HANDLE provider = 0;
    NCRYPT_KEY_HANDLE key = 0;
};
} // namespace probe

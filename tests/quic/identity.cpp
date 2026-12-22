#include "identity.hpp"

#include <openssl/bn.h>
#include <openssl/ec.h>
#include <openssl/ecdsa.h>
#include <openssl/evp.h>
#include <openssl/sha.h>

#include <wincrypt.h>
#include <memory>

namespace probe {
Pin checked_pin(X509* leaf) {
    require(leaf && X509_cmp_current_time(X509_get0_notBefore(leaf)) < 0 &&
            X509_cmp_current_time(X509_get0_notAfter(leaf)) > 0, "leaf validity");
    require(X509_get_signature_nid(leaf) == NID_ecdsa_with_SHA256 &&
            X509_get_ext_by_NID(leaf, NID_key_usage, -1) >= 0 &&
            (X509_get_key_usage(leaf) & X509v3_KU_DIGITAL_SIGNATURE), "leaf profile");
    auto public_key = X509_get0_pubkey(leaf);
    auto ec = public_key ? EVP_PKEY_get0_EC_KEY(public_key) : nullptr;
    require(ec && EC_GROUP_get_curve_name(EC_KEY_get0_group(ec)) == NID_X9_62_prime256v1 &&
            X509_verify(leaf, public_key) == 1, "self-signed test leaf");

    uint8_t spki[128];
    auto cursor = spki;
    auto info = X509_get_X509_PUBKEY(leaf);
    const int size = i2d_X509_PUBKEY(info, nullptr);
    require(size > 0 && size <= static_cast<int>(sizeof(spki)) &&
            i2d_X509_PUBKEY(info, &cursor) == size, "serialize peer SPKI");
    Pin pin;
    SHA256(spki, size, pin.data());
    return pin;
}

Identity::Identity() {
    require(NCryptOpenStorageProvider(&provider, MS_KEY_STORAGE_PROVIDER, 0) == 0,
            "open CNG provider");
    try {
        require(NCryptCreatePersistedKey(provider, &key, NCRYPT_ECDSA_P256_ALGORITHM,
                                         nullptr, 0, 0) == 0 &&
                NCryptFinalizeKey(key, 0) == 0, "create ephemeral signing key");
        DWORD policy = 0, bytes = 0;
        require(NCryptGetProperty(key, NCRYPT_EXPORT_POLICY_PROPERTY,
                    reinterpret_cast<BYTE*>(&policy), sizeof(policy), &bytes, 0) == 0 &&
                bytes == sizeof(policy) && policy == 0, "non-exportable key policy");

        BYTE name[128];
        CERT_NAME_BLOB subject{sizeof(name), name};
        require(CertStrToNameW(X509_ASN_ENCODING, L"CN=TouchDroid loopback",
                    CERT_X500_NAME_STR, nullptr, name, &subject.cbData, nullptr), "subject");
        char signature_oid[] = szOID_ECDSA_SHA256;
        CRYPT_ALGORITHM_IDENTIFIER algorithm{signature_oid, {}};
        char usage_oid[] = szOID_KEY_USAGE;
        BYTE usage[] = {0x03, 0x02, 0x07, CERT_DIGITAL_SIGNATURE_KEY_USAGE};
        CERT_EXTENSION extension{usage_oid, TRUE, {sizeof(usage), usage}};
        CERT_EXTENSIONS extensions{1, &extension};
        std::unique_ptr<const CERT_CONTEXT, decltype(&CertFreeCertificateContext)> cert(
            CertCreateSelfSignCertificate(key, &subject, CERT_CREATE_SELFSIGN_NO_KEY_INFO,
                nullptr, &algorithm, nullptr, nullptr, &extensions), CertFreeCertificateContext);
        require(cert != nullptr, "self-sign CNG certificate");
        const uint8_t* encoded = cert->pbCertEncoded;
        leaf.reset(d2i_X509(nullptr, &encoded, cert->cbCertEncoded));
        // Derive the expected pin independently of BoringSSL's peer parser.
        BYTE spki[128];
        DWORD size = sizeof(spki);
        require(CryptEncodeObjectEx(X509_ASN_ENCODING, X509_PUBLIC_KEY_INFO,
                    &cert->pCertInfo->SubjectPublicKeyInfo, 0, nullptr, spki, &size),
                "encode Windows SPKI");
        DWORD digest_size = static_cast<DWORD>(pin.size());
        require(CryptHashCertificate2(BCRYPT_SHA256_ALGORITHM, 0, nullptr, spki, size,
                    pin.data(), &digest_size) && digest_size == pin.size() &&
                checked_pin(leaf.get()) == pin, "compare Windows and TLS pins");
    } catch (...) {
        if (key) NCryptFreeObject(key);
        NCryptFreeObject(provider);
        throw;
    }
}

Identity::~Identity() {
    NCryptFreeObject(key);
    NCryptFreeObject(provider);
}

bool Identity::sign(uint8_t* out, size_t* length, size_t capacity,
                    const uint8_t* input, size_t size) const {
    uint8_t digest[SHA256_DIGEST_LENGTH], raw[64];
    SHA256(input, size, digest);
    DWORD written = 0;
    if (NCryptSignHash(key, nullptr, digest, sizeof(digest), raw, sizeof(raw),
                       &written, 0) != 0 || written != sizeof(raw)) return false;

    // CNG supplies fixed-width r || s. TLS expects DER ECDSA-Sig-Value.
    bssl::UniquePtr<ECDSA_SIG> sig(ECDSA_SIG_new());
    bssl::UniquePtr<BIGNUM> r(BN_bin2bn(raw, 32, nullptr));
    bssl::UniquePtr<BIGNUM> s(BN_bin2bn(raw + 32, 32, nullptr));
    if (!sig || !r || !s || !ECDSA_SIG_set0(sig.get(), r.get(), s.get())) return false;
    r.release();
    s.release();
    const int n = i2d_ECDSA_SIG(sig.get(), nullptr);
    if (n <= 0 || static_cast<size_t>(n) > capacity || i2d_ECDSA_SIG(sig.get(), &out) != n)
        return false;
    *length = n;
    return true;
}
} // namespace probe

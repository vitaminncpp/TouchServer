#define NOMINMAX
#include <windows.h>
#include <wincrypt.h>
#include <ncrypt.h>
#include <bcrypt.h>
#include <dpapi.h>

#include <touchdroid/profile.hpp>
#include <algorithm>
#include <cstring>
#include <mutex>
#include <set>
#include <stdexcept>
#include <utility>

#pragma comment(lib, "ncrypt.lib")
#pragma comment(lib, "crypt32.lib")
#pragma comment(lib, "bcrypt.lib")

namespace touchdroid::windows {
namespace {
using namespace protocol;
using Path = std::filesystem::path;
using Cert = std::unique_ptr<const CERT_CONTEXT, decltype(&CertFreeCertificateContext)>;
constexpr DWORD max_file = 1024 * 1024;
constexpr size_t max_peers = 4096;

// Keep exceptions independent of the filename, key, record and system error.
void require(bool ok) {
    if (!ok) throw std::runtime_error("Desktop profile unavailable");
}

struct File {
    HANDLE value{INVALID_HANDLE_VALUE};
    ~File() { if (value != INVALID_HANDLE_VALUE) CloseHandle(value); }
    File() = default;
    File(const File&) = delete;
    File& operator=(const File&) = delete;
};

struct Key {
    NCRYPT_PROV_HANDLE provider{};
    NCRYPT_KEY_HANDLE handle{};
    ~Key() {
        if (handle) NCryptFreeObject(handle);
        if (provider) NCryptFreeObject(provider);
    }

    void open(std::wstring const& name, bool existing) {
        require(!name.empty() && name.size() <= 240);
        require(NCryptOpenStorageProvider(&provider, MS_KEY_STORAGE_PROVIDER, 0) == 0);
        if (existing) {
            require(NCryptOpenKey(provider, &handle, name.c_str(), 0, NCRYPT_SILENT_FLAG) == 0);
        } else {
            // No machine key, export permission or overwrite flag.
            require(NCryptCreatePersistedKey(provider, &handle, NCRYPT_ECDSA_P256_ALGORITHM,
                                              name.c_str(), 0, 0) == 0);
            DWORD usage = NCRYPT_ALLOW_SIGNING_FLAG;
            require(NCryptSetProperty(handle, NCRYPT_KEY_USAGE_PROPERTY,
                    reinterpret_cast<BYTE*>(&usage), sizeof(usage), 0) == 0);
            require(NCryptFinalizeKey(handle, NCRYPT_SILENT_FLAG) == 0);
        }
        DWORD policy{}, size{};
        require(NCryptGetProperty(handle, NCRYPT_EXPORT_POLICY_PROPERTY,
            reinterpret_cast<BYTE*>(&policy), sizeof(policy), &size, 0) == 0 &&
            size == sizeof(policy) && policy == 0);
        wchar_t algorithm[64]{};
        require(NCryptGetProperty(handle, NCRYPT_ALGORITHM_PROPERTY,
            reinterpret_cast<BYTE*>(algorithm), sizeof(algorithm), &size, 0) == 0 &&
            std::wcscmp(algorithm, NCRYPT_ECDSA_P256_ALGORITHM) == 0);
    }

    std::array<BYTE, 64> sign(DeviceId const& digest) const {
        std::array<BYTE, 64> signature{};
        DWORD written{};
        auto copy = digest;
        require(NCryptSignHash(handle, nullptr, copy.data(), static_cast<DWORD>(copy.size()),
            signature.data(), static_cast<DWORD>(signature.size()), &written,
            NCRYPT_SILENT_FLAG) == 0 && written == signature.size());
        return signature;
    }
};

Cert issue(Key const& key) {
    BYTE name[128]{};
    CERT_NAME_BLOB subject{sizeof(name), name};
    require(CertStrToNameW(X509_ASN_ENCODING, L"CN=TouchDroid", CERT_X500_NAME_STR,
        nullptr, name, &subject.cbData, nullptr) != FALSE);
    char oid[] = szOID_ECDSA_SHA256;
    CRYPT_ALGORITHM_IDENTIFIER algorithm{oid, {}};
    char usage_oid[] = szOID_KEY_USAGE;
    BYTE usage[] = {0x03, 0x02, 0x07, CERT_DIGITAL_SIGNATURE_KEY_USAGE};
    CERT_EXTENSION extension{usage_oid, TRUE, {sizeof(usage), usage}};
    CERT_EXTENSIONS extensions{1, &extension};
    Cert cert(CertCreateSelfSignCertificate(key.handle, &subject, CERT_CREATE_SELFSIGN_NO_KEY_INFO,
        nullptr, &algorithm, nullptr, nullptr, &extensions), CertFreeCertificateContext);
    require(cert && CertVerifyTimeValidity(nullptr, cert->pCertInfo) == 0);
    return cert;
}

DeviceId validate(Key const& key, Cert const& cert) {
    require(cert != nullptr);
    auto info = cert->pCertInfo;
    BYTE usage{};
    require(std::strcmp(info->SignatureAlgorithm.pszObjId, szOID_ECDSA_SHA256) == 0 &&
        CertFindExtension(szOID_KEY_USAGE, info->cExtension, info->rgExtension) &&
        CertGetIntendedKeyUsage(X509_ASN_ENCODING, info, &usage, 1) &&
        usage == CERT_DIGITAL_SIGNATURE_KEY_USAGE);
    auto context = const_cast<CERT_CONTEXT*>(cert.get());
    require(CryptVerifyCertificateSignatureEx(0, X509_ASN_ENCODING,
        CRYPT_VERIFY_CERT_SIGN_SUBJECT_CERT, context, CRYPT_VERIFY_CERT_SIGN_ISSUER_CERT,
        context, 0, nullptr) != FALSE);

    // Hash the actual leaf's DER SubjectPublicKeyInfo, never the certificate
    // bytes, display label, CNG blob or container name.
    BYTE spki[256]{};
    DWORD size = sizeof(spki);
    require(CryptEncodeObjectEx(X509_ASN_ENCODING, X509_PUBLIC_KEY_INFO,
        &info->SubjectPublicKeyInfo, 0, nullptr, spki, &size) != FALSE);
    DeviceId id{};
    DWORD length = static_cast<DWORD>(id.size());
    require(CryptHashCertificate2(BCRYPT_SHA256_ALGORITHM, 0, nullptr,
        spki, size, id.data(), &length) && length == id.size());

    // Prove the reopened signing handle still matches the stored public key.
    DeviceId nonce{};
    require(BCryptGenRandom(nullptr, nonce.data(), static_cast<ULONG>(nonce.size()),
        BCRYPT_USE_SYSTEM_PREFERRED_RNG) == 0);
    auto signature = key.sign(nonce);
    BCRYPT_KEY_HANDLE public_key{};
    require(CryptImportPublicKeyInfoEx2(X509_ASN_ENCODING, &info->SubjectPublicKeyInfo,
        0, nullptr, &public_key) != FALSE);
    auto status = BCryptVerifySignature(public_key, nullptr, nonce.data(),
        static_cast<ULONG>(nonce.size()), signature.data(), static_cast<ULONG>(signature.size()), 0);
    BCryptDestroyKey(public_key);
    require(status == 0);
    return id;
}

bool valid(Profile::Record const& record) {
    auto const& label = record.label;
    if (record.grants > 127 || label.empty() || label.size() > 64) return false;
    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, label.data(),
                              static_cast<int>(label.size()), nullptr, 0)) return false;
    unsigned char previous = 0;
    for (unsigned char c : label) {
        if (c < 32 || c == 127 || (previous == 0xc2 && c >= 0x80 && c <= 0x9f)) return false;
        previous = c;
    }
    return true;
}

Bytes protect(Bytes& bytes, bool encrypt) {
    require(!bytes.empty() && bytes.size() <= max_file);
    DATA_BLOB input{static_cast<DWORD>(bytes.size()), bytes.data()}, output{};
    // Per-user DPAPI, with no UI or machine-scope fallback.
    auto ok = encrypt ?
        CryptProtectData(&input, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &output) :
        CryptUnprotectData(&input, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &output);
    require(ok != FALSE);
    std::unique_ptr<void, decltype(&LocalFree)> buffer(output.pbData, LocalFree);
    require(output.cbData && output.cbData <= max_file);
    return Bytes(output.pbData, output.pbData + output.cbData);
}

std::optional<Bytes> read_file(Path const& path) {
    File file;
    file.value = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                             OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (file.value == INVALID_HANDLE_VALUE && GetLastError() == ERROR_FILE_NOT_FOUND)
        return std::nullopt;
    BY_HANDLE_FILE_INFORMATION info{};
    require(GetFileInformationByHandle(file.value, &info) &&
        !(info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) && !info.nFileSizeHigh &&
        info.nFileSizeLow && info.nFileSizeLow <= max_file);
    Bytes bytes(info.nFileSizeLow);
    DWORD read{};
    require(ReadFile(file.value, bytes.data(), info.nFileSizeLow, &read, nullptr) &&
            read == info.nFileSizeLow);
    return bytes;
}

void commit(Path const& path, Bytes& plain) {
    auto sealed = protect(plain, true);
    Path temp = path;
    temp += L".pending";
    // Only one owner holds the profile lease. A leftover pending file is
    // never read, even if the destination is missing.
    require(DeleteFileW(temp.c_str()) || GetLastError() == ERROR_FILE_NOT_FOUND);
    try {
        {
            File file;
            file.value = CreateFileW(temp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                                     FILE_ATTRIBUTE_NORMAL, nullptr);
            DWORD written{};
            require(WriteFile(file.value, sealed.data(), static_cast<DWORD>(sealed.size()),
                &written, nullptr) && written == sealed.size() && FlushFileBuffers(file.value));
        }
        require(MoveFileExW(temp.c_str(), path.c_str(),
            MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != FALSE);
    } catch (...) {
        DeleteFileW(temp.c_str());
        throw;
    }
}

// Plaintext schema v1: magic/version, u16 DER length, leaf DER, u16 record
// count, then (32-byte pin, u8 grants, u8 UTF-8 size, name) in pin order.
constexpr BYTE version[] = {'T','D','P',1};

void put16(Bytes& out, size_t value) {
    require(value <= 65535);
    out.push_back(static_cast<BYTE>(value));
    out.push_back(static_cast<BYTE>(value >> 8));
}

struct Reader {
    Bytes const& bytes;
    size_t pos{};
    BYTE const* take(size_t n) {
        require(n <= bytes.size() - pos);
        pos += n;
        return bytes.data() + pos - n;
    }
    unsigned get16() {
        auto p = take(2);
        return p[0] | (static_cast<unsigned>(p[1]) << 8);
    }
};
} // namespace

struct Profile::Storage {
    mutable std::recursive_mutex mutex;
    File lease;
    Path path;
    Key key;
    Cert cert{nullptr, CertFreeCertificateContext};
    Bytes der;
    Id id{};
    Records records;
    std::set<Id> blocked_pins;
    bool storage_failed{};

    bool is_ready_locked() const noexcept {
        return CertVerifyTimeValidity(nullptr, cert->pCertInfo) == 0;
    }

    void persist(Cert const& leaf, Records const& peers) const {
        Bytes out(std::begin(version), std::end(version));
        put16(out, leaf->cbCertEncoded);
        out.insert(out.end(), leaf->pbCertEncoded, leaf->pbCertEncoded + leaf->cbCertEncoded);
        put16(out, peers.size());
        for (auto const& [pin, peer] : peers) {
            out.insert(out.end(), pin.begin(), pin.end());
            out.push_back(static_cast<BYTE>(peer.grants));
            out.push_back(static_cast<BYTE>(peer.label.size()));
            out.insert(out.end(), peer.label.begin(), peer.label.end());
        }
        commit(path, out);
    }

    void load(Bytes& sealed) {
        auto plain = protect(sealed, false);
        Reader reader{plain};
        require(std::equal(std::begin(version), std::end(version), reader.take(sizeof(version))));
        auto length = reader.get16();
        auto data = reader.take(length);
        cert.reset(CertCreateCertificateContext(X509_ASN_ENCODING, data, length));
        require(cert && cert->cbCertEncoded == length);
        id = validate(key, cert);
        auto count = reader.get16();
        require(count <= max_peers);
        while (count--) {
            Id pin{};
            std::memcpy(pin.data(), reader.take(pin.size()), pin.size());
            auto grants = *reader.take(1);
            auto size = *reader.take(1);
            Record peer{std::string(reinterpret_cast<char const*>(reader.take(size)), size), grants};
            require(valid(peer) && records.emplace(pin, std::move(peer)).second);
        }
        require(reader.pos == plain.size());
    }
};

Profile::Profile(Path directory, std::wstring name) : store_(std::make_unique<Storage>()) {
    auto& s = *store_;
    s.path = directory / L"identity.tdp";
    s.lease.value = CreateFileW((directory / L"identity.lock").c_str(), GENERIC_WRITE, 0,
        nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    require(s.lease.value != INVALID_HANDLE_VALUE);
    auto sealed = read_file(s.path);
    s.key.open(name, sealed.has_value());
    if (sealed) {
        s.load(*sealed);
    } else {
        try {
            s.cert = issue(s.key);
            s.id = validate(s.key, s.cert);
            s.persist(s.cert, {});
        } catch (...) {
            // Only a new key created by this call can be rolled back.
            if (NCryptDeleteKey(s.key.handle, NCRYPT_SILENT_FLAG) == 0) s.key.handle = 0;
            throw;
        }
    }
    s.der.assign(s.cert->pbCertEncoded, s.cert->pbCertEncoded + s.cert->cbCertEncoded);
}

Profile::~Profile() = default;

bool Profile::ready() const noexcept {
    std::lock_guard lock(store_->mutex);
    return store_->is_ready_locked();
}

bool Profile::renew() {
    std::lock_guard lock(store_->mutex);
    try {
        auto next = issue(store_->key);
        require(validate(store_->key, next) == store_->id);
        Bytes der(next->pbCertEncoded, next->pbCertEncoded + next->cbCertEncoded);
        store_->persist(next, store_->records);
        store_->cert = std::move(next);
        store_->der.swap(der);
        if (store_->blocked_pins.empty()) store_->storage_failed = false;
        return true;
    } catch (...) {
        store_->storage_failed = true;
        return false;
    }
}

Profile::Id Profile::device_id() const { return store_->id; }

Profile::Bytes const& Profile::certificate() const {
    std::lock_guard lock(store_->mutex);
    require(store_->is_ready_locked());
    return store_->der;
}

std::array<std::uint8_t, 64> Profile::sign_digest(Id const& digest) const {
    std::lock_guard lock(store_->mutex);
    require(store_->is_ready_locked());
    return store_->key.sign(digest);
}

Profile::Records const& Profile::peers() const {
    std::lock_guard lock(store_->mutex);
    require(store_->is_ready_locked());
    return store_->records;
}

Profile::Records Profile::peers_snapshot() const {
    std::lock_guard lock(store_->mutex);
    require(store_->is_ready_locked());
    return store_->records;
}

std::optional<Profile::Record> Profile::find(Id const& pin) const {
    std::lock_guard lock(store_->mutex);
    if (!store_->is_ready_locked()) return std::nullopt;
    if (store_->blocked_pins.count(pin)) return std::nullopt;
    auto it = store_->records.find(pin);
    if (it == store_->records.end()) return std::nullopt;
    return it->second;
}

bool Profile::save(Id const& pin, Record const& record) {
    std::lock_guard lock(store_->mutex);
    if (!store_->is_ready_locked() || !valid(record)) return false;
    try {
        auto next = store_->records;
        next.insert_or_assign(pin, record);
        if (next.size() > max_peers) return false;
        store_->persist(store_->cert, next);
        store_->records.swap(next);
        store_->blocked_pins.erase(pin);
        store_->storage_failed = false;
        return true;
    } catch (...) {
        // Keep the affected pin blocked until persistence succeeds or restarts.
        store_->blocked_pins.insert(pin);
        store_->storage_failed = true;
        return false;
    }
}

bool Profile::forget(Id const& pin) {
    std::lock_guard lock(store_->mutex);
    if (!store_->is_ready_locked()) return false;
    try {
        auto next = store_->records;
        if (!next.erase(pin)) {
            store_->blocked_pins.erase(pin);
            return true;
        }
        store_->persist(store_->cert, next);
        store_->records.swap(next);
        store_->blocked_pins.erase(pin);
        store_->storage_failed = false;
        return true;
    } catch (...) {
        store_->blocked_pins.insert(pin);
        store_->storage_failed = true;
        return false;
    }
}

void Profile::set_pin_blocked(Id const& id, bool blocked) {
    std::lock_guard lock(store_->mutex);
    if (blocked) store_->blocked_pins.insert(id);
    else store_->blocked_pins.erase(id);
}

bool Profile::is_pin_blocked(Id const& id) const noexcept {
    std::lock_guard lock(store_->mutex);
    return store_->blocked_pins.count(id) != 0;
}

bool Profile::storage_healthy() const noexcept {
    std::lock_guard lock(store_->mutex);
    return !store_->storage_failed;
}
} // namespace touchdroid::windows

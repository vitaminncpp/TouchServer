#define NOMINMAX
#include <windows.h>
#include <ncrypt.h>
#include <wincrypt.h>
#include <dpapi.h>
#include <objbase.h>

#include <touchdroid/profile.hpp>
#include <algorithm>
#include <cstdio>
#include <fstream>
#include <stdexcept>
#include <string>

using touchdroid::windows::Profile;
using Bytes = Profile::Bytes;
using Path = std::filesystem::path;
namespace fs = std::filesystem;

#define CHECK(x) do { if (!(x)) throw std::runtime_error("profile test line " TD_STR(__LINE__)); } while (false)
#define TD_STR_IMPL(n) #n
#define TD_STR(n) TD_STR_IMPL(n)

namespace {
constexpr char label[] = "Synthetic tablet";
const Profile::Id phone{42};
const Profile::Id second{43};

std::wstring unique() {
    GUID guid{};
    wchar_t value[40]{};
    CHECK(CoCreateGuid(&guid) == S_OK && StringFromGUID2(guid, value, 40));
    return value;
}

struct TestKey {
    NCRYPT_PROV_HANDLE provider{};
    NCRYPT_KEY_HANDLE handle{};
    explicit TestKey(std::wstring const& alias) {
        CHECK(NCryptOpenStorageProvider(&provider, MS_KEY_STORAGE_PROVIDER, 0) == 0);
        CHECK(NCryptOpenKey(provider, &handle, alias.c_str(), 0, NCRYPT_SILENT_FLAG) == 0);
    }
    ~TestKey() {
        if (handle) NCryptFreeObject(handle);
        NCryptFreeObject(provider);
    }
    void erase() {
        CHECK(NCryptDeleteKey(handle, NCRYPT_SILENT_FLAG) == 0);
        handle = 0;
    }
};

struct Fixture {
    Path dir;
    std::wstring alias;
    bool owned{};
    explicit Fixture(Path root = fs::temp_directory_path(), std::wstring suffix = unique())
        : dir(root / (L"td-profile-" + suffix)), alias(L"TouchDroid.Tests." + suffix) {
        CHECK(fs::create_directory(dir));
    }
    ~Fixture() {
        if (owned) {
            try { TestKey(alias).erase(); }
            catch (...) { std::fputs("Test key cleanup failed\n", stderr); }
        }
        std::error_code ec;
        for (auto name : {"identity.tdp", "identity.tdp.pending", "identity.lock", "expected.id"})
            fs::remove(dir / name, ec);
        fs::remove(dir, ec);
    }
    Path file() const { return dir / "identity.tdp"; }
};

Bytes read(Path const& file) {
    std::ifstream input(file, std::ios::binary);
    CHECK(input);
    return Bytes(std::istreambuf_iterator<char>(input), {});
}

void write(Path const& file, Bytes const& data) {
    std::ofstream output(file, std::ios::binary);
    output.write(reinterpret_cast<char const*>(data.data()), data.size());
    output.close();
    CHECK(output);
}

Bytes dpapi(Bytes data, bool encrypt) {
    DATA_BLOB in{static_cast<DWORD>(data.size()), data.data()}, out{};
    auto ok = encrypt ?
        CryptProtectData(&in, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out) :
        CryptUnprotectData(&in, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out);
    if (!ok) return {};
    Bytes result(out.pbData, out.pbData + out.cbData);
    LocalFree(out.pbData);
    return result;
}

bool rejects(Fixture const& fixture) {
    try { Profile profile(fixture.dir, fixture.alias); }
    catch (std::runtime_error const&) { return true; }
    return false;
}

void reopen(Path dir, std::wstring alias) {
    Profile profile(dir, alias);
    auto id = profile.device_id();
    CHECK(profile.ready() && Bytes(id.begin(), id.end()) == read(dir / "expected.id"));
    CHECK(profile.find(phone)->label == label && profile.find(phone)->grants == 31);
    auto leaf = profile.certificate();
    CHECK(profile.renew() && profile.device_id() == id && profile.certificate() != leaf);
    CHECK(profile.find(phone)->grants == 31);
    CHECK(profile.save(phone, {label, 64}) && profile.forget(second));
}

void restart(Fixture const& f) {
    wchar_t exe[32768]{};
    CHECK(GetModuleFileNameW(nullptr, exe, 32768));
    auto command = L"\"" + std::wstring(exe) + L"\" reopen \"" + f.dir.wstring() + L"\" " + f.alias;
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    CHECK(CreateProcessW(exe, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                          nullptr, nullptr, &startup, &process));
    DWORD code{};
    auto passed = WaitForSingleObject(process.hProcess, 15000) == WAIT_OBJECT_0 &&
                  GetExitCodeProcess(process.hProcess, &code) && !code;
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    CHECK(passed);
}

// Reissue a genuinely expired test leaf with the same test key. No clock change.
void expire(Fixture const& f) {
    auto bytes = dpapi(read(f.file()), false);
    CHECK(bytes.size() > 8);
    auto length = bytes[4] + 256u * bytes[5];
    auto old = CertCreateCertificateContext(X509_ASN_ENCODING, bytes.data() + 6, length);
    CHECK(old);
    TestKey key(f.alias);
    SYSTEMTIME from{2020, 1, 0, 1}, until{2021, 1, 0, 1};
    auto info = old->pCertInfo;
    CERT_EXTENSIONS extensions{info->cExtension, info->rgExtension};
    auto expired = CertCreateSelfSignCertificate(key.handle, &info->Subject,
        CERT_CREATE_SELFSIGN_NO_KEY_INFO, nullptr, &info->SignatureAlgorithm,
        &from, &until, &extensions);
    CHECK(expired);
    bytes.erase(bytes.begin() + 6, bytes.begin() + 6 + length);
    bytes.insert(bytes.begin() + 6, expired->pbCertEncoded, expired->pbCertEncoded + expired->cbCertEncoded);
    bytes[4] = static_cast<BYTE>(expired->cbCertEncoded);
    bytes[5] = static_cast<BYTE>(expired->cbCertEncoded >> 8);
    CertFreeCertificateContext(expired);
    CertFreeCertificateContext(old);
    write(f.file(), dpapi(bytes, true));
}

void test() {
    Fixture f;
    Profile::Id id{};
    {
        Profile p(f.dir, f.alias);
        f.owned = true;
        CHECK(p.ready() && p.peers().empty() && rejects(f));
        id = p.device_id();
        write(f.dir / "expected.id", Bytes(id.begin(), id.end()));
        for (unsigned i = 0; i < 7; ++i) {
            CHECK(p.save(phone, {label, 1u << i}));
            CHECK(p.find(phone)->grants == (1u << i));
        }
        CHECK(p.save(phone, {label, 31}) && p.save(second, {label, 127}));
        CHECK(!p.save(second, {"", 1}) && !p.save(second, {label, 128}));
        CHECK(!p.save(second, {"bad\n", 1}) && !p.save(second, {"\xc2\x89", 1}));
        CHECK(!p.save(second, {"\xff", 1}) && !p.save(second, {std::string(65, 'x'), 1}));
        auto bytes = read(f.file());
        CHECK(std::search(bytes.begin(), bytes.end(), label, label + sizeof(label) - 1) == bytes.end());
        CHECK(!dpapi(bytes, false).empty());
    }
    restart(f);
    auto original = read(f.file());
    // Deny delete sharing so that the flushed temporary file cannot replace
    // the committed snapshot. Both memory and disk must keep the old grants.
    {
        Profile p(f.dir, f.alias);
        CHECK(p.find(phone)->grants == 64 && !p.find(second));
        auto block = CreateFileW(f.file().c_str(), GENERIC_READ, FILE_SHARE_READ,
                                  nullptr, OPEN_EXISTING, 0, nullptr);
        CHECK(block != INVALID_HANDLE_VALUE);
        CHECK(!p.save(phone, {label, 0}) && !p.forget(phone) && !p.renew());
        CloseHandle(block);
        // Phase 08: failed persistence keeps the affected pin blocked while leaving disk/committed data intact.
        CHECK(p.is_pin_blocked(phone) && !p.find(phone) && !p.storage_healthy());
        CHECK(p.peers().at(phone).grants == 64 && read(f.file()) == original);
    }
    write(f.dir / "identity.tdp.pending", {1,2,3});
    {
        Profile p(f.dir, f.alias);
        CHECK(p.device_id() == id && p.find(phone)->grants == 64);
    }
    auto bad = original;
    bad[bad.size() / 2] ^= 1;
    write(f.file(), bad);
    CHECK(rejects(f) && read(f.file()) == bad);
    for (int invalid = 0; invalid < 4; ++invalid) {
        auto decoded = dpapi(original, false);
        if (invalid == 0) decoded[3] = 2;
        if (invalid == 1) decoded.push_back(0);
        if (invalid == 2) decoded.resize(7);
        if (invalid == 3) decoded[decoded.size() - sizeof(label) - 1] = 128;
        write(f.file(), dpapi(decoded, true));
        CHECK(rejects(f));
    }
    write(f.file(), original);
    expire(f);
    {
        Profile p(f.dir, f.alias);
        CHECK(!p.ready() && !p.find(phone) && !p.save(phone, {label, 31}));
        CHECK(p.renew() && p.ready() && p.device_id() == id && p.find(phone)->grants == 64);
    }
    fs::remove(f.file());
    CHECK(rejects(f)); // A missing store must not overwrite an existing key.
    write(f.file(), original);
    TestKey(f.alias).erase();
    f.owned = false;
    CHECK(rejects(f) && read(f.file()) == original);
    fs::remove(f.file());
    {
        Profile replacement(f.dir, f.alias);
        f.owned = true;
        CHECK(replacement.device_id() != id && replacement.peers().empty());
    }
    write(f.file(), original);
    CHECK(rejects(f) && read(f.file()) == original);
    TestKey(f.alias).erase();
    f.owned = false;
}

// Optional two-user exercise. The source holds a synthetic profile for one
// minute. Only its encrypted file and public test identity cross accounts.
void publish(Path root) {
    Fixture f(root);
    {
        Profile source(f.dir, f.alias);
        f.owned = true;
        CHECK(source.save(phone, {label, 31}));
        auto id = source.device_id();
        write(f.dir / "expected.id", Bytes(id.begin(), id.end()));
        std::puts("Synthetic profile ready");
        std::fflush(stdout);
        Sleep(60000);
    }
    TestKey(f.alias).erase();
    f.owned = false;
}

void isolate(Path source, bool denial_only) {
    auto folder = source.filename().wstring();
    CHECK(folder.size() == 49 && folder.substr(0, 11) == L"td-profile-");
    auto suffix = folder.substr(11);
    GUID guid{};
    CHECK(CLSIDFromString(suffix.c_str(), &guid) == S_OK);
    auto encrypted = read(source / "identity.tdp");
    CHECK(!encrypted.empty() && dpapi(encrypted, false).empty());
    bool accessible = false;
    try { TestKey key(L"TouchDroid.Tests." + suffix); accessible = true; }
    catch (std::runtime_error const&) {}
    CHECK(!accessible);
    std::puts("PASS other token cannot open the named key or decrypt the synthetic store");
    if (denial_only) return;
    Fixture f(fs::temp_directory_path(), suffix);
    write(f.file(), encrypted);
    CHECK(rejects(f));
    fs::remove(f.file());
    {
        Profile own(f.dir, f.alias);
        f.owned = true;
        auto id = own.device_id();
        CHECK(own.ready() && own.peers().empty() &&
            Bytes(id.begin(), id.end()) != read(source / "expected.id"));
        CHECK(own.save(second, {"Other tablet", 1}));
    }
    {
        Profile again(f.dir, f.alias);
        CHECK(!again.find(phone) && again.find(second)->grants == 1);
    }
    TestKey(f.alias).erase();
    f.owned = false;
}
} // namespace

int wmain(int argc, wchar_t** argv) {
    try {
        if (argc == 1) test();
        else if (argc == 4 && std::wstring(argv[1]) == L"reopen") reopen(argv[2], argv[3]);
        else if (argc == 3 && std::wstring(argv[1]) == L"publish") publish(argv[2]);
        else if (argc == 3 && std::wstring(argv[1]) == L"isolate") isolate(argv[2], false);
        else if (argc == 3 && std::wstring(argv[1]) == L"deny") isolate(argv[2], true);
        else return 2;
        std::puts("PASS Windows profile checks");
        return 0;
    } catch (std::runtime_error const& error) {
        if (std::string(error.what()).find("profile test line ") == 0)
            std::fprintf(stderr, "%s\n", error.what());
    } catch (...) {}
    std::fputs("Windows profile check failed\n", stderr);
    return 1;
}

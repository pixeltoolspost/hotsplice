// SPDX-License-Identifier: GPL-3.0-only
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <bcrypt.h>
#include <webauthn.h>

#include "approval.hpp"
#include <algorithm>
#include <array>
#include <cstring>
#include <memory>

namespace approval {
namespace {
constexpr auto rp = L"hotsplice.local";
constexpr std::string_view rp_name = "hotsplice.local";
constexpr auto es256 = WEBAUTHN_COSE_ALGORITHM_ECDSA_P256_WITH_SHA256;
constexpr DWORD timeout_ms = 120'000;
constexpr std::uint8_t user_present_and_verified = 0x05;

[[noreturn]] void fail() { throw OperationError{unavailable}; }

std::span<const std::uint8_t> view(std::string_view string) {
    return {reinterpret_cast<const std::uint8_t*>(string.data()), string.size()};
}

std::array<std::uint8_t, 32> sha256(std::span<const std::uint8_t> data) {
    std::array<std::uint8_t, 32> hash{};
    BCRYPT_ALG_HANDLE algorithm = nullptr;
    if (BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0) != 0) fail();
    const auto status = BCryptHash(algorithm, nullptr, 0, const_cast<PUCHAR>(data.data()),
                                   static_cast<ULONG>(data.size()), hash.data(), static_cast<ULONG>(hash.size()));
    BCryptCloseAlgorithmProvider(algorithm, 0);
    if (status != 0) fail();
    return hash;
}

std::string client_json(std::string_view type, std::span<const std::uint8_t> challenge) {
    constexpr std::string_view base64 = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    std::string encoded;
    unsigned buffer = 0;
    unsigned bits = 0;
    for (const auto byte : challenge) {
        buffer = (buffer << 8) | byte;
        bits += 8;
        while (bits >= 6) {
            bits -= 6;
            encoded.push_back(base64[(buffer >> bits) & 63]);
        }
    }
    if (bits) encoded.push_back(base64[(buffer << (6 - bits)) & 63]);
    return "{\"type\":\"" + std::string(type) + "\",\"challenge\":\"" + encoded +
        "\",\"origin\":\"https://hotsplice.local\",\"crossOrigin\":false}";
}

WEBAUTHN_CLIENT_DATA client_data(std::string& json) {
    return {WEBAUTHN_CLIENT_DATA_CURRENT_VERSION, static_cast<DWORD>(json.size()),
            reinterpret_cast<PBYTE>(json.data()), WEBAUTHN_HASH_ALGORITHM_SHA_256};
}

std::wstring wide(std::string_view text) {
    const auto size = static_cast<int>(text.size());
    const int required = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), size, nullptr, 0);
    if (required <= 0) fail();
    std::wstring result(static_cast<std::size_t>(required), L'\0');
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), size, result.data(), required) != required) fail();
    return result;
}

void require_desktop() {
    DWORD session = 0;
    if (!ProcessIdToSessionId(GetCurrentProcessId(), &session) || session == 0
        || session != WTSGetActiveConsoleSessionId()) fail();
    HDESK desktop = OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS);
    if (!desktop) fail();
    CloseDesktop(desktop);
    BOOL available = FALSE;
    if (FAILED(WebAuthNIsUserVerifyingPlatformAuthenticatorAvailable(&available)) || !available) fail();
}

using Window = std::unique_ptr<std::remove_pointer_t<HWND>, decltype(&DestroyWindow)>;

Window review(const std::wstring& details, bool enrollment, bool multiple=false) {
    Window owner(CreateWindowExW(WS_EX_TOOLWINDOW, L"STATIC", L"Hot/Splice approval", WS_POPUP | WS_CAPTION,
        CW_USEDEFAULT, CW_USEDEFAULT, 360, 80, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr), DestroyWindow);
    if (!owner) fail();
    ShowWindow(owner.get(), SW_SHOWNORMAL);
    const auto title=enrollment ? L"Set up Hot/Splice approval" :
        (multiple ? L"Review all Hot/Splice fixes" : L"Review Hot/Splice picture fix");
    const int result = MessageBoxW(owner.get(),details.c_str(),title,MB_OKCANCEL | MB_DEFBUTTON2 | MB_ICONINFORMATION);
    if (result == IDCANCEL) throw OperationError{declined};
    if (result != IDOK) fail();
    return owner;
}

void require_result(HRESULT result) {
    if (result == HRESULT_FROM_WIN32(ERROR_CANCELLED) || result == NTE_USER_CANCELLED)
        throw OperationError{declined};
    if (FAILED(result)) fail();
}

bool valid_auth_data(std::span<const std::uint8_t> data) {
    const auto rp_hash = sha256(view(rp_name));
    return data.size() >= 37 && std::equal(rp_hash.begin(), rp_hash.end(), data.begin())
        && (data[32] & user_present_and_verified) == user_present_and_verified
        && (data[32] & 0x18) == 0; // Require a local, non-backup-eligible credential.
}

class Reader {
public:
    explicit Reader(std::span<const std::uint8_t> bytes) : bytes_(bytes) {}
    std::span<const std::uint8_t> take(std::size_t size) {
        if (bytes_.size() < size) fail();
        const auto head = bytes_.first(size);
        bytes_ = bytes_.subspan(size);
        return head;
    }
    std::uint8_t byte() { return take(1)[0]; }
    bool empty() const { return bytes_.empty(); }

private:
    std::span<const std::uint8_t> bytes_;
};

std::array<std::uint8_t, 64> cose_coordinates(Reader& cose) {
    if (cose.byte() != 0xa5) fail(); // ES256 COSE_Key with exactly five fields.
    std::array<std::uint8_t, 64> coordinates{};
    unsigned seen = 0;
    for (int index = 0; index < 5; ++index) {
        unsigned bit;
        const auto key = cose.byte();
        const auto value = cose.byte();
        switch (key) {
        case 1: if (value != 2) fail(); bit = 1; break;       // kty EC2
        case 3: if (value != 0x26) fail(); bit = 2; break;    // alg ES256
        case 0x20: if (value != 1) fail(); bit = 4; break;    // crv P-256
        case 0x21:
        case 0x22: {
            if (value != 0x58 || cose.byte() != 32) fail(); // x and y are 32-byte byte strings.
            const auto coordinate = cose.take(32);
            const bool y = key == 0x22;
            std::copy(coordinate.begin(), coordinate.end(), coordinates.begin() + (y ? 32 : 0));
            bit = y ? 16 : 8;
            break;
        }
        default: fail();
        }
        if (seen & bit) fail();
        seen |= bit;
    }
    return coordinates;
}

std::array<std::uint8_t, 64> raw_signature(std::span<const std::uint8_t> bytes) {
    Reader der(bytes);
    if (bytes.size() < 8 || bytes.size() > 72 || der.byte() != 0x30 || der.byte() != bytes.size() - 2) fail();
    std::array<std::uint8_t, 64> result{};
    for (std::size_t offset = 0; offset < result.size(); offset += 32) {
        if (der.byte() != 0x02) fail();
        auto number = der.take(der.byte());
        if (number.empty() || number.size() > 33 || number.front() & 0x80) fail();
        if (number.size() > 1 && !number.front()) {
            if (!(number[1] & 0x80)) fail();
            number = number.subspan(1);
        }
        if (number.size() > 32) fail();
        std::copy(number.begin(), number.end(), result.begin() + offset + 32 - number.size());
    }
    if (!der.empty()) fail();
    return result;
}

bool verify_es256(std::span<const std::uint8_t> coordinates, std::span<const std::uint8_t> auth_data,
                  std::span<const std::uint8_t> der, const std::string& json) {
    struct PublicKey {
        BCRYPT_ECCKEY_BLOB header{BCRYPT_ECDSA_PUBLIC_P256_MAGIC, 32};
        std::array<std::uint8_t, 64> coordinates{};
    } key;
    std::ranges::copy(coordinates, key.coordinates.begin());
    Bytes signed_data(auth_data.begin(), auth_data.end());
    const auto client_hash = sha256(view(json));
    signed_data.insert(signed_data.end(), client_hash.begin(), client_hash.end());
    auto hash = sha256(signed_data);
    auto signature = raw_signature(der);
    BCRYPT_ALG_HANDLE algorithm = nullptr;
    if (BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_ECDSA_P256_ALGORITHM, nullptr, 0) != 0) fail();
    BCRYPT_KEY_HANDLE public_key = nullptr;
    bool valid = false;
    if (BCryptImportKeyPair(algorithm, nullptr, BCRYPT_ECCPUBLIC_BLOB, &public_key,
                           reinterpret_cast<PUCHAR>(&key), sizeof(key), 0) == 0) {
        valid = BCryptVerifySignature(public_key, nullptr, hash.data(), static_cast<ULONG>(hash.size()),
                                      signature.data(), static_cast<ULONG>(signature.size()), 0) == 0;
        BCryptDestroyKey(public_key);
    }
    BCryptCloseAlgorithmProvider(algorithm, 0);
    return valid;
}

std::wstring enrollment_summary() {
    return L"Set up system approval for this Windows account. Windows Hello opens after you continue.";
}
} // namespace

Bytes enroll() {
    require_desktop();
    const auto owner = review(enrollment_summary(), true);
    std::array<std::uint8_t, 32> nonce{};
    if (BCryptGenRandom(nullptr, nonce.data(), static_cast<ULONG>(nonce.size()), BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0)
        fail();
    auto json = client_json("webauthn.create", nonce);
    auto client = client_data(json);
    const WEBAUTHN_RP_ENTITY_INFORMATION relying_party{1, rp, L"Hot/Splice", nullptr};
    const WEBAUTHN_USER_ENTITY_INFORMATION user{1, static_cast<DWORD>(nonce.size()), nonce.data(),
        L"Hot/Splice approval", nullptr, L"Hot/Splice approval"};
    WEBAUTHN_COSE_CREDENTIAL_PARAMETER algorithm{1, WEBAUTHN_CREDENTIAL_TYPE_PUBLIC_KEY, es256};
    const WEBAUTHN_COSE_CREDENTIAL_PARAMETERS algorithms{1, &algorithm};
    WEBAUTHN_AUTHENTICATOR_MAKE_CREDENTIAL_OPTIONS options{};
    options.dwVersion = WEBAUTHN_AUTHENTICATOR_MAKE_CREDENTIAL_OPTIONS_VERSION_1;
    options.dwTimeoutMilliseconds = timeout_ms;
    options.dwAuthenticatorAttachment = WEBAUTHN_AUTHENTICATOR_ATTACHMENT_PLATFORM;
    options.dwUserVerificationRequirement = WEBAUTHN_USER_VERIFICATION_REQUIRED;
    options.dwAttestationConveyancePreference = WEBAUTHN_ATTESTATION_CONVEYANCE_PREFERENCE_NONE;
    PWEBAUTHN_CREDENTIAL_ATTESTATION output = nullptr;
    const auto status = WebAuthNAuthenticatorMakeCredential(owner.get(), &relying_party, &user,
        &algorithms, &client, &options, &output);
    const std::unique_ptr<WEBAUTHN_CREDENTIAL_ATTESTATION, decltype(&WebAuthNFreeCredentialAttestation)>
        attestation(output, WebAuthNFreeCredentialAttestation);
    require_result(status);
    if (!attestation || !attestation->pbAuthenticatorData || !attestation->pbCredentialId
        || !attestation->cbCredentialId || attestation->cbCredentialId > 1024
        || attestation->cbAuthenticatorData > 4096) fail();
    if (attestation->dwVersion >= WEBAUTHN_CREDENTIAL_ATTESTATION_VERSION_3
        && attestation->dwUsedTransport && attestation->dwUsedTransport != WEBAUTHN_CTAP_TRANSPORT_INTERNAL) fail();
    const std::span auth_data(attestation->pbAuthenticatorData, attestation->cbAuthenticatorData);
    if (!valid_auth_data(auth_data) || !(auth_data[32] & 0x40)) fail();
    Reader cose(auth_data.subspan(37));
    cose.take(16); // Authenticator AAGUID.
    const auto high = cose.byte();
    const auto size = static_cast<std::size_t>(high) * 256 + cose.byte();
    const auto id = cose.take(size);
    if (!std::ranges::equal(id, std::span(attestation->pbCredentialId, attestation->cbCredentialId))) fail();
    const auto coordinates = cose_coordinates(cose);
    Bytes result(coordinates.begin(), coordinates.end());
    result.insert(result.end(), id.begin(), id.end());
    return result;
}

Bytes sign(std::string_view statement, std::string_view details, bool multiple,
           std::span<const std::uint8_t> enrollment) {
    require_desktop();
    if (enrollment.size() < 65 || enrollment.size() > 1088) fail();
    const auto owner = review(wide(details),false,multiple);
    auto json = client_json("webauthn.get", sha256(view(statement)));
    auto client = client_data(json);
    const auto id = enrollment.subspan(64);
    WEBAUTHN_CREDENTIAL credential{1, static_cast<DWORD>(id.size()), const_cast<PBYTE>(id.data()),
                                   WEBAUTHN_CREDENTIAL_TYPE_PUBLIC_KEY};
    WEBAUTHN_AUTHENTICATOR_GET_ASSERTION_OPTIONS options{};
    options.dwVersion = WEBAUTHN_AUTHENTICATOR_GET_ASSERTION_OPTIONS_VERSION_1;
    options.dwTimeoutMilliseconds = timeout_ms;
    options.dwAuthenticatorAttachment = WEBAUTHN_AUTHENTICATOR_ATTACHMENT_PLATFORM;
    options.dwUserVerificationRequirement = WEBAUTHN_USER_VERIFICATION_REQUIRED;
    options.CredentialList = {1, &credential};
    PWEBAUTHN_ASSERTION output = nullptr;
    const auto status = WebAuthNAuthenticatorGetAssertion(owner.get(), rp, &client, &options, &output);
    const std::unique_ptr<WEBAUTHN_ASSERTION, decltype(&WebAuthNFreeAssertion)> assertion(output, WebAuthNFreeAssertion);
    require_result(status);
    if (!assertion || !assertion->pbAuthenticatorData || !assertion->pbSignature
        || !assertion->Credential.pbId || assertion->Credential.cbId != id.size()
        || !std::ranges::equal(id, std::span(assertion->Credential.pbId, assertion->Credential.cbId))
        || assertion->cbAuthenticatorData != 37 || assertion->cbSignature > 72) fail();
    Bytes receipt(assertion->pbAuthenticatorData, assertion->pbAuthenticatorData + assertion->cbAuthenticatorData);
    receipt.insert(receipt.end(), assertion->pbSignature, assertion->pbSignature + assertion->cbSignature);
    if (!verify(statement, enrollment, receipt)) fail();
    return receipt;
}

bool verify(std::string_view statement, std::span<const std::uint8_t> enrollment,
            std::span<const std::uint8_t> receipt) {
    if (enrollment.size() < 65 || enrollment.size() > 1088 || receipt.size() < 45 || receipt.size() > 109) return false;
    const auto auth_data = receipt.first(37);
    if (!valid_auth_data(auth_data) || (auth_data[32] & 0xc0)) return false;
    return verify_es256(enrollment.first(64), auth_data, receipt.subspan(37),
                        client_json("webauthn.get", sha256(view(statement))));
}
} // namespace approval

#include "plana/launcher/ReleaseSignature.h"

#include <Windows.h>
#include <bcrypt.h>
#include <wincrypt.h>

#include <array>
#include <memory>
#include <string>
#include <vector>

#include "plana/core/Types.h"

namespace plana::launcher {

namespace {

constexpr usize Sha256Size = 32;

struct KeyDestroyer {
    void operator()(BCRYPT_KEY_HANDLE Key) const noexcept {
        BCryptDestroyKey(Key);
    }
};
using KeyHandle = std::unique_ptr<void, KeyDestroyer>;

// Empty when Text is not base64.
std::vector<UCHAR> DecodeBase64(const std::string& Text) {
    const auto TextSize = static_cast<DWORD>(Text.size());
    DWORD Size = 0;
    if (Text.empty() ||
        CryptStringToBinaryA(Text.data(), TextSize, CRYPT_STRING_BASE64, nullptr, &Size, nullptr, nullptr) == FALSE) {
        return {};
    }
    std::vector<UCHAR> Bytes(Size);
    if (CryptStringToBinaryA(Text.data(), TextSize, CRYPT_STRING_BASE64, Bytes.data(), &Size, nullptr, nullptr) ==
        FALSE) {
        return {};
    }
    return Bytes;
}

}  // namespace

bool IsSignatureValid(std::string_view Text, std::string_view Signature, std::string_view PublicKey) {
    std::vector<UCHAR> KeyBlob = DecodeBase64(std::string(PublicKey));
    std::vector<UCHAR> SignatureBytes = DecodeBase64(std::string(Signature));
    std::vector<UCHAR> Signed(Text.begin(), Text.end());
    if (KeyBlob.empty() || SignatureBytes.empty() || Signed.empty()) {
        return false;
    }
    BCRYPT_KEY_HANDLE ImportedKey = nullptr;
    if (!BCRYPT_SUCCESS(BCryptImportKeyPair(
            BCRYPT_ECDSA_P256_ALG_HANDLE,
            nullptr,
            BCRYPT_ECCPUBLIC_BLOB,
            &ImportedKey,
            KeyBlob.data(),
            static_cast<ULONG>(KeyBlob.size()),
            0
        ))) {
        return false;
    }
    const KeyHandle Key(ImportedKey);
    std::array<UCHAR, Sha256Size> Hash{};
    if (!BCRYPT_SUCCESS(BCryptHash(
            BCRYPT_SHA256_ALG_HANDLE,
            nullptr,
            0,
            Signed.data(),
            static_cast<ULONG>(Signed.size()),
            Hash.data(),
            static_cast<ULONG>(Hash.size())
        ))) {
        return false;
    }
    return BCRYPT_SUCCESS(BCryptVerifySignature(
        Key.get(),
        nullptr,
        Hash.data(),
        static_cast<ULONG>(Hash.size()),
        SignatureBytes.data(),
        static_cast<ULONG>(SignatureBytes.size()),
        0
    ));
}

}  // namespace plana::launcher

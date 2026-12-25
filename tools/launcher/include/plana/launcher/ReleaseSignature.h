#pragma once

#include <string_view>

namespace plana::launcher {

// Whether the key that belongs to PublicKey signed exactly this text: ECDSA P-256 over its SHA-256, checked by Windows.
// Signature is base64 of r and s, PublicKey base64 of a BCRYPT_ECCPUBLIC_BLOB, both as scripts/release writes them.
[[nodiscard]] bool IsSignatureValid(std::string_view Text, std::string_view Signature, std::string_view PublicKey);

}  // namespace plana::launcher

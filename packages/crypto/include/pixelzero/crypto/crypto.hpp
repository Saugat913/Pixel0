#pragma once

#include "pixelzero/foundation/status.hpp"

#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace pixelzero::crypto {

using Sha256Digest = std::array<uint8_t, 32>;
using Key256       = std::array<uint8_t, 32>;
using Nonce96      = std::array<uint8_t, 12>;
using AuthTag128   = std::array<uint8_t, 16>;

// FIPS 180-4 SHA-256
Sha256Digest sha256(std::span<const uint8_t> data);
std::string to_hex(std::span<const uint8_t> data);

// RFC 2104 HMAC-SHA256
Sha256Digest hmac_sha256(std::span<const uint8_t> key, std::span<const uint8_t> message);

// RFC 5869 HKDF-SHA256
std::vector<uint8_t> hkdf_sha256(std::span<const uint8_t> ikm,
                                 std::span<const uint8_t> salt,
                                 std::span<const uint8_t> info,
                                 size_t length);

// RFC 2898 PBKDF2-HMAC-SHA256
std::vector<uint8_t> pbkdf2_hmac_sha256(std::span<const uint8_t> password,
                                        std::span<const uint8_t> salt,
                                        uint32_t iterations,
                                        size_t dk_len);

// CSPRNG bytes
std::vector<uint8_t> random_bytes(size_t count);

struct AeadCiphertext {
    std::vector<uint8_t> ciphertext;
    AuthTag128 tag{};
};

// ChaCha20 + HMAC-SHA256-128 AEAD (authenticated encryption with associated data)
AeadCiphertext aead_encrypt(const Key256& key, const Nonce96& nonce,
                            std::span<const uint8_t> plaintext,
                            std::span<const uint8_t> aad = {});

Result<std::vector<uint8_t>> aead_decrypt(const Key256& key, const Nonce96& nonce,
                                          std::span<const uint8_t> ciphertext,
                                          const AuthTag128& tag,
                                          std::span<const uint8_t> aad = {});

} // namespace pixelzero::crypto

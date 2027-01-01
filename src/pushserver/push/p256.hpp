// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#pragma once

#include <pushserver/utils/error.hpp>

#include <openssl/evp.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <span>

namespace QuikPush
{

// NIST P-256, the curve of Web Push encryption (RFC 8291) and of VAPID (RFC 8292)
constexpr size_t P256_PRIVATE_KEY_BYTES = 32;
constexpr size_t P256_PUBLIC_KEY_BYTES = 65; // 0x04, then the two coordinates of 32 bytes each (X9.62 uncompressed)

/**
 * @brief A public point in the uncompressed form.
 */
using P256PublicKey = std::array<uint8_t, P256_PUBLIC_KEY_BYTES>;

/**
 * @brief An OpenSSL key that is freed with its owner; OpenSSL erases its private part then.
 */
using EvpKey = std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)>;

/**
 * @brief Loads a public key, which may come from anyone.
 * @param point The point in the uncompressed form; other forms are refused, and so are points off the curve.
 * @return The key, or an Error.
 */
[[nodiscard]] std::expected<EvpKey, Error> LoadP256PublicKey(std::span<const uint8_t> point);

/**
 * @brief Loads a private key and derives its public key.
 * @param scalar The private number, big-endian; it must be 32 bytes, over 0 and under the order of the curve.
 * @return The key pair, or an Error that does not quote the input.
 */
[[nodiscard]] std::expected<EvpKey, Error> LoadP256PrivateKey(std::span<const uint8_t> scalar);

/**
 * @brief Creates a new random key pair.
 */
[[nodiscard]] std::expected<EvpKey, Error> GenerateP256Key();

/**
 * @brief The public point of a P-256 key.
 */
[[nodiscard]] std::expected<P256PublicKey, Error> GetP256PublicKey(const EVP_PKEY* key);

} // namespace QuikPush

// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>

namespace QuikPush
{

/**
 * @brief Overwrites a secret in a way the compiler cannot remove, then empties the string.
 */
void SecureZero(std::string& secret);

/**
 * @brief Overwrites secret bytes in a way the compiler cannot remove.
 */
void SecureZero(std::span<uint8_t> secret);

/**
 * @brief A secret of a fixed size, such as a key, which is overwritten when it goes out of scope.
 */
template <size_t Size>
struct SecretBytes final
{
    SecretBytes() = default;
    ~SecretBytes() { SecureZero(Bytes); }

    SecretBytes(const SecretBytes&) = delete;
    SecretBytes& operator=(const SecretBytes&) = delete;
    SecretBytes(SecretBytes&&) = delete;
    SecretBytes& operator=(SecretBytes&&) = delete;

    std::array<uint8_t, Size> Bytes{};
};

/**
 * @brief Compares two secrets in a time that does not depend on where, or whether, they differ.
 * @return True when both hold the same bytes; false when they differ or hashing fails.
 */
[[nodiscard]] bool SecretsEqual(std::string_view left, std::string_view right);

/**
 * @brief Whether a token is safe to put in an HTTP header or a database key.
 * @return True for 1 to maxLength visible ASCII characters without spaces. This rules out header injection and NUL.
 */
[[nodiscard]] bool IsWellFormedToken(std::string_view token, size_t maxLength);

} // namespace QuikPush

// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#pragma once

#include <openssl/evp.h>

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace QuikPush::Tests
{

/**
 * @brief A generated RSA service account key in a temporary PEM file, which is deleted with the object.
 */
class SigningKey final
{
public:
    SigningKey();
    ~SigningKey();

    SigningKey(const SigningKey&) = delete;
    SigningKey& operator=(const SigningKey&) = delete;
    SigningKey(SigningKey&&) = delete;
    SigningKey& operator=(SigningKey&&) = delete;

    [[nodiscard]] const std::filesystem::path& Path() const;

    /**
     * @brief Checks an RS256 signature with the key's public half.
     */
    [[nodiscard]] bool Verify(const std::string& signedText, const std::vector<uint8_t>& signature) const;

private:
    std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)> m_Key;
    std::filesystem::path m_Path;
};

/**
 * @brief The key all tests share, because generating one takes a while.
 */
[[nodiscard]] const SigningKey& SharedSigningKey();

} // namespace QuikPush::Tests

// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#include <pushserver/utils/secret.hpp>

#include <openssl/crypto.h>
#include <openssl/evp.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>

namespace QuikPush
{

void SecureZero(std::string& secret)
{
    OPENSSL_cleanse(secret.data(), secret.size());
    secret.clear();
}

void SecureZero(std::span<uint8_t> secret)
{
    OPENSSL_cleanse(secret.data(), secret.size());
}

bool SecretsEqual(std::string_view left, std::string_view right)
{
    // Comparing digests keeps the length of the expected secret from showing in the timing as well
    std::array<unsigned char, EVP_MAX_MD_SIZE> leftDigest{};
    std::array<unsigned char, EVP_MAX_MD_SIZE> rightDigest{};
    unsigned int leftLength = 0;
    unsigned int rightLength = 0;
    const bool leftHashed = EVP_Digest(left.data(), left.size(), leftDigest.data(), &leftLength, EVP_sha256(), nullptr) == 1;
    const bool rightHashed = EVP_Digest(right.data(), right.size(), rightDigest.data(), &rightLength, EVP_sha256(), nullptr) == 1;
    if (!leftHashed || !rightHashed || leftLength != rightLength)
    {
        return false;
    }

    return CRYPTO_memcmp(leftDigest.data(), rightDigest.data(), leftLength) == 0;
}

bool IsWellFormedToken(std::string_view token, size_t maxLength)
{
    if (token.empty() || token.size() > maxLength)
    {
        return false;
    }

    return std::ranges::all_of(token, [](char character) { return character > ' ' && character <= '~'; });
}

} // namespace QuikPush

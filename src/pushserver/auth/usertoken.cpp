// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#include <pushserver/auth/usertoken.hpp>

#include <pushserver/utils/base64.hpp>

#include <openssl/evp.h>
#include <openssl/rand.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <optional>
#include <string>
#include <string_view>

namespace QuikPush
{

namespace
{

constexpr std::string_view TOKEN_PREFIX = "token_";
constexpr size_t RANDOM_BYTES = 32;
constexpr size_t ENCODED_RANDOM_LENGTH = 43; // 32 bytes in unpadded Base64
constexpr size_t SHA256_BYTES = 32;

bool IsBase64UrlCharacter(char character)
{
    const bool isLetter = (character >= 'A' && character <= 'Z') || (character >= 'a' && character <= 'z');
    const bool isDigit = character >= '0' && character <= '9';
    return isLetter || isDigit || character == '-' || character == '_';
}

} // namespace

std::optional<std::string> GenerateUserToken()
{
    std::array<uint8_t, RANDOM_BYTES> random{};
    if (RAND_bytes(random.data(), static_cast<int>(random.size())) != 1)
    {
        return std::nullopt;
    }

    return std::string(TOKEN_PREFIX) + EncodeBase64Url(random);
}

bool IsUserToken(std::string_view text)
{
    if (text.size() != TOKEN_PREFIX.size() + ENCODED_RANDOM_LENGTH || !text.starts_with(TOKEN_PREFIX))
    {
        return false;
    }

    return std::ranges::all_of(text.substr(TOKEN_PREFIX.size()), IsBase64UrlCharacter);
}

std::optional<std::string> HashUserToken(std::string_view token)
{
    std::array<unsigned char, EVP_MAX_MD_SIZE> digest{};
    unsigned int digestLength = 0;
    if (EVP_Digest(token.data(), token.size(), digest.data(), &digestLength, EVP_sha256(), nullptr) != 1 || digestLength != SHA256_BYTES)
    {
        return std::nullopt;
    }

    std::string hash;
    hash.reserve(SHA256_BYTES * 2);
    for (size_t i = 0; i < SHA256_BYTES; ++i)
    {
        hash += std::format("{:02x}", digest.at(i));
    }

    return hash;
}

bool IsUserTokenHash(std::string_view text)
{
    return text.size() == SHA256_BYTES * 2 && std::ranges::all_of(text, [](char character) { return (character >= '0' && character <= '9') || (character >= 'a' && character <= 'f'); });
}

} // namespace QuikPush

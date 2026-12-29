// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#include <pushserver/auth/usertoken.hpp>

#include <fmt/format.h>
#include <openssl/evp.h>
#include <openssl/rand.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace QuikPush
{

namespace
{

constexpr std::string_view TOKEN_PREFIX = "qkp_";
constexpr std::string_view ALPHABET = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789";
constexpr size_t RANDOM_LENGTH = 43; // 256 random bits, as many as the SHA-256 that is stored
constexpr size_t TOKEN_LENGTH = TOKEN_PREFIX.size() + RANDOM_LENGTH;
constexpr size_t BYTE_VALUES = 256;
constexpr size_t USABLE_BYTE_VALUES = BYTE_VALUES - (BYTE_VALUES % ALPHABET.size()); // higher bytes would favor the first characters
constexpr size_t SHA256_BYTES = 32;

bool IsLetterOrDigit(char character)
{
    return ALPHABET.contains(character);
}

} // namespace

std::optional<std::string> GenerateUserToken()
{
    std::string token(TOKEN_PREFIX);
    token.reserve(TOKEN_LENGTH);
    while (token.size() < TOKEN_LENGTH)
    {
        std::array<uint8_t, RANDOM_LENGTH> random{};
        if (RAND_bytes(random.data(), static_cast<int>(random.size())) != 1)
        {
            return std::nullopt;
        }

        for (const uint8_t byte : random)
        {
            if (byte < USABLE_BYTE_VALUES && token.size() < TOKEN_LENGTH)
            {
                token.push_back(ALPHABET[byte % ALPHABET.size()]);
            }
        }
    }

    return token;
}

bool IsUserToken(std::string_view text)
{
    if (text.size() != TOKEN_LENGTH || !text.starts_with(TOKEN_PREFIX))
    {
        return false;
    }

    return std::ranges::all_of(text.substr(TOKEN_PREFIX.size()), IsLetterOrDigit);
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
        hash += fmt::format("{:02x}", digest.at(i));
    }

    return hash;
}

bool IsUserTokenHash(std::string_view text)
{
    return text.size() == SHA256_BYTES * 2 && std::ranges::all_of(text, [](char character) { return (character >= '0' && character <= '9') || (character >= 'a' && character <= 'f'); });
}

} // namespace QuikPush

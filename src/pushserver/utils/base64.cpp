// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#include <pushserver/utils/base64.hpp>

#include <stdint.h>

#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace QuikPush
{

namespace
{

constexpr std::string_view ALPHABET = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
constexpr uint32_t BITS_PER_CHARACTER = 6;
constexpr uint32_t CHARACTER_MASK = 0x3F;

} // namespace

std::string EncodeBase64Url(std::span<const uint8_t> data)
{
    std::string encoded;
    encoded.reserve((data.size() * 4 + 2) / 3);

    uint32_t buffer = 0;
    uint32_t bufferedBits = 0;
    for (const uint8_t byte : data)
    {
        buffer = (buffer << static_cast<uint8_t>(8)) | byte;
        bufferedBits += 8;
        while (bufferedBits >= BITS_PER_CHARACTER)
        {
            bufferedBits -= BITS_PER_CHARACTER;
            encoded.push_back(ALPHABET[(buffer >> bufferedBits) & CHARACTER_MASK]);
        }
    }

    if (bufferedBits > 0)
    {
        encoded.push_back(ALPHABET[(buffer << (BITS_PER_CHARACTER - bufferedBits)) & CHARACTER_MASK]);
    }

    return encoded;
}

std::string EncodeBase64Url(std::string_view data)
{
    const uint8_t* const bytes = reinterpret_cast<const uint8_t*>(data.data()); // the same bytes, read as unsigned
    return EncodeBase64Url(std::span<const uint8_t>(bytes, data.size()));
}

std::optional<std::vector<uint8_t>> DecodeBase64Url(std::string_view encoded)
{
    const size_t unpaddedLength = encoded.find_last_not_of('=') + 1; // 0 when there is nothing but padding
    const std::string_view text = encoded.substr(0, unpaddedLength);
    const size_t padding = encoded.size() - unpaddedLength;

    // Four characters hold three bytes, so a single character left over cannot hold one
    const size_t remainder = text.size() % 4;
    if (remainder == 1 || (padding != 0 && (remainder == 0 || padding != 4 - remainder)))
    {
        return std::nullopt;
    }

    std::vector<uint8_t> decoded;
    decoded.reserve(text.size() * 3 / 4);

    uint32_t buffer = 0;
    uint32_t bufferedBits = 0;
    for (const char character : text)
    {
        const size_t value = ALPHABET.find(character);
        if (value == std::string_view::npos)
        {
            return std::nullopt;
        }

        buffer = (buffer << BITS_PER_CHARACTER) | static_cast<uint32_t>(value);
        bufferedBits += BITS_PER_CHARACTER;
        if (bufferedBits >= 8)
        {
            bufferedBits -= 8;
            decoded.push_back(static_cast<uint8_t>(buffer >> bufferedBits));
        }
    }

    // Bits that no byte uses must be zero, or several texts would decode to the same bytes
    if ((buffer & ((1U << bufferedBits) - 1U)) != 0)
    {
        return std::nullopt;
    }

    return decoded;
}

} // namespace QuikPush

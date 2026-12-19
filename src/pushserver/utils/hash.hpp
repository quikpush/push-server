// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#pragma once

#include <stduuid/uuid.h>

namespace QuikPush
{
constexpr uint64_t FNV1A_BASIS_64 = 14695981039346656037ull;
constexpr uint64_t FNV1A_PRIME_64 = 1099511628211ull;

uuids::uuid CreateNewUuid();
std::string GetExecutablePath();

constexpr uint32_t Fnv1a32(std::string_view s)
{
    uint32_t hash = 2166136261u;
    for (const char c : s)
    {
        hash ^= static_cast<uint8_t>(c);
        hash *= 16777619u;
    }
    return hash;
}

constexpr uint64_t Fnv1a64(const char* const str, uint64_t hash = FNV1A_BASIS_64) noexcept
{
    return (*str == '\0') ? hash : Fnv1a64(str + 1, (hash ^ static_cast<uint64_t>(*str)) * FNV1A_PRIME_64);
}

constexpr uint64_t Fnv1a64(std::string_view str) noexcept
{
    uint64_t hash = FNV1A_BASIS_64;
    for (const char c : str)
    {
        hash ^= static_cast<uint64_t>(static_cast<uint8_t>(c));
        hash *= FNV1A_PRIME_64;
    }
    return hash;
}

inline uint64_t Fnv1a64(const std::string& str) noexcept
{
    return Fnv1a64(std::string_view(str));
}
} // namespace QuikPush

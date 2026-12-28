// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#include <pushserver/push/devicetokenhash.hpp>

#include <fmt/format.h>
#include <openssl/evp.h>

#include <array>
#include <cstddef>
#include <string>

namespace QuikPush
{

namespace
{

constexpr size_t HASH_PREFIX_BYTES = 4;

} // namespace

std::string HashDeviceToken(const std::string& deviceToken)
{
    std::array<unsigned char, EVP_MAX_MD_SIZE> digest{};
    unsigned int digestLength = 0;
    if (EVP_Digest(deviceToken.data(), deviceToken.size(), digest.data(), &digestLength, EVP_sha256(), nullptr) != 1 || digestLength < HASH_PREFIX_BYTES)
    {
        return std::string();
    }

    std::string hash;
    for (size_t i = 0; i < HASH_PREFIX_BYTES; ++i)
    {
        hash += fmt::format("{:02x}", digest.at(i));
    }

    return hash;
}

} // namespace QuikPush

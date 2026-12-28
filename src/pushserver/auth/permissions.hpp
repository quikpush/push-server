// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#pragma once

#include <cstdint>
#include <string_view>
#include <utility>

namespace QuikPush
{

/**
 * @brief What a user token may do, one bit each. The values are stored in the database, so they must not change.
 */
enum class TokenPermission : uint16_t
{
    ReadAccount = 0x1,
    WriteAccount = 0x2,
    SendMessages = 0x4
};

/**
 * @brief Every bit that TokenPermission defines.
 */
constexpr uint16_t DEFINED_TOKEN_PERMISSIONS = static_cast<uint16_t>(std::to_underlying(TokenPermission::ReadAccount) | std::to_underlying(TokenPermission::WriteAccount) | std::to_underlying(TokenPermission::SendMessages));

/**
 * @brief The name of a permission, as error messages and the documentation spell it.
 */
[[nodiscard]] constexpr std::string_view PermissionName(TokenPermission permission)
{
    switch (permission)
    {
    case TokenPermission::ReadAccount:
        return "ReadAccount";
    case TokenPermission::WriteAccount:
        return "WriteAccount";
    case TokenPermission::SendMessages:
        return "SendMessages";
    }

    return "unknown";
}

} // namespace QuikPush

// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#pragma once

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>

namespace QuikPush
{

/**
 * @brief What a user chooses about a new token.
 */
struct NewUserToken
{
    std::string Name;
    std::optional<std::string> Description{};
    std::optional<std::chrono::system_clock::time_point> ExpiresAt{}; // never expires when empty
    uint16_t Permissions = 0;
};

} // namespace QuikPush

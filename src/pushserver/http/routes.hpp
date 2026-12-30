// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#pragma once

#include <pushserver/auth/permissions.hpp>

#include <array>
#include <cstddef>
#include <optional>
#include <string_view>
#include <utility>

namespace QuikPush
{

/**
 * @brief Names an authenticated route. The values index ROUTE_TABLE.
 */
enum class Route : size_t
{
    ListDevices,
    Subscribe,
    Unsubscribe,
    Send,
    GetTokens,
    CreateToken,
    DeleteToken,
    GetUsage,
    DeleteAccount,
    Logout,
    Validate
};

/**
 * @brief How many routes Route names; a route added after Validate must be counted here.
 */
constexpr size_t ROUTE_COUNT = std::to_underlying(Route::Validate) + 1;

/**
 * @brief What an authenticated route asks of its caller.
 */
struct RouteRule
{
    Route Id = Route::ListDevices;
    std::string_view Name;                     // a fixed template, never the path of a request
    std::optional<TokenPermission> Permission = std::nullopt; // the bit that a key needs; empty for a route that takes sessions only
    bool AcceptsKeys = false;
    bool EnforcesMonthlyCalls = false; // whether the monthly call quota refuses the route when server.enforce_monthly_calls is on
};

// clang-format off: it would join the opening braces of the table to the line above.
/**
 * @brief Every authenticated route, in the order of Route. The other routes are not listed.
 */
constexpr std::array<RouteRule, ROUTE_COUNT> ROUTE_TABLE
{ {
    { .Id = Route::ListDevices, .Name = "GET /v1/devices", .Permission = TokenPermission::ReadAccount, .AcceptsKeys = true },
    { .Id = Route::Subscribe, .Name = "PUT /v1/devices", .Permission = TokenPermission::WriteAccount, .AcceptsKeys = true },
    { .Id = Route::Unsubscribe, .Name = "DELETE /v1/devices", .Permission = TokenPermission::WriteAccount, .AcceptsKeys = true },
    { .Id = Route::Send, .Name = "POST /v1/users/{user-id}/messages", .Permission = TokenPermission::SendMessages, .AcceptsKeys = true, .EnforcesMonthlyCalls = true },
    { .Id = Route::GetTokens, .Name = "GET /v1/auth/tokens", .Permission = TokenPermission::ReadAccount, .AcceptsKeys = true },
    { .Id = Route::CreateToken, .Name = "POST /v1/auth/tokens", .Permission = TokenPermission::WriteAccount, .AcceptsKeys = true },
    { .Id = Route::DeleteToken, .Name = "DELETE /v1/auth/tokens/{token-id}", .Permission = TokenPermission::WriteAccount, .AcceptsKeys = true },
    { .Id = Route::GetUsage, .Name = "GET /v1/users/me/usage", .Permission = TokenPermission::ReadAccount, .AcceptsKeys = true },
    { .Id = Route::DeleteAccount, .Name = "DELETE /v1/users/me", .Permission = TokenPermission::WriteAccount, .AcceptsKeys = true },
    { .Id = Route::Logout, .Name = "POST /v1/auth/logout" },
    { .Id = Route::Validate, .Name = "POST /v1/auth/validate" },
} };
// clang-format on

/**
 * @brief Whether every entry sits at the index of its route, has a name of its own and takes keys only with a permission.
 */
[[nodiscard]] consteval bool IsRouteTableValid()
{
    for (size_t i = 0; i < ROUTE_TABLE.size(); ++i)
    {
        const RouteRule& rule = ROUTE_TABLE.at(i);
        if (std::to_underlying(rule.Id) != i || rule.Name.empty() || rule.AcceptsKeys != rule.Permission.has_value())
        {
            return false;
        }

        for (size_t j = 0; j < i; ++j)
        {
            if (ROUTE_TABLE.at(j).Name == rule.Name)
            {
                return false;
            }
        }
    }

    return true;
}

static_assert(IsRouteTableValid(), "ROUTE_TABLE has a missing or wrong entry");

[[nodiscard]] constexpr const RouteRule& RulesOf(Route route)
{
    return ROUTE_TABLE.at(std::to_underlying(route));
}

} // namespace QuikPush

// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#include <pushserver/auth/permissions.hpp>
#include <pushserver/http/routes.hpp>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <optional>
#include <set>
#include <string_view>

namespace
{

using QuikPush::Route;
using QuikPush::TokenPermission;

struct ExpectedRoute final
{
    Route Id;
    std::string_view Name;
    std::optional<TokenPermission> Permission;
    bool AcceptsKeys;
    bool EnforcesMonthlyCalls;
};

constexpr std::array<ExpectedRoute, 11> EXPECTED_ROUTES{ {
    { .Id = Route::ListDevices, .Name = "GET /v1/devices", .Permission = TokenPermission::ReadAccount, .AcceptsKeys = true, .EnforcesMonthlyCalls = false },
    { .Id = Route::Subscribe, .Name = "PUT /v1/devices", .Permission = TokenPermission::WriteAccount, .AcceptsKeys = true, .EnforcesMonthlyCalls = false },
    { .Id = Route::Unsubscribe, .Name = "DELETE /v1/devices", .Permission = TokenPermission::WriteAccount, .AcceptsKeys = true, .EnforcesMonthlyCalls = false },
    { .Id = Route::Send, .Name = "POST /v1/users/{user-id}/messages", .Permission = TokenPermission::SendMessages, .AcceptsKeys = true, .EnforcesMonthlyCalls = true },
    { .Id = Route::GetTokens, .Name = "GET /v1/auth/tokens", .Permission = TokenPermission::ReadAccount, .AcceptsKeys = true, .EnforcesMonthlyCalls = false },
    { .Id = Route::CreateToken, .Name = "POST /v1/auth/tokens", .Permission = TokenPermission::WriteAccount, .AcceptsKeys = true, .EnforcesMonthlyCalls = false },
    { .Id = Route::DeleteToken, .Name = "DELETE /v1/auth/tokens/{token-id}", .Permission = TokenPermission::WriteAccount, .AcceptsKeys = true, .EnforcesMonthlyCalls = false },
    { .Id = Route::GetUsage, .Name = "GET /v1/users/me/usage", .Permission = TokenPermission::ReadAccount, .AcceptsKeys = true, .EnforcesMonthlyCalls = false },
    { .Id = Route::DeleteAccount, .Name = "DELETE /v1/users/me", .Permission = TokenPermission::WriteAccount, .AcceptsKeys = true, .EnforcesMonthlyCalls = false },
    { .Id = Route::Logout, .Name = "POST /v1/auth/logout", .Permission = std::nullopt, .AcceptsKeys = false, .EnforcesMonthlyCalls = false },
    { .Id = Route::Validate, .Name = "POST /v1/auth/validate", .Permission = std::nullopt, .AcceptsKeys = false, .EnforcesMonthlyCalls = false },
} };

} // namespace

TEST_CASE("The route table holds the rules of every authenticated route", "[routes]")
{
    REQUIRE(QuikPush::ROUTE_TABLE.size() == EXPECTED_ROUTES.size());

    for (const ExpectedRoute& expected : EXPECTED_ROUTES)
    {
        const QuikPush::RouteRule& rules = QuikPush::RulesOf(expected.Id);
        CAPTURE(expected.Name);
        CHECK(rules.Id == expected.Id);
        CHECK(rules.Name == expected.Name);
        CHECK(rules.Permission == expected.Permission);
        CHECK(rules.AcceptsKeys == expected.AcceptsKeys);
        CHECK(rules.EnforcesMonthlyCalls == expected.EnforcesMonthlyCalls);
    }
}

TEST_CASE("The route names are unique", "[routes]")
{
    std::set<std::string_view> names;
    for (const QuikPush::RouteRule& rules : QuikPush::ROUTE_TABLE)
    {
        CHECK(names.insert(rules.Name).second);
    }
}

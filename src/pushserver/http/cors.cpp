// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#include <pushserver/http/cors.hpp>

#include <drogon/HttpRequest.h>
#include <drogon/HttpResponse.h>
#include <drogon/HttpTypes.h>

#include <algorithm>
#include <array>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace QuikPush
{

namespace
{

struct CorsRoute final
{
    std::string_view Path;
    std::string_view Method;
};

// Only what a website needs. Devices (except GET) are left out on purpose.
constexpr std::array<CorsRoute, 9> CORS_ROUTES{ {
    { .Path = "/v1/devices", .Method = "GET" },
    { .Path = "/v1/auth/login", .Method = "POST" },
    { .Path = "/v1/auth/logout", .Method = "POST" },
    { .Path = "/v1/auth/register", .Method = "POST" },
    { .Path = "/v1/auth/validate", .Method = "POST" },
    { .Path = "/v1/auth/tokens", .Method = "GET" },
    { .Path = "/v1/auth/tokens", .Method = "POST" },
    { .Path = "/v1/users/me", .Method = "DELETE" },
    { .Path = "/v1/users/me/usage", .Method = "GET" },
} };

// Its path holds a user id, so it cannot be looked up in the list above
constexpr CorsRoute MESSAGES_ROUTE{ .Path = "/v1/users/{user-id}/messages", .Method = "POST" };
constexpr CorsRoute DELETE_TOKEN_ROUTE{ .Path = "/v1/auth/tokens/{token-id}", .Method = "DELETE" };

bool IsMessagesPath(std::string_view path)
{
    constexpr std::string_view prefix = "/v1/users/";
    constexpr std::string_view suffix = "/messages";
    if (path.size() <= prefix.size() + suffix.size() || !path.starts_with(prefix) || !path.ends_with(suffix))
    {
        return false;
    }

    const std::string_view userId = path.substr(prefix.size(), path.size() - prefix.size() - suffix.size());
    return !userId.contains('/');
}

bool IsDeleteTokenPath(std::string_view path)
{
    constexpr std::string_view prefix = "/v1/auth/tokens/";
    return path.substr(0, prefix.size()) == prefix && path.size() > prefix.size();
}

const CorsRoute* FindRoute(std::string_view path)
{
    if (IsMessagesPath(path))
    {
        return &MESSAGES_ROUTE;
    }
    else if (IsDeleteTokenPath(path))
    {
        return &DELETE_TOKEN_ROUTE;
    }

    const decltype(CORS_ROUTES)::const_iterator route = std::ranges::find(CORS_ROUTES, path, &CorsRoute::Path);
    return route == CORS_ROUTES.end() ? nullptr : &*route;
}

} // namespace

CorsPolicy::CorsPolicy(std::vector<std::string> allowedOrigins)
    : m_AllowedOrigins(std::move(allowedOrigins))
{
}

drogon::HttpResponsePtr CorsPolicy::AnswerPreflight(const drogon::HttpRequestPtr& request) const
{
    if (request->method() != drogon::Options)
    {
        return nullptr;
    }

    const CorsRoute* const route = FindRoute(request->path());
    if (route == nullptr || !IsAllowed(request->getHeader("origin")))
    {
        return nullptr;
    }

    drogon::HttpResponsePtr response = drogon::HttpResponse::newHttpResponse();
    response->setStatusCode(drogon::k204NoContent);
    response->addHeader("Access-Control-Allow-Methods", std::string{ route->Method });
    response->addHeader("Access-Control-Allow-Headers", "Authorization, Content-Type");
    response->addHeader("Access-Control-Max-Age", "600");
    AddHeaders(request, response);
    return response;
}

void CorsPolicy::AddHeaders(const drogon::HttpRequestPtr& request, const drogon::HttpResponsePtr& response) const
{
    if (m_AllowedOrigins.empty() || FindRoute(request->path()) == nullptr)
    {
        return;
    }

    // The answer depends on the origin, so a cache must not give it to another website
    response->addHeader("Vary", "Origin");
    const std::string& origin = request->getHeader("origin");
    if (IsAllowed(origin))
    {
        response->addHeader("Access-Control-Allow-Origin", origin);
        // A preflight has no answer to read, so only the request itself lets the website see these
        if (request->method() != drogon::Options)
        {
            response->addHeader("Access-Control-Expose-Headers", "X-RateLimit-Limit, X-RateLimit-Remaining, X-RateLimit-Reset, Retry-After");
        }
    }
}

bool CorsPolicy::IsAllowed(const std::string& origin) const
{
    return std::ranges::find(m_AllowedOrigins, origin) != m_AllowedOrigins.end();
}

} // namespace QuikPush

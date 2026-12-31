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

// Only what a website needs, one entry for each method of a path
constexpr std::array<CorsRoute, 13> CORS_ROUTES{ {
    { .Path = "/v1/devices", .Method = "GET" },
    { .Path = "/v1/devices", .Method = "PUT" },
    { .Path = "/v1/devices", .Method = "DELETE" },
    { .Path = "/v1/auth/login", .Method = "POST" },
    { .Path = "/v1/auth/logout", .Method = "POST" },
    { .Path = "/v1/auth/register", .Method = "POST" },
    { .Path = "/v1/auth/validate", .Method = "POST" },
    { .Path = "/v1/auth/tokens", .Method = "GET" },
    { .Path = "/v1/auth/tokens", .Method = "POST" },
    { .Path = "/v1/messages", .Method = "POST" },
    { .Path = "/v1/users/me", .Method = "DELETE" },
    { .Path = "/v1/users/me/usage", .Method = "GET" },
    { .Path = "/v1/vapid/public-key", .Method = "GET" },
} };

// Its path holds a token id, so it cannot be looked up in the list above
constexpr CorsRoute DELETE_TOKEN_ROUTE{ .Path = "/v1/auth/tokens/{token-id}", .Method = "DELETE" };

bool IsDeleteTokenPath(std::string_view path)
{
    constexpr std::string_view prefix = "/v1/auth/tokens/";
    return path.substr(0, prefix.size()) == prefix && path.size() > prefix.size();
}

// The methods that a website may use on a path, as Access-Control-Allow-Methods lists them; empty for any other path
std::string ListMethods(std::string_view path)
{
    if (IsDeleteTokenPath(path))
    {
        return std::string(DELETE_TOKEN_ROUTE.Method);
    }

    std::string methods;
    for (const CorsRoute& route : CORS_ROUTES)
    {
        if (route.Path != path)
        {
            continue;
        }

        if (!methods.empty())
        {
            methods.append(", ");
        }
        methods.append(route.Method);
    }
    return methods;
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

    const std::string methods = ListMethods(request->path());
    if (methods.empty() || !IsAllowed(request->getHeader("origin")))
    {
        return nullptr;
    }

    drogon::HttpResponsePtr response = drogon::HttpResponse::newHttpResponse();
    response->setStatusCode(drogon::k204NoContent);
    response->addHeader("Access-Control-Allow-Methods", methods);
    response->addHeader("Access-Control-Allow-Headers", "Authorization, Content-Type");
    response->addHeader("Access-Control-Max-Age", "600");
    AddHeaders(request, response);
    return response;
}

void CorsPolicy::AddHeaders(const drogon::HttpRequestPtr& request, const drogon::HttpResponsePtr& response) const
{
    if (m_AllowedOrigins.empty() || ListMethods(request->path()).empty())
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

// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#pragma once

#include <drogon/HttpRequest.h>
#include <drogon/HttpResponse.h>

#include <string>
#include <vector>

namespace QuikPush
{

/**
 * @brief Lets the configured websites call the account, device and messages endpoints from a browser. Cookies are never allowed.
 */
class CorsPolicy final
{
public:
    /**
     * @param allowedOrigins The exact origins, for example "https://example.com". Empty allows none.
     */
    explicit CorsPolicy(std::vector<std::string> allowedOrigins);

    /**
     * @brief Answers the preflight request of an allowed website.
     * @return The answer, or nullptr when the request is something else or is not allowed.
     */
    [[nodiscard]] drogon::HttpResponsePtr AnswerPreflight(const drogon::HttpRequestPtr& request) const;

    /**
     * @brief Adds the headers that let an allowed website read the answer, also when it is an error, and the rate limit
     *        headers of it.
     */
    void AddHeaders(const drogon::HttpRequestPtr& request, const drogon::HttpResponsePtr& response) const;

private:
    [[nodiscard]] bool IsAllowed(const std::string& origin) const;

    std::vector<std::string> m_AllowedOrigins;
};

} // namespace QuikPush

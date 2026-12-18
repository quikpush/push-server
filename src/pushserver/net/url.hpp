// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#pragma once

#include <pushserver/utils/error.hpp>

#include <expected>
#include <string>
#include <string_view>

namespace QuikPush
{

/**
 * @brief An http or https URL, split the way Drogon's HTTP client takes it.
 */
struct Url
{
    std::string Origin; // scheme, host and optional port, for example "https://auth.example.com:8443"
    std::string Path;   // always starts with '/'
};

/**
 * @brief Splits a configured URL.
 * @return The parts, or an Error when the scheme is not http or https, the host is missing, or the URL has user
 *         information, a query or a fragment.
 */
[[nodiscard]] std::expected<Url, Error> ParseUrl(std::string_view text);

} // namespace QuikPush

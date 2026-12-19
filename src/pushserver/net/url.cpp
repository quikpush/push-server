// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#include <pushserver/net/url.hpp>

#include <pushserver/utils/error.hpp>

#include <algorithm>
#include <cstddef>
#include <expected>
#include <string>
#include <string_view>

namespace QuikPush
{

std::expected<Url, Error> ParseUrl(std::string_view text)
{
    constexpr std::string_view httpsScheme = "https://";
    constexpr std::string_view httpScheme = "http://";

    size_t schemeLength = 0;
    if (text.starts_with(httpsScheme))
    {
        schemeLength = httpsScheme.size();
    }
    else if (text.starts_with(httpScheme))
    {
        schemeLength = httpScheme.size();
    }
    else
    {
        return std::unexpected(Error{ "must start with https:// or http://" });
    }

    const bool isPrintable = std::ranges::all_of(text, [](char character) { return character > ' ' && character <= '~'; });
    if (!isPrintable || text.find_first_of("@?#") != std::string_view::npos)
    {
        return std::unexpected(Error{ "must not contain spaces, user information, a query or a fragment" });
    }

    const size_t pathStart = std::min(text.find('/', schemeLength), text.size());
    if (pathStart == schemeLength || text[schemeLength] == ':')
    {
        return std::unexpected(Error{ "has no host" });
    }

    const std::string_view path = text.substr(pathStart);
    return Url{ .Origin = std::string(text.substr(0, pathStart)), .Path = path.empty() ? std::string("/") : std::string(path) };
}

} // namespace QuikPush

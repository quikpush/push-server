// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#include <pushserver/http/openapirenderer.hpp>

#include <cstddef>
#include <string>
#include <string_view>

namespace QuikPush
{

namespace
{

constexpr std::string_view IF_MARKER = "<!-- if enforce_monthly_calls -->";
constexpr std::string_view ELSE_MARKER = "<!-- else -->";
constexpr std::string_view END_MARKER = "<!-- end -->";

/**
 * @brief Removes the indentation and the line ending, which is CRLF or LF depending on the checkout.
 */
std::string_view Trim(std::string_view line)
{
    constexpr std::string_view whitespace = " \r\n";
    const size_t first = line.find_first_not_of(whitespace);
    if (first == std::string_view::npos)
    {
        return {};
    }

    return line.substr(first, line.find_last_not_of(whitespace) - first + 1);
}

} // namespace

std::string RenderOpenApi(std::string_view document, bool enforcesMonthlyCalls)
{
    std::string rendered;
    rendered.reserve(document.size());

    bool applies = true;
    while (!document.empty())
    {
        const size_t lineEnd = document.find('\n');
        const std::string_view line = document.substr(0, lineEnd == std::string_view::npos ? document.size() : lineEnd + 1);
        document.remove_prefix(line.size());

        const std::string_view text = Trim(line);
        if (text == IF_MARKER)
        {
            applies = enforcesMonthlyCalls;
        }
        else if (text == ELSE_MARKER)
        {
            applies = !enforcesMonthlyCalls;
        }
        else if (text == END_MARKER)
        {
            applies = true;
        }
        else if (applies)
        {
            rendered += line;
        }
    }

    return rendered;
}

} // namespace QuikPush

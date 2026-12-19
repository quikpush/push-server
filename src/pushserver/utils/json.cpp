// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#include <pushserver/utils/json.hpp>

#include <pushserver/utils/error.hpp>

#include <nlohmann/json.hpp>
#include <nlohmann/json_fwd.hpp>

#include <expected>
#include <string_view>

namespace QuikPush
{

namespace
{

constexpr int MAX_JSON_DEPTH = 16;

} // namespace

std::expected<nlohmann::json, Error> ParseJsonObject(std::string_view text)
{
    bool tooDeep = false;
    const nlohmann::json::parser_callback_t limitDepth = [&tooDeep](int depth, nlohmann::json::parse_event_t /*event*/, nlohmann::json& /*parsed*/) {
        tooDeep = tooDeep || depth > MAX_JSON_DEPTH;
        return !tooDeep;
    };

    nlohmann::json json = nlohmann::json::parse(text, limitDepth, false);
    if (tooDeep)
    {
        return std::unexpected(Error{ "JSON is nested too deeply" });
    }
    if (json.is_discarded())
    {
        return std::unexpected(Error{ "not valid JSON" });
    }
    if (!json.is_object())
    {
        return std::unexpected(Error{ "JSON must be an object" });
    }

    return json;
}

} // namespace QuikPush

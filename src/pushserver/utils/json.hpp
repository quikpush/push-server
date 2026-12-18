// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#pragma once

#include <pushserver/utils/error.hpp>

#include <nlohmann/json.hpp>

#include <expected>
#include <string_view>

namespace QuikPush
{

/**
 * @brief Parses text from another system that must be a JSON object, without throwing.
 * @param text The JSON text; it must be valid UTF-8.
 * @return The object, or an Error when the text is not JSON, is nested too deeply or is not an object. The error
 *         never quotes the text.
 */
[[nodiscard]] std::expected<nlohmann::json, Error> ParseJsonObject(std::string_view text);

} // namespace QuikPush

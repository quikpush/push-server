// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#pragma once

#include <string>
#include <string_view>

namespace QuikPush
{

/**
 * @brief Renders an OpenAPI document, which is a Mustache template, so that it describes this server.
 * @param document The template. The section enforce_monthly_calls is shown when the server enforces the monthly call
 *                 limit, and its inverted section when it does not.
 * @param enforcesMonthlyCalls The server.enforce_monthly_calls option.
 * @return The document as text, without any escaping.
 * @throws bustache::format_error When the template is malformed. The documents are compiled in and tested, so this is
 *                                a mistake in docs/, and it stops the server at startup.
 */
[[nodiscard]] std::string RenderOpenApi(std::string_view document, bool enforcesMonthlyCalls);

} // namespace QuikPush

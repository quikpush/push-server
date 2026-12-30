// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#pragma once

#include <string>
#include <string_view>

namespace QuikPush
{

/**
 * @brief Resolves the parts of an OpenAPI document that depend on the configuration, so that it describes this server.
 *
 * Such a part is written in the document as below, with each marker on a line of its own. It is meant for the text of
 * descriptions: the markers are Markdown comments there, so the document is valid with them too.
 *
 *     <!-- if enforce_monthly_calls -->
 *     text for a server that enforces the monthly call limit
 *     <!-- else -->
 *     text for a server that does not
 *     <!-- end -->
 *
 * @param document The document with the markers.
 * @param enforcesMonthlyCalls The server.enforce_monthly_calls option.
 * @return The document with the text that applies and without the markers. All other lines are unchanged.
 */
[[nodiscard]] std::string RenderOpenApi(std::string_view document, bool enforcesMonthlyCalls);

} // namespace QuikPush

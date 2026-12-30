// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#pragma once

#include <string_view>

namespace QuikPush
{

/**
 * @brief The text of docs/openapi.yaml. CMake compiles it into the server, so it always matches the running version.
 *        It is the Mustache template that RenderOpenApi() renders.
 */
[[nodiscard]] std::string_view OpenApiEnglish();

/**
 * @brief The text of docs/openapi.fr.yaml, the same description in French.
 */
[[nodiscard]] std::string_view OpenApiFrench();

} // namespace QuikPush

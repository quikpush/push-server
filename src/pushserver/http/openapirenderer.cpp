// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#include <pushserver/http/openapirenderer.hpp>

#include <bustache/format.hpp>
#include <bustache/model.hpp>

#include <string>
#include <string_view>

namespace QuikPush
{

std::string RenderOpenApi(std::string_view document, bool enforcesMonthlyCalls)
{
    const bustache::format documentTemplate(document);
    const bustache::object data{ { "enforce_monthly_calls", enforcesMonthlyCalls } };

    // Not escape_html, because the output is YAML
    return to_string(documentTemplate(data, bustache::normal));
}

} // namespace QuikPush

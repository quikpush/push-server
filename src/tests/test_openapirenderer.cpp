// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#include <pushserver/http/openapirenderer.hpp>

#include <bustache/format.hpp>
#include <catch2/catch_test_macros.hpp>

#include <string_view>

namespace QuikPush::Tests
{

TEST_CASE("RenderOpenApi keeps only the text that applies to the configuration", "[openapi]")
{
    constexpr std::string_view document = "a\n  {{#enforce_monthly_calls}}\n  on\n  {{/enforce_monthly_calls}}\n  {{^enforce_monthly_calls}}\n  off\n  {{/enforce_monthly_calls}}\nb\n";

    CHECK(RenderOpenApi(document, true) == "a\n  on\nb\n");
    CHECK(RenderOpenApi(document, false) == "a\n  off\nb\n");
}

TEST_CASE("RenderOpenApi accepts CRLF line endings", "[openapi]")
{
    constexpr std::string_view document = "a\r\n{{#enforce_monthly_calls}}\r\non\r\n{{/enforce_monthly_calls}}\r\n{{^enforce_monthly_calls}}\r\noff\r\n{{/enforce_monthly_calls}}\r\nb";

    CHECK(RenderOpenApi(document, true) == "a\r\non\r\nb");
    CHECK(RenderOpenApi(document, false) == "a\r\noff\r\nb");
}

TEST_CASE("RenderOpenApi leaves all other text unchanged, without HTML escaping", "[openapi]")
{
    constexpr std::string_view document = "a: \"<b> & 'c'\"\n\n  /v1/users/{user-id}: \xC3\xA9\n";

    CHECK(RenderOpenApi("", true).empty());
    CHECK(RenderOpenApi(document, false) == document);
}

TEST_CASE("RenderOpenApi refuses a malformed template", "[openapi]")
{
    CHECK_THROWS_AS(RenderOpenApi("{{#enforce_monthly_calls}}\non\n{{/enforce_monthly_call}}\n", true), bustache::format_error);
    CHECK_THROWS_AS(RenderOpenApi("{{#enforce_monthly_calls\n", true), bustache::format_error);
}

} // namespace QuikPush::Tests

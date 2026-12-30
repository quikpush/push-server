// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#include <pushserver/http/openapirenderer.hpp>

#include <catch2/catch_test_macros.hpp>

#include <string_view>

namespace QuikPush::Tests
{

TEST_CASE("RenderOpenApi keeps only the text that applies to the configuration", "[openapi]")
{
    constexpr std::string_view document = "a\n  <!-- if enforce_monthly_calls -->\n  on\n  <!-- else -->\n  off\n  <!-- end -->\nb\n";

    CHECK(RenderOpenApi(document, true) == "a\n  on\nb\n");
    CHECK(RenderOpenApi(document, false) == "a\n  off\nb\n");
}

TEST_CASE("RenderOpenApi resolves several parts, also without an else", "[openapi]")
{
    constexpr std::string_view document = "<!-- if enforce_monthly_calls -->\n1\n<!-- end -->\n2\n<!-- if enforce_monthly_calls -->\n3\n<!-- else -->\n4\n<!-- end -->\n";

    CHECK(RenderOpenApi(document, true) == "1\n2\n3\n");
    CHECK(RenderOpenApi(document, false) == "2\n4\n");
}

TEST_CASE("RenderOpenApi accepts CRLF line endings and a last line without one", "[openapi]")
{
    constexpr std::string_view document = "a\r\n<!-- if enforce_monthly_calls -->\r\non\r\n<!-- else -->\r\noff\r\n<!-- end -->\r\nb";

    CHECK(RenderOpenApi(document, true) == "a\r\non\r\nb");
    CHECK(RenderOpenApi(document, false) == "a\r\noff\r\nb");
}

TEST_CASE("RenderOpenApi leaves a document without markers unchanged", "[openapi]")
{
    CHECK(RenderOpenApi("", true).empty());
    CHECK(RenderOpenApi("a\n\n  b # <!-- end --> c\n", false) == "a\n\n  b # <!-- end --> c\n");
}

} // namespace QuikPush::Tests

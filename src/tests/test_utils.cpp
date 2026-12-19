// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#include <pushserver/net/url.hpp>
#include <pushserver/utils/base64.hpp>
#include <pushserver/utils/error.hpp>
#include <pushserver/utils/json.hpp>
#include <pushserver/utils/operationlimiter.hpp>
#include <pushserver/utils/secret.hpp>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace QuikPush::Tests
{

TEST_CASE("EncodeBase64Url matches RFC 4648 without padding", "[utils]")
{
    CHECK(EncodeBase64Url(std::string_view("")).empty());
    CHECK(EncodeBase64Url(std::string_view("f")) == "Zg");
    CHECK(EncodeBase64Url(std::string_view("fo")) == "Zm8");
    CHECK(EncodeBase64Url(std::string_view("foo")) == "Zm9v");
    CHECK(EncodeBase64Url(std::string_view("foobar")) == "Zm9vYmFy");
    CHECK(EncodeBase64Url(std::string_view("\xFB\xEF\xFF")) == "--__");
}

TEST_CASE("SecretsEqual compares whole secrets", "[utils]")
{
    CHECK(SecretsEqual("secret", "secret"));
    CHECK_FALSE(SecretsEqual("secret", "secreT"));
    CHECK_FALSE(SecretsEqual("secret", "secret2"));
    CHECK_FALSE(SecretsEqual("", "secret"));
}

TEST_CASE("SecureZero empties the string", "[utils]")
{
    std::string secret = "a secret long enough to live on the heap";
    SecureZero(secret);
    CHECK(secret.empty());
}

TEST_CASE("IsWellFormedToken accepts only visible ASCII within the length", "[utils]")
{
    CHECK(IsWellFormedToken("abc:DEF-1_2~", 12));
    CHECK_FALSE(IsWellFormedToken("abc:DEF-1_2~", 11));
    CHECK_FALSE(IsWellFormedToken("", 10));
    CHECK_FALSE(IsWellFormedToken("a b", 10));
    CHECK_FALSE(IsWellFormedToken("a\r\nX: y", 10));
    CHECK_FALSE(IsWellFormedToken(std::string_view("a\0b", 3), 10));
    CHECK_FALSE(IsWellFormedToken("\xC3\xA9", 10));
}

TEST_CASE("ParseJsonObject accepts only a JSON object", "[utils]")
{
    CHECK(ParseJsonObject(R"({"a":{"b":[1]}})").has_value());
    CHECK_FALSE(ParseJsonObject("").has_value());
    CHECK_FALSE(ParseJsonObject("[]").has_value());
    CHECK_FALSE(ParseJsonObject("{} trailing").has_value());
    CHECK_FALSE(ParseJsonObject("{\"a\":\"\xFF\"}").has_value());
}

TEST_CASE("ParseJsonObject refuses deep nesting", "[utils]")
{
    const std::string nested = R"({"a":)" + std::string(30000, '[') + std::string(30000, ']') + "}";
    CHECK_FALSE(ParseJsonObject(nested).has_value());
}

TEST_CASE("ParseUrl splits the origin from the path", "[net]")
{
    const std::expected<Url, Error> full = ParseUrl("https://auth.example.com:8443/v1/session");
    REQUIRE(full.has_value());
    CHECK(full->Origin == "https://auth.example.com:8443");
    CHECK(full->Path == "/v1/session");

    const std::expected<Url, Error> bare = ParseUrl("http://localhost");
    REQUIRE(bare.has_value());
    CHECK(bare->Origin == "http://localhost");
    CHECK(bare->Path == "/");
}

TEST_CASE("ParseUrl rejects URLs it would not handle", "[net]")
{
    for (const char* const text : { "", "auth.example.com", "ftp://host/", "https://", "https:///path", "https://:443/", "https://user@host/", "https://host/?a=b", "https://host/#a", "https://host/a b" })
    {
        CAPTURE(text);
        CHECK_FALSE(ParseUrl(text).has_value());
    }
}

TEST_CASE("OperationLimiter caps running operations", "[utils]")
{
    OperationLimiter limiter(2);
    std::optional<OperationLimiter::Slot> first = limiter.TryStart();
    const std::optional<OperationLimiter::Slot> second = limiter.TryStart();
    REQUIRE(first.has_value());
    REQUIRE(second.has_value());
    CHECK_FALSE(limiter.TryStart().has_value());
    CHECK(limiter.ActiveCount() == 2);

    {
        const OperationLimiter::Slot moved = std::move(*first);
        first.reset();
        CHECK(limiter.ActiveCount() == 2);
    }
    CHECK(limiter.ActiveCount() == 1);
    CHECK(limiter.TryStart().has_value());
}

TEST_CASE("OperationLimiter refuses operations once closed", "[utils]")
{
    OperationLimiter limiter(2);
    const std::optional<OperationLimiter::Slot> running = limiter.TryStart();
    limiter.Close();

    CHECK_FALSE(limiter.TryStart().has_value());
    CHECK(limiter.ActiveCount() == 1);
}

} // namespace QuikPush::Tests

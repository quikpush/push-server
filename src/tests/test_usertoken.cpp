// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#include <pushserver/auth/usertoken.hpp>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <optional>
#include <set>
#include <string>

namespace QuikPush::Tests
{

TEST_CASE("GenerateUserToken returns a different well-formed token each time", "[auth]")
{
    std::set<std::string> tokens;
    for (int i = 0; i < 100; ++i)
    {
        const std::optional<std::string> token = GenerateUserToken();
        REQUIRE(token.has_value());
        CHECK(token->starts_with("qkp_"));
        CHECK(token->size() == 47);
        CHECK(IsUserToken(*token));
        tokens.insert(*token);
    }

    CHECK(tokens.size() == 100);
}

TEST_CASE("IsUserToken rejects text that GenerateUserToken cannot have created", "[auth]")
{
    const std::string random(43, 'a');
    REQUIRE(IsUserToken("qkp_" + random));

    const std::string text = GENERATE_COPY(
        std::string(),
        std::string("qkp_"),
        random,
        "QKP_" + random,
        "qkp_" + random + "a",
        "qkp_" + random.substr(1),
        "qkp_" + random.substr(1) + "=",
        "qkp_" + random.substr(1) + "+",
        "qkp_" + random.substr(1) + "-",
        "qkp_" + random.substr(1) + "_",
        "qkp_" + random.substr(1) + " ",
        "qkp_" + random.substr(1) + std::string(1, '\0'));
    CAPTURE(text);

    CHECK_FALSE(IsUserToken(text));
}

TEST_CASE("HashUserToken returns the SHA-256 in lowercase hex", "[auth]")
{
    CHECK(HashUserToken("") == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    CHECK(HashUserToken("abc") == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
}

TEST_CASE("IsUserTokenHash accepts only what HashUserToken returns", "[auth]")
{
    const std::optional<std::string> hash = HashUserToken("token");
    REQUIRE(hash.has_value());
    CHECK(IsUserTokenHash(*hash));
    CHECK(IsUserTokenHash(std::string(64, '0')));
    CHECK(IsUserTokenHash(std::string(64, 'f')));

    for (const std::string& text : { std::string(), std::string(63, 'a'), std::string(65, 'a'), std::string(64, 'A'), std::string(64, 'g'), std::string(64, '\0'), std::string(64, '\xff'), std::string(63, 'a') + " " })
    {
        CAPTURE(text);
        CHECK_FALSE(IsUserTokenHash(text));
    }
}

} // namespace QuikPush::Tests

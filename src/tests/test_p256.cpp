// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#include <pushserver/push/p256.hpp>
#include <pushserver/utils/base64.hpp>
#include <pushserver/utils/error.hpp>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <openssl/err.h>

#include <cstdint>
#include <expected>
#include <string_view>
#include <vector>

namespace QuikPush::Tests
{

namespace
{

// The sender's key pair of the example in RFC 8291 section 5
constexpr const char* PRIVATE_KEY = "yfWPiYE-n46HLnH0KqZOF1fJJU3MYrct3AELtAQ-oRw";
constexpr const char* PUBLIC_KEY = "BP4z9KsN6nGRTbVYI_c7VJSPQTBtkgcy27mlmlMoZIIgDll6e3vCYLocInmYWAmS6TlzAC8wEqKK6PBru3jl7A8";

// The order of the curve (SEC 2 section 2.4.2), and the numbers around it
constexpr const char* ORDER = "_____wAAAAD__________7zm-q2nF56E87nKwvxjJVE";
constexpr const char* ORDER_LESS_ONE = "_____wAAAAD__________7zm-q2nF56E87nKwvxjJVA";

std::vector<uint8_t> Bytes(std::string_view encoded)
{
    return DecodeBase64Url(encoded).value();
}

} // namespace

TEST_CASE("LoadP256PrivateKey derives the public key", "[p256]")
{
    const std::expected<EvpKey, Error> key = LoadP256PrivateKey(Bytes(PRIVATE_KEY));
    REQUIRE(key.has_value());

    const std::expected<P256PublicKey, Error> publicKey = GetP256PublicKey(key->get());
    REQUIRE(publicKey.has_value());
    CHECK(EncodeBase64Url(*publicKey) == PUBLIC_KEY);
}

TEST_CASE("LoadP256PrivateKey accepts only numbers from 1 to the order less one", "[p256]")
{
    std::vector<uint8_t> one(32, 0);
    one.back() = 1;
    CHECK(LoadP256PrivateKey(one).has_value());
    CHECK(LoadP256PrivateKey(Bytes(ORDER_LESS_ONE)).has_value());

    for (const std::vector<uint8_t>& scalar : { std::vector<uint8_t>(32, 0), Bytes(ORDER), std::vector<uint8_t>(32, 0xFF), std::vector<uint8_t>(31, 1), std::vector<uint8_t>(33, 1), std::vector<uint8_t>() })
    {
        CAPTURE(scalar.size());
        CHECK_FALSE(LoadP256PrivateKey(scalar).has_value());
        CHECK(ERR_peek_error() == 0);
    }
}

TEST_CASE("LoadP256PublicKey refuses a point off the curve and leaves no OpenSSL error behind", "[p256]")
{
    std::vector<uint8_t> point = Bytes(PUBLIC_KEY);
    CHECK(LoadP256PublicKey(point).has_value());

    point.back() ^= 1U;
    CHECK_FALSE(LoadP256PublicKey(point).has_value());
    CHECK(ERR_peek_error() == 0);
}

TEST_CASE("GenerateP256Key makes a new key each time", "[p256]")
{
    const std::expected<EvpKey, Error> first = GenerateP256Key();
    const std::expected<EvpKey, Error> second = GenerateP256Key();
    REQUIRE(first.has_value());
    REQUIRE(second.has_value());

    const std::expected<P256PublicKey, Error> firstPublicKey = GetP256PublicKey(first->get());
    const std::expected<P256PublicKey, Error> secondPublicKey = GetP256PublicKey(second->get());
    REQUIRE(firstPublicKey.has_value());
    REQUIRE(secondPublicKey.has_value());
    CHECK(*firstPublicKey != *secondPublicKey);
    CHECK(LoadP256PublicKey(*firstPublicKey).has_value());
}

} // namespace QuikPush::Tests

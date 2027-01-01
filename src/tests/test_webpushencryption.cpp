// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#include <pushserver/push/p256.hpp>
#include <pushserver/push/webpushencryption.hpp>
#include <pushserver/push/webpushsubscription.hpp>
#include <pushserver/utils/base64.hpp>
#include <pushserver/utils/error.hpp>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <tests/support/webpushkeys.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <string>
#include <string_view>
#include <vector>

namespace QuikPush::Tests
{

namespace
{

// The values of the example in RFC 8291 section 5 and appendix A
constexpr const char* PLAINTEXT = "When I grow up, I want to be a watermelon";
constexpr const char* SENDER_PRIVATE_KEY = "yfWPiYE-n46HLnH0KqZOF1fJJU3MYrct3AELtAQ-oRw";
constexpr const char* SALT = "DGv6ra1nlYgDCS1FRnbzlw";
constexpr const char* BODY = "DGv6ra1nlYgDCS1FRnbzlwAAEABBBP4z9KsN6nGRTbVYI_c7VJSPQTBtkgcy27mlmlMoZIIgDll6e3vCYLocInmYWAmS6TlzAC8wEqKK6PBru3jl7A_yl95bQpu6cVPTpK4Mqgkf1CXztLVBSt2Ks3oZwbuwXPXLWyouBWLVWGNWQexSgSxsj_Qulcy4a-fN";

constexpr size_t HEADER_SIZE = 86;

std::vector<uint8_t> Bytes(std::string_view encoded)
{
    return DecodeBase64Url(encoded).value();
}

WebPushSubscription Subscription()
{
    return TestSubscription("https://fcm.googleapis.com/fcm/send/abc");
}

std::vector<uint8_t> Encrypt(std::string_view plaintext)
{
    const std::expected<std::vector<uint8_t>, Error> body = EncryptWebPushMessage(Subscription(), plaintext);
    REQUIRE(body.has_value());
    return *body;
}

} // namespace

TEST_CASE("Web Push encryption gives the body of the example in RFC 8291", "[webpush]")
{
    const std::expected<EvpKey, Error> senderKey = LoadP256PrivateKey(Bytes(SENDER_PRIVATE_KEY));
    REQUIRE(senderKey.has_value());
    WebPushSalt salt{};
    const std::vector<uint8_t> saltBytes = Bytes(SALT);
    REQUIRE(saltBytes.size() == salt.size());
    std::ranges::copy(saltBytes, salt.begin());

    const std::expected<std::vector<uint8_t>, Error> body = EncryptWebPushMessageWith(Subscription(), PLAINTEXT, senderKey->get(), salt);
    REQUIRE(body.has_value());
    CHECK(EncodeBase64Url(*body) == BODY);
    CHECK(DecryptWebPushBody(*body) == PLAINTEXT);
}

TEST_CASE("Web Push encryption uses a new key pair and salt for every message", "[webpush]")
{
    const std::vector<uint8_t> first = Encrypt(PLAINTEXT);
    const std::vector<uint8_t> second = Encrypt(PLAINTEXT);

    CHECK_FALSE(std::ranges::equal(first.begin(), first.begin() + 16, second.begin(), second.begin() + 16)); // salt
    CHECK_FALSE(std::ranges::equal(first.begin() + 21, first.begin() + HEADER_SIZE, second.begin() + 21, second.begin() + HEADER_SIZE));
    CHECK(DecryptWebPushBody(first) == PLAINTEXT);
    CHECK(DecryptWebPushBody(second) == PLAINTEXT);
}

TEST_CASE("Web Push encryption takes up to 3993 bytes, which makes a body of 4096", "[webpush]")
{
    for (const size_t size : { size_t{ 0 }, size_t{ 1 }, WEB_PUSH_MAX_PLAINTEXT_BYTES })
    {
        CAPTURE(size);
        const std::string plaintext(size, 'x');
        const std::vector<uint8_t> body = Encrypt(plaintext);
        CHECK(body.size() == size + 103);
        CHECK(std::vector<uint8_t>(body.begin() + 16, body.begin() + 21) == std::vector<uint8_t>{ 0, 0, 0x10, 0, 65 });
        CHECK(DecryptWebPushBody(body) == plaintext);
    }

    CHECK(WEB_PUSH_MAX_PLAINTEXT_BYTES + 103 == 4096);
    CHECK_FALSE(EncryptWebPushMessage(Subscription(), std::string(WEB_PUSH_MAX_PLAINTEXT_BYTES + 1, 'x')).has_value());
}

TEST_CASE("Web Push encryption refuses the keys of a subscription that cannot be used", "[webpush]")
{
    const std::string publicKey = RECEIVER_PUBLIC_KEY;
    for (const std::string& key : { std::string(), std::string("not base64url"), publicKey.substr(0, publicKey.size() - 1) + "8", publicKey + "AA" })
    {
        CAPTURE(key);
        WebPushSubscription subscription = Subscription();
        subscription.P256dh = key;
        CHECK_FALSE(EncryptWebPushMessage(subscription, PLAINTEXT).has_value());
    }

    for (const char* const auth : { "", "not base64url", "BTBZMqHH6r4Tts7J_aSI", "BTBZMqHH6r4Tts7J_aSIggAA" })
    {
        CAPTURE(auth);
        WebPushSubscription subscription = Subscription();
        subscription.Auth = auth;
        CHECK_FALSE(EncryptWebPushMessage(subscription, PLAINTEXT).has_value());
    }
}

} // namespace QuikPush::Tests

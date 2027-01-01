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
#include <openssl/evp.h>
#include <openssl/hmac.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace QuikPush::Tests
{

namespace
{

// The values of the example in RFC 8291 section 5 and appendix A
constexpr const char* PLAINTEXT = "When I grow up, I want to be a watermelon";
constexpr const char* AUTH = "BTBZMqHH6r4Tts7J_aSIgg";
constexpr const char* RECEIVER_PRIVATE_KEY = "q1dXpw3UpT5VOmu_cf_v6ih07Aems3njxI-JWgLcM94";
constexpr const char* RECEIVER_PUBLIC_KEY = "BCVxsr7N_eNgVRqvHtD0zTZsEc6-VV-JvLexhqUzORcxaOzi6-AYWXvTBHm4bjyPjs7Vd8pZGH6SRpkNtoIAiw4";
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
    return WebPushSubscription{ .Endpoint = "https://fcm.googleapis.com/fcm/send/abc", .P256dh = RECEIVER_PUBLIC_KEY, .Auth = AUTH };
}

std::vector<uint8_t> Encrypt(std::string_view plaintext)
{
    const std::expected<std::vector<uint8_t>, Error> body = EncryptWebPushMessage(Subscription(), plaintext);
    REQUIRE(body.has_value());
    return *body;
}

std::vector<uint8_t> Hmac(const std::vector<uint8_t>& key, const std::vector<uint8_t>& data)
{
    std::vector<uint8_t> digest(32);
    unsigned int length = 0;
    REQUIRE(HMAC(EVP_sha256(), key.data(), static_cast<int>(key.size()), data.data(), data.size(), digest.data(), &length) != nullptr);
    return digest;
}

// The info strings end in a zero byte, and HKDF-Expand of one block appends the byte 1
std::vector<uint8_t> Info(std::string_view name, const std::vector<uint8_t>& rest = std::vector<uint8_t>())
{
    std::vector<uint8_t> info(name.begin(), name.end());
    info.push_back(0);
    info.insert(info.end(), rest.begin(), rest.end());
    info.push_back(1);
    return info;
}

/**
 * @brief Decrypts as the browser does, following the pseudocode of RFC 8291 section 3.4 with HMAC.
 * @return The plaintext, or std::nullopt when the body cannot be decrypted.
 */
std::optional<std::string> Decrypt(const std::vector<uint8_t>& body)
{
    if (body.size() < HEADER_SIZE + 17 || body[20] != 65)
    {
        return std::nullopt;
    }
    const std::vector<uint8_t> salt(body.begin(), body.begin() + 16);
    const std::vector<uint8_t> senderPoint(body.begin() + 21, body.begin() + HEADER_SIZE);

    const std::expected<EvpKey, Error> receiverKey = LoadP256PrivateKey(Bytes(RECEIVER_PRIVATE_KEY));
    const std::expected<EvpKey, Error> senderKey = LoadP256PublicKey(senderPoint);
    REQUIRE(receiverKey.has_value());
    REQUIRE(senderKey.has_value());

    const std::unique_ptr<EVP_PKEY_CTX, decltype(&EVP_PKEY_CTX_free)> derivation(EVP_PKEY_CTX_new_from_pkey(nullptr, receiverKey->get(), nullptr), &EVP_PKEY_CTX_free);
    std::vector<uint8_t> secret(32);
    size_t secretLength = secret.size();
    REQUIRE(EVP_PKEY_derive_init(derivation.get()) == 1);
    REQUIRE(EVP_PKEY_derive_set_peer(derivation.get(), senderKey->get()) == 1);
    REQUIRE(EVP_PKEY_derive(derivation.get(), secret.data(), &secretLength) == 1);

    std::vector<uint8_t> publicKeys = Bytes(RECEIVER_PUBLIC_KEY);
    publicKeys.insert(publicKeys.end(), senderPoint.begin(), senderPoint.end());
    const std::vector<uint8_t> keyMaterial = Hmac(Hmac(Bytes(AUTH), secret), Info("WebPush: info", publicKeys));
    const std::vector<uint8_t> prk = Hmac(salt, keyMaterial);
    const std::vector<uint8_t> contentKey = Hmac(prk, Info("Content-Encoding: aes128gcm"));
    const std::vector<uint8_t> nonce = Hmac(prk, Info("Content-Encoding: nonce"));

    const std::unique_ptr<EVP_CIPHER_CTX, decltype(&EVP_CIPHER_CTX_free)> cipher(EVP_CIPHER_CTX_new(), &EVP_CIPHER_CTX_free);
    const size_t length = body.size() - HEADER_SIZE - 16;
    std::vector<uint8_t> record(length);
    std::vector<uint8_t> tag(body.end() - 16, body.end());
    int written = 0;
    REQUIRE(EVP_DecryptInit_ex2(cipher.get(), EVP_aes_128_gcm(), contentKey.data(), nonce.data(), nullptr) == 1);
    REQUIRE(EVP_DecryptUpdate(cipher.get(), record.data(), &written, body.data() + HEADER_SIZE, static_cast<int>(length)) == 1);
    REQUIRE(EVP_CIPHER_CTX_ctrl(cipher.get(), EVP_CTRL_AEAD_SET_TAG, 16, tag.data()) == 1);
    int finished = 0;
    if (EVP_DecryptFinal_ex(cipher.get(), record.data() + written, &finished) != 1 || record.back() != 2)
    {
        return std::nullopt;
    }

    return std::string(record.begin(), record.end() - 1);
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
    CHECK(Decrypt(*body) == PLAINTEXT);
}

TEST_CASE("Web Push encryption uses a new key pair and salt for every message", "[webpush]")
{
    const std::vector<uint8_t> first = Encrypt(PLAINTEXT);
    const std::vector<uint8_t> second = Encrypt(PLAINTEXT);

    CHECK_FALSE(std::ranges::equal(first.begin(), first.begin() + 16, second.begin(), second.begin() + 16)); // salt
    CHECK_FALSE(std::ranges::equal(first.begin() + 21, first.begin() + HEADER_SIZE, second.begin() + 21, second.begin() + HEADER_SIZE));
    CHECK(Decrypt(first) == PLAINTEXT);
    CHECK(Decrypt(second) == PLAINTEXT);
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
        CHECK(Decrypt(body) == plaintext);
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

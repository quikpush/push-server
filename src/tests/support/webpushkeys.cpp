// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#include <tests/support/webpushkeys.hpp>

#include <pushserver/options.hpp>
#include <pushserver/push/p256.hpp>
#include <pushserver/push/vapidsigner.hpp>
#include <pushserver/push/webpushsubscription.hpp>
#include <pushserver/utils/base64.hpp>
#include <pushserver/utils/error.hpp>

#include <catch2/catch_test_macros.hpp>
#include <openssl/evp.h>
#include <openssl/hmac.h>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace QuikPush::Tests
{

namespace
{

constexpr size_t HEADER_SIZE = 86;

std::vector<uint8_t> Bytes(std::string_view encoded)
{
    return DecodeBase64Url(encoded).value();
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

} // namespace

WebPushSubscription TestSubscription(const std::string& endpoint)
{
    return WebPushSubscription{ .Endpoint = endpoint, .P256dh = RECEIVER_PUBLIC_KEY, .Auth = RECEIVER_AUTH };
}

std::shared_ptr<VapidSigner> CreateTestVapidSigner()
{
    std::expected<std::unique_ptr<VapidSigner>, Error> signer = VapidSigner::Create(Options::VapidConfig{ .PublicKey = TEST_VAPID_PUBLIC_KEY, .PrivateKey = TEST_VAPID_PRIVATE_KEY, .Subject = "mailto:push@example.com" });
    REQUIRE(signer.has_value());
    return std::move(*signer);
}

std::optional<std::string> DecryptWebPushBody(const std::vector<uint8_t>& body)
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
    const std::vector<uint8_t> keyMaterial = Hmac(Hmac(Bytes(RECEIVER_AUTH), secret), Info("WebPush: info", publicKeys));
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

} // namespace QuikPush::Tests

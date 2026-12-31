// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#include <pushserver/push/webpushencryption.hpp>

#include <pushserver/push/p256.hpp>
#include <pushserver/push/webpushsubscription.hpp>
#include <pushserver/utils/base64.hpp>
#include <pushserver/utils/error.hpp>
#include <pushserver/utils/secret.hpp>

#include <openssl/core_names.h>
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/kdf.h>
#include <openssl/params.h>
#include <openssl/rand.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace QuikPush
{

namespace
{

constexpr size_t AUTH_SECRET_BYTES = 16;
constexpr size_t ECDH_SECRET_BYTES = 32;
constexpr size_t KEY_MATERIAL_BYTES = 32;
constexpr size_t CONTENT_KEY_BYTES = 16; // AES-128
constexpr size_t NONCE_BYTES = 12;
constexpr size_t TAG_BYTES = 16;
constexpr uint32_t RECORD_SIZE = 4096;
constexpr uint8_t LAST_RECORD_DELIMITER = 0x02;

// Each string ends in a zero byte, which is part of the info (RFC 8188 section 2.2 and RFC 8291 section 3.3)
constexpr std::string_view KEY_INFO_PREFIX{ "WebPush: info\0", 14 };
constexpr std::string_view CONTENT_KEY_INFO{ "Content-Encoding: aes128gcm\0", 28 };
constexpr std::string_view NONCE_INFO{ "Content-Encoding: nonce\0", 24 };

std::unexpected<Error> Fail(const char* const message)
{
    // Left in the thread's queue, OpenSSL's errors would be read as those of a later TLS call on this thread
    ERR_clear_error();
    return std::unexpected(Error{ message });
}

[[nodiscard]] bool DeriveSharedSecret(EVP_PKEY* const own, EVP_PKEY* const peer, std::span<uint8_t> secret)
{
    const std::unique_ptr<EVP_PKEY_CTX, decltype(&EVP_PKEY_CTX_free)> context(EVP_PKEY_CTX_new_from_pkey(nullptr, own, nullptr), &EVP_PKEY_CTX_free);
    size_t length = secret.size();
    return context != nullptr && EVP_PKEY_derive_init(context.get()) == 1 && EVP_PKEY_derive_set_peer(context.get(), peer) == 1 && EVP_PKEY_derive(context.get(), secret.data(), &length) == 1 && length == secret.size();
}

// HKDF with SHA-256 (RFC 5869): extract with the salt, then expand with the info to the length of the output
[[nodiscard]] bool Hkdf(std::span<const uint8_t> salt, std::span<const uint8_t> inputKey, std::span<const uint8_t> info, std::span<uint8_t> output)
{
    const std::unique_ptr<EVP_KDF, decltype(&EVP_KDF_free)> algorithm(EVP_KDF_fetch(nullptr, "HKDF", nullptr), &EVP_KDF_free);
    if (algorithm == nullptr)
    {
        return false;
    }
    const std::unique_ptr<EVP_KDF_CTX, decltype(&EVP_KDF_CTX_free)> context(EVP_KDF_CTX_new(algorithm.get()), &EVP_KDF_CTX_free);

    // OSSL_PARAM takes pointers to non-const data, although the derivation only reads them
    std::string digest = "SHA256";
    const std::array<OSSL_PARAM, 5> parameters = {
        OSSL_PARAM_construct_utf8_string(OSSL_KDF_PARAM_DIGEST, digest.data(), 0),
        OSSL_PARAM_construct_octet_string(OSSL_KDF_PARAM_SALT, const_cast<uint8_t*>(salt.data()), salt.size()),
        OSSL_PARAM_construct_octet_string(OSSL_KDF_PARAM_KEY, const_cast<uint8_t*>(inputKey.data()), inputKey.size()),
        OSSL_PARAM_construct_octet_string(OSSL_KDF_PARAM_INFO, const_cast<uint8_t*>(info.data()), info.size()),
        OSSL_PARAM_construct_end()
    };

    return context != nullptr && EVP_KDF_derive(context.get(), output.data(), output.size(), parameters.data()) == 1;
}

[[nodiscard]] std::span<const uint8_t> AsBytes(std::string_view text)
{
    return { reinterpret_cast<const uint8_t*>(text.data()), text.size() }; // the same bytes, read as unsigned
}

/**
 * @brief Encrypts with AES-128-GCM and writes the ciphertext followed by the tag, which is TAG_BYTES longer than the input.
 */
[[nodiscard]] bool EncryptAes128Gcm(std::span<const uint8_t> key, std::span<const uint8_t> nonce, std::span<const uint8_t> plaintext, std::span<uint8_t> output)
{
    const std::unique_ptr<EVP_CIPHER_CTX, decltype(&EVP_CIPHER_CTX_free)> context(EVP_CIPHER_CTX_new(), &EVP_CIPHER_CTX_free);
    int written = 0;
    int finished = 0;
    if (context == nullptr || EVP_EncryptInit_ex2(context.get(), EVP_aes_128_gcm(), key.data(), nonce.data(), nullptr) != 1 || EVP_EncryptUpdate(context.get(), output.data(), &written, plaintext.data(), static_cast<int>(plaintext.size())) != 1 || EVP_EncryptFinal_ex(context.get(), output.data() + written, &finished) != 1 || written + finished != static_cast<int>(plaintext.size()))
    {
        return false;
    }

    const std::span<uint8_t> tag = output.subspan(plaintext.size(), TAG_BYTES);
    std::array<OSSL_PARAM, 2> parameters = { OSSL_PARAM_construct_octet_string(OSSL_CIPHER_PARAM_AEAD_TAG, tag.data(), tag.size()), OSSL_PARAM_construct_end() };
    return EVP_CIPHER_CTX_get_params(context.get(), parameters.data()) == 1;
}

} // namespace

std::expected<std::vector<uint8_t>, Error> EncryptWebPushMessage(const WebPushSubscription& subscription, std::string_view plaintext)
{
    const std::expected<EvpKey, Error> senderKey = GenerateP256Key();
    if (!senderKey.has_value())
    {
        return std::unexpected(senderKey.error());
    }

    WebPushSalt salt{};
    if (RAND_bytes(salt.data(), static_cast<int>(salt.size())) != 1)
    {
        return Fail("could not create a salt");
    }

    return EncryptWebPushMessageWith(subscription, plaintext, senderKey->get(), salt);
}

std::expected<std::vector<uint8_t>, Error> EncryptWebPushMessageWith(const WebPushSubscription& subscription, std::string_view plaintext, EVP_PKEY* const senderKey, const WebPushSalt& salt)
{
    if (plaintext.size() > WEB_PUSH_MAX_PLAINTEXT_BYTES)
    {
        return Fail("the message is too large for Web Push");
    }

    const std::optional<std::vector<uint8_t>> receiverPoint = DecodeBase64Url(subscription.P256dh);
    std::optional<std::vector<uint8_t>> auth = DecodeBase64Url(subscription.Auth);
    if (!receiverPoint.has_value() || !auth.has_value() || auth->size() != AUTH_SECRET_BYTES)
    {
        return Fail("the keys of the subscription are not valid");
    }

    const std::expected<EvpKey, Error> receiverKey = LoadP256PublicKey(*receiverPoint);
    if (!receiverKey.has_value())
    {
        return Fail("the keys of the subscription are not valid");
    }

    const std::expected<P256PublicKey, Error> senderPoint = GetP256PublicKey(senderKey);
    if (!senderPoint.has_value())
    {
        return std::unexpected(senderPoint.error());
    }

    // The input keying material binds the shared secret to the auth secret and to both public keys (RFC 8291 section 3.3)
    std::vector<uint8_t> keyInfo(KEY_INFO_PREFIX.begin(), KEY_INFO_PREFIX.end());
    keyInfo.insert(keyInfo.end(), receiverPoint->begin(), receiverPoint->end());
    keyInfo.insert(keyInfo.end(), senderPoint->begin(), senderPoint->end());

    SecretBytes<ECDH_SECRET_BYTES> sharedSecret;
    SecretBytes<KEY_MATERIAL_BYTES> keyMaterial;
    SecretBytes<CONTENT_KEY_BYTES> contentKey;
    SecretBytes<NONCE_BYTES> nonce;
    const bool isDerived = DeriveSharedSecret(senderKey, receiverKey->get(), sharedSecret.Bytes) && Hkdf(*auth, sharedSecret.Bytes, keyInfo, keyMaterial.Bytes) && Hkdf(salt, keyMaterial.Bytes, AsBytes(CONTENT_KEY_INFO), contentKey.Bytes) && Hkdf(salt, keyMaterial.Bytes, AsBytes(NONCE_INFO), nonce.Bytes);
    SecureZero(*auth);
    if (!isDerived)
    {
        return Fail("could not derive the keys of the message");
    }

    // The header of RFC 8188 section 2.1: salt, record size (big-endian), length of the key id, the sender's public key
    std::vector<uint8_t> body(salt.begin(), salt.end());
    for (uint32_t shift = 32; shift > 0; shift -= 8)
    {
        body.push_back(static_cast<uint8_t>(RECORD_SIZE >> (shift - 8)));
    }
    body.push_back(static_cast<uint8_t>(senderPoint->size()));
    body.insert(body.end(), senderPoint->begin(), senderPoint->end());

    // One record: the message, then the delimiter of the last record, without padding
    std::vector<uint8_t> record(plaintext.begin(), plaintext.end());
    record.push_back(LAST_RECORD_DELIMITER);

    const size_t headerSize = body.size();
    body.resize(headerSize + record.size() + TAG_BYTES);
    const bool isEncrypted = EncryptAes128Gcm(contentKey.Bytes, nonce.Bytes, record, std::span<uint8_t>(body).subspan(headerSize));
    SecureZero(record);
    if (!isEncrypted)
    {
        return Fail("could not encrypt the message");
    }

    return body;
}

} // namespace QuikPush

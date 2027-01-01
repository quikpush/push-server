// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#include <pushserver/push/p256.hpp>

#include <pushserver/utils/error.hpp>
#include <pushserver/utils/secret.hpp>

#include <openssl/bn.h>
#include <openssl/core_names.h>
#include <openssl/ec.h>
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/obj_mac.h>
#include <openssl/params.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <span>
#include <string>

namespace QuikPush
{

namespace
{

constexpr uint8_t UNCOMPRESSED_POINT = 0x04;

using KeyContext = std::unique_ptr<EVP_PKEY_CTX, decltype(&EVP_PKEY_CTX_free)>;

// A refused key leaves errors in the thread's queue, which a later TLS call on this thread would read as its own
std::unexpected<Error> Refuse(const char* const message)
{
    ERR_clear_error();
    return std::unexpected(Error{ message });
}

/**
 * @brief Makes a key from a public point, and from a private number too when there is one.
 * @param privateNumber The number in the byte order of the machine, or empty for a public key.
 */
EvpKey CreateKey(std::span<const uint8_t> point, std::span<uint8_t> privateNumber)
{
    // OSSL_PARAM takes pointers to non-const data, although EVP_PKEY_fromdata only reads it
    std::string group = "prime256v1";
    P256PublicKey publicPoint{};
    std::ranges::copy(point, publicPoint.begin());

    std::array<OSSL_PARAM, 4> parameters = {
        OSSL_PARAM_construct_utf8_string(OSSL_PKEY_PARAM_GROUP_NAME, group.data(), 0),
        OSSL_PARAM_construct_octet_string(OSSL_PKEY_PARAM_PUB_KEY, publicPoint.data(), publicPoint.size()),
        OSSL_PARAM_construct_end(),
        OSSL_PARAM_construct_end()
    };
    if (!privateNumber.empty())
    {
        parameters[2] = OSSL_PARAM_construct_BN(OSSL_PKEY_PARAM_PRIV_KEY, privateNumber.data(), privateNumber.size());
    }

    const KeyContext context(EVP_PKEY_CTX_new_from_name(nullptr, "EC", nullptr), &EVP_PKEY_CTX_free);
    const int selection = privateNumber.empty() ? EVP_PKEY_PUBLIC_KEY : EVP_PKEY_KEYPAIR;
    EVP_PKEY* key = nullptr;
    if (context == nullptr || EVP_PKEY_fromdata_init(context.get()) != 1 || EVP_PKEY_fromdata(context.get(), &key, selection, parameters.data()) != 1)
    {
        key = nullptr;
    }

    return EvpKey(key, &EVP_PKEY_free);
}

} // namespace

std::expected<EvpKey, Error> LoadP256PublicKey(std::span<const uint8_t> point)
{
    constexpr const char* message = "not an uncompressed P-256 public key of 65 bytes";
    if (point.size() != P256_PUBLIC_KEY_BYTES || point.front() != UNCOMPRESSED_POINT)
    {
        return Refuse(message);
    }

    EvpKey key = CreateKey(point, std::span<uint8_t>());
    if (key == nullptr)
    {
        return Refuse(message);
    }

    const KeyContext check(EVP_PKEY_CTX_new_from_pkey(nullptr, key.get(), nullptr), &EVP_PKEY_CTX_free);
    if (check == nullptr || EVP_PKEY_public_check(check.get()) != 1)
    {
        return Refuse(message);
    }

    return key;
}

std::expected<EvpKey, Error> LoadP256PrivateKey(std::span<const uint8_t> scalar)
{
    constexpr const char* message = "not a P-256 private key of 32 bytes";
    if (scalar.size() != P256_PRIVATE_KEY_BYTES)
    {
        return Refuse(message);
    }

    // EVP has no way to derive the public point, so this one step uses the curve itself
    const std::unique_ptr<EC_GROUP, decltype(&EC_GROUP_free)> group(EC_GROUP_new_by_curve_name(NID_X9_62_prime256v1), &EC_GROUP_free);
    const std::unique_ptr<BIGNUM, decltype(&BN_clear_free)> number(BN_secure_new(), &BN_clear_free);
    if (group == nullptr || number == nullptr || BN_bin2bn(scalar.data(), static_cast<int>(scalar.size()), number.get()) == nullptr)
    {
        return Refuse("could not prepare a P-256 private key");
    }

    if (BN_is_zero(number.get()) == 1 || BN_cmp(number.get(), EC_GROUP_get0_order(group.get())) >= 0)
    {
        return Refuse(message);
    }

    const std::unique_ptr<EC_POINT, decltype(&EC_POINT_free)> point(EC_POINT_new(group.get()), &EC_POINT_free);
    P256PublicKey publicKey{};
    SecretBytes<P256_PRIVATE_KEY_BYTES> nativeNumber;
    if (point == nullptr || EC_POINT_mul(group.get(), point.get(), number.get(), nullptr, nullptr, nullptr) != 1 || EC_POINT_point2oct(group.get(), point.get(), POINT_CONVERSION_UNCOMPRESSED, publicKey.data(), publicKey.size(), nullptr) != publicKey.size() || BN_bn2nativepad(number.get(), nativeNumber.Bytes.data(), static_cast<int>(nativeNumber.Bytes.size())) < 0)
    {
        return Refuse("could not derive the P-256 public key");
    }

    EvpKey key = CreateKey(publicKey, nativeNumber.Bytes);
    if (key == nullptr)
    {
        return Refuse("could not load the P-256 private key");
    }

    return key;
}

std::expected<EvpKey, Error> GenerateP256Key()
{
    const KeyContext context(EVP_PKEY_CTX_new_from_name(nullptr, "EC", nullptr), &EVP_PKEY_CTX_free);
    EVP_PKEY* key = nullptr;
    if (context == nullptr || EVP_PKEY_keygen_init(context.get()) != 1 || EVP_PKEY_CTX_set_group_name(context.get(), "prime256v1") != 1 || EVP_PKEY_generate(context.get(), &key) != 1)
    {
        return Refuse("could not generate a P-256 key");
    }

    return EvpKey(key, &EVP_PKEY_free);
}

std::expected<P256PublicKey, Error> GetP256PublicKey(const EVP_PKEY* const key)
{
    P256PublicKey publicKey{};
    size_t length = 0;
    if (EVP_PKEY_get_octet_string_param(key, OSSL_PKEY_PARAM_PUB_KEY, publicKey.data(), publicKey.size(), &length) != 1 || length != publicKey.size() || publicKey.front() != UNCOMPRESSED_POINT)
    {
        return Refuse("could not read the P-256 public key");
    }

    return publicKey;
}

} // namespace QuikPush

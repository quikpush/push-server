// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#include <pushserver/push/serviceaccountjwt.hpp>

#include <pushserver/utils/base64.hpp>
#include <pushserver/utils/error.hpp>
#include <pushserver/utils/secret.hpp>

#include <nlohmann/json.hpp>
#include <nlohmann/json_fwd.hpp>
#include <openssl/bio.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/types.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <fstream>
#include <ios>
#include <iterator>
#include <memory>
#include <string>
#include <vector>

namespace QuikPush
{

namespace
{

using PrivateKey = std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)>;

constexpr int64_t JWT_LIFETIME_SECONDS = 3600;

std::expected<PrivateKey, Error> ReadPrivateKey(const std::filesystem::path& path)
{
    std::ifstream file(path, std::ios::binary);
    if (!file)
    {
        return std::unexpected(Error{ "could not open the FCM private key file " + path.string() });
    }

    std::string pem{ std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>() };
    const std::unique_ptr<BIO, decltype(&BIO_free)> bio(BIO_new_mem_buf(pem.data(), static_cast<int>(pem.size())), &BIO_free);

    // The empty passphrase makes an encrypted key fail instead of prompting on the terminal
    std::string passphrase;
    PrivateKey key(nullptr, &EVP_PKEY_free);
    if (bio != nullptr)
    {
        key.reset(PEM_read_bio_PrivateKey(bio.get(), nullptr, nullptr, passphrase.data()));
    }
    SecureZero(pem);

    if (key == nullptr || EVP_PKEY_is_a(key.get(), "RSA") != 1)
    {
        return std::unexpected(Error{ "the FCM private key file " + path.string() + " does not hold an RSA key in PEM format" });
    }

    return key;
}

std::expected<std::vector<uint8_t>, Error> SignRs256(const std::string& data, EVP_PKEY* const key)
{
    const std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> context(EVP_MD_CTX_new(), &EVP_MD_CTX_free);
    if (context == nullptr || EVP_DigestSignInit(context.get(), nullptr, EVP_sha256(), nullptr, key) != 1)
    {
        return std::unexpected(Error{ "could not start signing with the FCM private key" });
    }

    const unsigned char* const bytes = reinterpret_cast<const unsigned char*>(data.data()); // OpenSSL takes unsigned bytes
    size_t signatureLength = 0;
    if (EVP_DigestSign(context.get(), nullptr, &signatureLength, bytes, data.size()) != 1)
    {
        return std::unexpected(Error{ "could not size a signature for the FCM private key" });
    }

    std::vector<uint8_t> signature(signatureLength);
    if (EVP_DigestSign(context.get(), signature.data(), &signatureLength, bytes, data.size()) != 1)
    {
        return std::unexpected(Error{ "could not sign with the FCM private key" });
    }

    signature.resize(signatureLength);
    return signature;
}

} // namespace

std::expected<std::string, Error> CreateServiceAccountJwt(const std::string& clientEmail, const std::filesystem::path& privateKeyPath, std::chrono::system_clock::time_point issuedAt)
{
    const std::expected<PrivateKey, Error> key = ReadPrivateKey(privateKeyPath);
    if (!key.has_value())
    {
        return std::unexpected(key.error());
    }

    const int64_t issuedAtSeconds = std::chrono::duration_cast<std::chrono::seconds>(issuedAt.time_since_epoch()).count();
    const nlohmann::json header = { { "alg", "RS256" }, { "typ", "JWT" } };

    nlohmann::json claims;
    claims["iss"] = clientEmail;
    claims["scope"] = "https://www.googleapis.com/auth/firebase.messaging";
    claims["aud"] = "https://oauth2.googleapis.com/token";
    claims["iat"] = issuedAtSeconds;
    claims["exp"] = issuedAtSeconds + JWT_LIFETIME_SECONDS;

    const std::string unsignedJwt = EncodeBase64Url(header.dump()) + "." + EncodeBase64Url(claims.dump());
    const std::expected<std::vector<uint8_t>, Error> signature = SignRs256(unsignedJwt, key->get());
    if (!signature.has_value())
    {
        return std::unexpected(signature.error());
    }

    return unsignedJwt + "." + EncodeBase64Url(*signature);
}

} // namespace QuikPush

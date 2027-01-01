// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#include <pushserver/push/vapidsigner.hpp>

#include <pushserver/options.hpp>
#include <pushserver/push/p256.hpp>
#include <pushserver/utils/base64.hpp>
#include <pushserver/utils/error.hpp>
#include <pushserver/utils/secret.hpp>

#include <nlohmann/json.hpp>
#include <nlohmann/json_fwd.hpp>
#include <openssl/bn.h>
#include <openssl/ec.h>
#include <openssl/err.h>
#include <openssl/evp.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace QuikPush
{

namespace
{

constexpr std::chrono::hours TOKEN_LIFETIME(12);
constexpr std::chrono::hours MIN_REMAINING_LIFETIME(1);
constexpr std::chrono::hours MAX_REMAINING_LIFETIME(24); // push services refuse a token that expires later (RFC 8292 section 2)
constexpr size_t SIGNATURE_PART_BYTES = 32;

using Es256Signature = std::array<uint8_t, 2 * SIGNATURE_PART_BYTES>;

// A token that expires too soon, or, when the clock went back, too late, is not used
bool IsUsable(std::chrono::sys_seconds expiresAt, std::chrono::sys_seconds now)
{
    return expiresAt - now >= MIN_REMAINING_LIFETIME && expiresAt - now <= MAX_REMAINING_LIFETIME;
}

std::unexpected<Error> Fail()
{
    // Left in the thread's queue, OpenSSL's errors would be read as those of a later TLS call on this thread
    ERR_clear_error();
    return std::unexpected(Error{ "could not sign a VAPID token" });
}

// ES256 is the two numbers of the signature, 32 bytes each (RFC 7518 section 3.4), while OpenSSL writes them in DER
std::expected<Es256Signature, Error> SignEs256(const std::string& data, EVP_PKEY* const key)
{
    const std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> context(EVP_MD_CTX_new(), &EVP_MD_CTX_free);
    const unsigned char* const bytes = reinterpret_cast<const unsigned char*>(data.data()); // OpenSSL takes unsigned bytes
    size_t derLength = 0;
    if (context == nullptr || EVP_DigestSignInit(context.get(), nullptr, EVP_sha256(), nullptr, key) != 1 || EVP_DigestSign(context.get(), nullptr, &derLength, bytes, data.size()) != 1)
    {
        return Fail();
    }

    std::vector<uint8_t> der(derLength);
    if (EVP_DigestSign(context.get(), der.data(), &derLength, bytes, data.size()) != 1)
    {
        return Fail();
    }

    const unsigned char* position = der.data();
    const std::unique_ptr<ECDSA_SIG, decltype(&ECDSA_SIG_free)> parsed(d2i_ECDSA_SIG(nullptr, &position, static_cast<long>(derLength)), &ECDSA_SIG_free);
    Es256Signature signature{};
    if (parsed == nullptr || BN_bn2binpad(ECDSA_SIG_get0_r(parsed.get()), signature.data(), SIGNATURE_PART_BYTES) != SIGNATURE_PART_BYTES || BN_bn2binpad(ECDSA_SIG_get0_s(parsed.get()), signature.data() + SIGNATURE_PART_BYTES, SIGNATURE_PART_BYTES) != SIGNATURE_PART_BYTES)
    {
        return Fail();
    }

    return signature;
}

} // namespace

std::expected<std::unique_ptr<VapidSigner>, Error> VapidSigner::Create(const Options::VapidConfig& options)
{
    std::optional<std::vector<uint8_t>> scalar = DecodeBase64Url(options.PrivateKey);
    if (!scalar.has_value())
    {
        return std::unexpected(Error{ "the VAPID private key is not base64url" });
    }

    std::expected<EvpKey, Error> key = LoadP256PrivateKey(*scalar);
    SecureZero(*scalar);
    if (!key.has_value())
    {
        return std::unexpected(Error{ "the VAPID private key cannot be used: " + key.error().Message });
    }

    const std::expected<P256PublicKey, Error> publicKey = GetP256PublicKey(key->get());
    if (!publicKey.has_value())
    {
        return std::unexpected(publicKey.error());
    }

    return std::make_unique<VapidSigner>(std::move(*key), EncodeBase64Url(*publicKey), options.Subject);
}

VapidSigner::VapidSigner(EvpKey key, std::string publicKey, std::string subject)
    : m_Key(std::move(key))
    , m_PublicKey(std::move(publicKey))
    , m_Subject(std::move(subject))
    , m_Uses(0)
{
}

std::expected<std::string, Error> VapidSigner::CreateAuthorization(const std::string& origin, std::chrono::system_clock::time_point now)
{
    const std::chrono::sys_seconds seconds = std::chrono::floor<std::chrono::seconds>(now);

    // Signing takes microseconds, so it is done under the lock, and concurrent sends get the same token
    const std::scoped_lock lock(m_Lock);
    const auto cached = m_Tokens.find(origin);
    if (cached != m_Tokens.end() && IsUsable(cached->second.ExpiresAt, seconds))
    {
        cached->second.LastUse = ++m_Uses;
        return cached->second.Authorization;
    }

    const std::chrono::sys_seconds expiresAt = seconds + TOKEN_LIFETIME;
    std::expected<std::string, Error> token = SignToken(origin, expiresAt);
    if (!token.has_value())
    {
        return std::unexpected(token.error());
    }

    if (cached == m_Tokens.end() && m_Tokens.size() >= MAX_CACHED_VAPID_TOKENS)
    {
        Evict(seconds);
    }

    std::string authorization = "vapid t=" + *token + ", k=" + m_PublicKey;
    m_Tokens.insert_or_assign(origin, CachedToken{ .Authorization = authorization, .ExpiresAt = expiresAt, .LastUse = ++m_Uses });
    return authorization;
}

std::expected<std::string, Error> VapidSigner::SignToken(const std::string& origin, std::chrono::sys_seconds expiresAt) const
{
    const nlohmann::json header = { { "typ", "JWT" }, { "alg", "ES256" } };

    nlohmann::json claims;
    claims["aud"] = origin;
    claims["exp"] = expiresAt.time_since_epoch().count();
    claims["sub"] = m_Subject;

    const std::string unsignedJwt = EncodeBase64Url(header.dump()) + "." + EncodeBase64Url(claims.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace));
    const std::expected<Es256Signature, Error> signature = SignEs256(unsignedJwt, m_Key.get());
    if (!signature.has_value())
    {
        return std::unexpected(signature.error());
    }

    return unsignedJwt + "." + EncodeBase64Url(*signature);
}

void VapidSigner::Evict(std::chrono::sys_seconds now)
{
    std::erase_if(m_Tokens, [now](const auto& entry) { return !IsUsable(entry.second.ExpiresAt, now); });
    if (m_Tokens.size() < MAX_CACHED_VAPID_TOKENS)
    {
        return;
    }

    const auto leastRecentlyUsed = std::ranges::min_element(m_Tokens, {}, [](const auto& entry) { return entry.second.LastUse; });
    m_Tokens.erase(leastRecentlyUsed);
}

} // namespace QuikPush

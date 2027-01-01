// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#pragma once

#include <pushserver/options.hpp>
#include <pushserver/push/p256.hpp>
#include <pushserver/utils/error.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <map>
#include <memory>
#include <mutex>
#include <string>

namespace QuikPush
{

/**
 * @brief How many origins a VapidSigner keeps a token for. A wildcard host of a push service lets users make up origins,
 *        so the cache must have a bound. The least recently used token is dropped, so that made-up origins do not push out
 *        those in use, which would have them signed more often than push services like.
 */
constexpr size_t MAX_CACHED_VAPID_TOKENS = 1000;

/**
 * @brief Identifies the server to push services with VAPID (RFC 8292). Thread-safe.
 *
 * A token is signed once for each origin and reused, as push services ask, until it has under an hour left.
 */
class VapidSigner final
{
public:
    /**
     * @brief Creates a signer from the [vapid] options.
     * @return The signer, or an Error when the private key cannot be loaded. It never quotes the key.
     */
    [[nodiscard]] static std::expected<std::unique_ptr<VapidSigner>, Error> Create(const Options::VapidConfig& options);

    /**
     * @brief Use Create.
     * @param key The P-256 key pair.
     * @param publicKey Its public key in unpadded base64url.
     * @param subject The contact that the tokens name.
     */
    VapidSigner(EvpKey key, std::string publicKey, std::string subject);

    /**
     * @brief The value of the Authorization header for a request to a push service: "vapid t=<token>, k=<public key>".
     *        It is a credential.
     * @param origin The origin of the endpoint, such as "https://fcm.googleapis.com".
     * @param now The current time.
     * @return The value, or an Error when signing fails.
     */
    [[nodiscard]] std::expected<std::string, Error> CreateAuthorization(const std::string& origin, std::chrono::system_clock::time_point now);

private:
    struct CachedToken
    {
        std::string Authorization;
        std::chrono::sys_seconds ExpiresAt{};
        uint64_t LastUse = 0; // the higher, the later; a count, so that the clock cannot confuse the order
    };

    [[nodiscard]] std::expected<std::string, Error> SignToken(const std::string& origin, std::chrono::sys_seconds expiresAt) const;

    /**
     * @brief Makes room for one more token. The caller holds m_Lock.
     */
    void Evict(std::chrono::sys_seconds now);

    EvpKey m_Key;
    std::string m_PublicKey;
    std::string m_Subject;

    std::mutex m_Lock; // guards m_Tokens and m_Uses
    std::map<std::string, CachedToken> m_Tokens; // by origin
    uint64_t m_Uses;
};

} // namespace QuikPush

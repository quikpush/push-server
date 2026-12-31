// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#pragma once

#include <pushserver/push/webpushsubscription.hpp>
#include <pushserver/utils/error.hpp>

#include <openssl/evp.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <string_view>
#include <vector>

namespace QuikPush
{

/**
 * @brief The most plaintext of one push: a push service takes 4096 bytes, of which the header, the delimiter and the tag
 *        need 103 (RFC 8291 section 4).
 */
constexpr size_t WEB_PUSH_MAX_PLAINTEXT_BYTES = 3993;

/**
 * @brief The random salt of one message.
 */
using WebPushSalt = std::array<uint8_t, 16>;

/**
 * @brief Encrypts a push message for one browser (RFC 8291) with a new key pair and salt.
 * @param subscription The browser's subscription; its keys are used, not its endpoint.
 * @param plaintext The message, at most WEB_PUSH_MAX_PLAINTEXT_BYTES.
 * @return The complete request body in the aes128gcm content coding (RFC 8188), or an Error.
 */
[[nodiscard]] std::expected<std::vector<uint8_t>, Error> EncryptWebPushMessage(const WebPushSubscription& subscription, std::string_view plaintext);

/**
 * @brief Like EncryptWebPushMessage with a given key pair and salt, so that the example of RFC 8291 can be tested.
 *
 * Never use a key pair or a salt for a second message: the same key and nonce would then encrypt both, which reveals
 * their contents and lets messages be forged. Everything but the tests calls EncryptWebPushMessage.
 *
 * @param senderKey A P-256 key pair; not changed, OpenSSL only takes it as non-const.
 */
[[nodiscard]] std::expected<std::vector<uint8_t>, Error> EncryptWebPushMessageWith(const WebPushSubscription& subscription, std::string_view plaintext, EVP_PKEY* senderKey, const WebPushSalt& salt);

} // namespace QuikPush

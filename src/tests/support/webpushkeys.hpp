// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#pragma once

#include <pushserver/push/vapidsigner.hpp>
#include <pushserver/push/webpushsubscription.hpp>

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

// The published keys of the example in RFC 8291 section 5 and appendix A, so no test needs a secret of its own
namespace QuikPush::Tests
{

// The browser's side
constexpr const char* RECEIVER_PRIVATE_KEY = "q1dXpw3UpT5VOmu_cf_v6ih07Aems3njxI-JWgLcM94";
constexpr const char* RECEIVER_PUBLIC_KEY = "BCVxsr7N_eNgVRqvHtD0zTZsEc6-VV-JvLexhqUzORcxaOzi6-AYWXvTBHm4bjyPjs7Vd8pZGH6SRpkNtoIAiw4";
constexpr const char* RECEIVER_AUTH = "BTBZMqHH6r4Tts7J_aSIgg";

// The sender's key pair of the example, which the tests use as the server's VAPID key pair
constexpr const char* TEST_VAPID_PRIVATE_KEY = "yfWPiYE-n46HLnH0KqZOF1fJJU3MYrct3AELtAQ-oRw";
constexpr const char* TEST_VAPID_PUBLIC_KEY = "BP4z9KsN6nGRTbVYI_c7VJSPQTBtkgcy27mlmlMoZIIgDll6e3vCYLocInmYWAmS6TlzAC8wEqKK6PBru3jl7A8";

/**
 * @brief A subscription of the browser with the keys above.
 */
[[nodiscard]] WebPushSubscription TestSubscription(const std::string& endpoint);

/**
 * @brief A signer with the VAPID key pair above.
 */
[[nodiscard]] std::shared_ptr<VapidSigner> CreateTestVapidSigner();

/**
 * @brief Decrypts as the browser does, following the pseudocode of RFC 8291 section 3.4 with HMAC.
 * @return The plaintext, or std::nullopt when the body cannot be decrypted.
 */
[[nodiscard]] std::optional<std::string> DecryptWebPushBody(const std::vector<uint8_t>& body);

} // namespace QuikPush::Tests

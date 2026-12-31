// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#pragma once

#include <pushserver/net/url.hpp>
#include <pushserver/utils/error.hpp>

#include <nlohmann/json_fwd.hpp>

#include <expected>
#include <string>
#include <string_view>

namespace QuikPush
{

/**
 * @brief Where and how to send to one browser with Web Push (RFC 8030 and RFC 8291).
 *
 * The endpoint is a secret address: anyone who has it can try to send to the browser, so it is never logged.
 */
struct WebPushSubscription
{
    std::string Endpoint; // an https URL of a known push service
    std::string P256dh;   // the browser's P-256 public key, unpadded base64url
    std::string Auth;     // the authentication secret, unpadded base64url

    bool operator==(const WebPushSubscription&) const = default;
};

/**
 * @brief Checks a push endpoint and splits it. The server sends requests there, so only known push services pass.
 * @return The origin ("https://host", in lowercase) and the path with its query, unchanged, or an Error that does not
 *         quote the endpoint.
 */
[[nodiscard]] std::expected<Url, Error> ParseWebPushEndpoint(std::string_view endpoint);

/**
 * @brief Parses and checks a subscription as the browser's PushSubscription.toJSON() gives it.
 *
 * expirationTime and unknown members are ignored.
 *
 * @return The subscription, or an Error to show the caller. It names the invalid field, as a member of "extra", and
 *         never quotes its value.
 */
[[nodiscard]] std::expected<WebPushSubscription, Error> ParseWebPushSubscription(const nlohmann::json& extra);

} // namespace QuikPush

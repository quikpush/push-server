// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#pragma once

#include <pushserver/net/httpclientpool.hpp>

#include <drogon/utils/coroutine.h>

#include <string>

namespace QuikPush
{

/**
 * @brief The HTTP calls PushServer makes to Google: the OAuth token exchange and the FCM v1 send.
 *
 * PushServer builds the JWT assertion and the message payload and interprets the status; the transport only moves
 * bytes. Tests script the responses.
 */
class IFcmTransport
{
public:
    virtual ~IFcmTransport() = default;

    /**
     * @brief Exchanges a signed JWT assertion for an OAuth access token (jwt-bearer grant).
     * @param assertion The signed JWT; it is a credential and is never logged.
     * @return The token endpoint's response; on success its body is JSON with an access_token field.
     */
    [[nodiscard]] virtual drogon::Task<HttpResult> FetchAccessToken(std::string assertion) = 0;

    /**
     * @brief Posts one message to the FCM v1 messages:send endpoint.
     * @param accessToken The OAuth bearer token; it is never logged.
     * @param projectId The Firebase project id that forms the endpoint's path.
     * @param payloadJson The serialized {"message": {...}} request body, which carries the device token.
     * @return FCM's response; 2xx means the message was accepted.
     */
    [[nodiscard]] virtual drogon::Task<HttpResult> SendFcmMessage(std::string accessToken, std::string projectId, std::string payloadJson) = 0;
};

} // namespace QuikPush

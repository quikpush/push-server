// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#pragma once

#include <pushserver/net/httpclientpool.hpp>
#include <pushserver/net/url.hpp>

#include <drogon/utils/coroutine.h>

#include <cstdint>
#include <string>
#include <vector>

namespace QuikPush
{

/**
 * @brief The HTTP call PushServer makes to a browser's push service (RFC 8030).
 *
 * PushServer checks the endpoint, encrypts the message, signs the token and interprets the status; the transport only
 * moves bytes. Tests script the responses.
 */
class IWebPushTransport
{
public:
    virtual ~IWebPushTransport() = default;

    /**
     * @brief Posts one encrypted message to a push endpoint.
     * @param endpoint The origin and the path with its query. The transport sends wherever it says, so the caller must
     *                 have checked it with ParseWebPushEndpoint. It is a secret address and is never logged.
     * @param authorization The value of the Authorization header; it is a credential and is never logged.
     * @param body The message in the aes128gcm content coding.
     * @return The push service's response; 2xx means that it accepted the message.
     */
    [[nodiscard]] virtual drogon::Task<HttpResult> Send(Url endpoint, std::string authorization, std::vector<uint8_t> body) = 0;
};

} // namespace QuikPush

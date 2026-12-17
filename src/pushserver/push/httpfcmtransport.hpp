// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#pragma once

#include <pushserver/net/httpclientpool.hpp>
#include <pushserver/push/ifcmtransport.hpp>

#include <string>

namespace QuikPush
{

/**
 * @brief IFcmTransport that talks to Google over HTTPS.
 */
class HttpFcmTransport final : public IFcmTransport
{
public:
    static constexpr const char* GOOGLE_OAUTH_ORIGIN = "https://oauth2.googleapis.com";
    static constexpr const char* GOOGLE_FCM_ORIGIN = "https://fcm.googleapis.com";

    /**
     * @param oauthOrigin The OAuth server; GOOGLE_OAUTH_ORIGIN except in tests.
     * @param fcmOrigin The FCM server; GOOGLE_FCM_ORIGIN except in tests.
     * @param loops Started event loops for the HTTP clients; they must outlive the transport.
     */
    HttpFcmTransport(const std::string& oauthOrigin, const std::string& fcmOrigin, trantor::EventLoopThreadPool& loops);

    [[nodiscard]] drogon::Task<HttpResult> FetchAccessToken(std::string assertion) override;
    [[nodiscard]] drogon::Task<HttpResult> SendFcmMessage(std::string accessToken, std::string projectId, std::string payloadJson) override;

private:
    HttpClientPool m_OauthClients;
    HttpClientPool m_FcmClients;
};

} // namespace QuikPush

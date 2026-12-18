// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#pragma once

#include <pushserver/push/ifcmtransport.hpp>

#include <tests/support/gate.hpp>

#include <deque>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <vector>

namespace QuikPush::Tests
{

/**
 * @brief One SendFcmMessage call as the fake received it.
 */
struct RecordedFcmSend
{
    std::string AccessToken;
    std::string ProjectId;
    std::string DeviceToken;
    std::string PayloadJson;
};

/**
 * @brief IFcmTransport that records every call and answers from scripted responses. Thread-safe.
 *
 * Sends are scripted per device token and token fetches in order; once a script runs out the answer is 200 (for a
 * token fetch, with access_token "fake-token-N").
 */
class FakeFcmTransport final : public IFcmTransport
{
public:
    [[nodiscard]] drogon::Task<HttpResult> FetchAccessToken(std::string assertion) override;
    [[nodiscard]] drogon::Task<HttpResult> SendFcmMessage(std::string accessToken, std::string projectId, std::string payloadJson) override;

    /**
     * @brief Queues the answer to the next send addressed to a device token.
     */
    void QueueSendResponse(const std::string& deviceToken, const HttpResult& response);

    /**
     * @brief Queues the answer to the next token fetch.
     */
    void QueueTokenResponse(const HttpResult& response);

    /**
     * @brief Answers 401 to every send that carries the given access token, ahead of any scripted response.
     */
    void RejectAccessToken(const std::string& accessToken);

    /**
     * @brief The gate every token fetch waits at, after it was recorded.
     */
    [[nodiscard]] Gate& TokenGate();

    /**
     * @brief The gate every send waits at, after it was recorded.
     */
    [[nodiscard]] Gate& SendGate();

    [[nodiscard]] std::vector<RecordedFcmSend> GetSends() const;

    /**
     * @brief The device tokens sent to, sorted.
     */
    [[nodiscard]] std::vector<std::string> GetSentDeviceTokens() const;

    [[nodiscard]] std::vector<std::string> GetAssertions() const;

    void ClearRecords();

private:
    Gate m_TokenGate;
    Gate m_SendGate;

    mutable std::mutex m_Lock; // guards everything below
    std::map<std::string, std::deque<HttpResult>> m_SendResponses;
    std::deque<HttpResult> m_TokenResponses;
    std::set<std::string> m_RejectedAccessTokens;
    std::vector<RecordedFcmSend> m_Sends;
    std::vector<std::string> m_Assertions;
};

} // namespace QuikPush::Tests

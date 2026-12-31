// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#pragma once

#include <pushserver/net/httpclientpool.hpp>
#include <pushserver/net/url.hpp>
#include <pushserver/push/iwebpushtransport.hpp>

#include <cstdint>
#include <deque>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace QuikPush::Tests
{

/**
 * @brief One Send call as the fake received it.
 */
struct RecordedWebPushSend
{
    Url Endpoint;
    std::string Authorization;
    std::vector<uint8_t> Body;
};

/**
 * @brief IWebPushTransport that records every call and answers from scripted responses. Thread-safe.
 *
 * Responses are scripted per endpoint path; once a script runs out the answer is 201, as push services give.
 */
class FakeWebPushTransport final : public IWebPushTransport
{
public:
    [[nodiscard]] drogon::Task<HttpResult> Send(Url endpoint, std::string authorization, std::vector<uint8_t> body) override;

    /**
     * @brief Queues the answer to the next send to an endpoint path.
     */
    void QueueSendResponse(const std::string& path, const HttpResult& response);

    [[nodiscard]] std::vector<RecordedWebPushSend> GetSends() const;

    /**
     * @brief The endpoint paths sent to, sorted.
     */
    [[nodiscard]] std::vector<std::string> GetSentPaths() const;

private:
    mutable std::mutex m_Lock; // guards everything below
    std::map<std::string, std::deque<HttpResult>> m_SendResponses;
    std::vector<RecordedWebPushSend> m_Sends;
};

} // namespace QuikPush::Tests

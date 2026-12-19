// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#include <tests/support/fakefcmtransport.hpp>

#include <pushserver/net/httpclientpool.hpp>

#include <drogon/utils/coroutine.h>
#include <nlohmann/json.hpp>
#include <nlohmann/json_fwd.hpp>

#include <algorithm>
#include <cstddef>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace QuikPush::Tests
{

drogon::Task<HttpResult> FakeFcmTransport::FetchAccessToken(std::string assertion)
{
    size_t fetchNumber = 0;
    {
        const std::scoped_lock lock(m_Lock);
        m_Assertions.push_back(assertion);
        fetchNumber = m_Assertions.size();
    }
    co_await m_TokenGate.Pass();

    const std::scoped_lock lock(m_Lock);
    if (!m_TokenResponses.empty())
    {
        const HttpResult response = m_TokenResponses.front();
        m_TokenResponses.pop_front();
        co_return response;
    }

    nlohmann::json body;
    body["access_token"] = "fake-token-" + std::to_string(fetchNumber);
    body["token_type"] = "Bearer";
    body["expires_in"] = 3599;
    co_return HttpResult{ .Status = 200, .Body = body.dump() };
}

drogon::Task<HttpResult> FakeFcmTransport::SendFcmMessage(std::string accessToken, std::string projectId, std::string payloadJson)
{
    const nlohmann::json payload = nlohmann::json::parse(payloadJson);
    const std::string deviceToken = payload.at("message").at("token").get<std::string>();
    {
        const std::scoped_lock lock(m_Lock);
        m_Sends.push_back(RecordedFcmSend{ .AccessToken = accessToken, .ProjectId = projectId, .DeviceToken = deviceToken, .PayloadJson = payloadJson });
    }
    co_await m_SendGate.Pass();

    const std::scoped_lock lock(m_Lock);
    if (m_RejectedAccessTokens.contains(accessToken))
    {
        co_return HttpResult{ .Status = 401, .Body = R"({"error":{"code":401,"status":"UNAUTHENTICATED"}})" };
    }

    const auto it = m_SendResponses.find(deviceToken);
    if (it != m_SendResponses.end() && !it->second.empty())
    {
        const HttpResult response = it->second.front();
        it->second.pop_front();
        co_return response;
    }

    co_return HttpResult{ .Status = 200, .Body = R"({"name":"projects/test/messages/1"})" };
}

void FakeFcmTransport::QueueSendResponse(const std::string& deviceToken, const HttpResult& response)
{
    const std::scoped_lock lock(m_Lock);
    m_SendResponses[deviceToken].push_back(response);
}

void FakeFcmTransport::QueueTokenResponse(const HttpResult& response)
{
    const std::scoped_lock lock(m_Lock);
    m_TokenResponses.push_back(response);
}

void FakeFcmTransport::RejectAccessToken(const std::string& accessToken)
{
    const std::scoped_lock lock(m_Lock);
    m_RejectedAccessTokens.insert(accessToken);
}

Gate& FakeFcmTransport::TokenGate()
{
    return m_TokenGate;
}

Gate& FakeFcmTransport::SendGate()
{
    return m_SendGate;
}

std::vector<RecordedFcmSend> FakeFcmTransport::GetSends() const
{
    const std::scoped_lock lock(m_Lock);
    return m_Sends;
}

std::vector<std::string> FakeFcmTransport::GetSentDeviceTokens() const
{
    std::vector<std::string> deviceTokens;
    for (const RecordedFcmSend& send : GetSends())
    {
        deviceTokens.push_back(send.DeviceToken);
    }
    std::ranges::sort(deviceTokens);
    return deviceTokens;
}

std::vector<std::string> FakeFcmTransport::GetAssertions() const
{
    const std::scoped_lock lock(m_Lock);
    return m_Assertions;
}

void FakeFcmTransport::ClearRecords()
{
    const std::scoped_lock lock(m_Lock);
    m_Sends.clear();
    m_Assertions.clear();
}

} // namespace QuikPush::Tests

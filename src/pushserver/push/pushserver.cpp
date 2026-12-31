// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#include <pushserver/push/pushserver.hpp>

#include <pushserver/auth/isessionvalidator.hpp>
#include <pushserver/data/ipushdevicestore.hpp>
#include <pushserver/net/httpclientpool.hpp>
#include <pushserver/net/url.hpp>
#include <pushserver/options.hpp>
#include <pushserver/push/devicetokenhash.hpp>
#include <pushserver/push/ifcmtransport.hpp>
#include <pushserver/push/iwebpushtransport.hpp>
#include <pushserver/push/serviceaccountjwt.hpp>
#include <pushserver/push/vapidsigner.hpp>
#include <pushserver/push/webpushencryption.hpp>
#include <pushserver/push/webpushsubscription.hpp>
#include <pushserver/utils/error.hpp>
#include <pushserver/utils/json.hpp>
#include <pushserver/utils/logger.hpp>
#include <pushserver/utils/secret.hpp>

#include <drogon/utils/coroutine.h>
#include <fmt/format.h>
#include <nlohmann/json.hpp>
#include <nlohmann/json_fwd.hpp>
#include <stduuid/uuid.h>
#include <trantor/net/EventLoop.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace QuikPush
{

namespace
{

[[nodiscard]] bool HasString(const nlohmann::json& object, const char* const key, std::string_view expected)
{
    if (!object.is_object())
    {
        return false;
    }

    const auto it = object.find(key);
    return it != object.end() && it->is_string() && it->get_ref<const std::string&>() == expected;
}

/**
 * @brief Tells whether an FCM v1 error response says the registration token itself is no longer valid.
 *
 * FCM also answers INVALID_ARGUMENT to a payload it does not like, and the payload comes from the caller. So that code
 * counts only when the response names message.token as the invalid field; otherwise one bad push would remove every
 * device of a user.
 *
 * @param body The FCM error response body.
 */
[[nodiscard]] bool IsUnregisteredTokenError(std::string_view body)
{
    const std::expected<nlohmann::json, Error> response = ParseJsonObject(body);
    if (!response.has_value() || !response->contains("error"))
    {
        return false;
    }

    const nlohmann::json& error = response->at("error");
    if (!error.is_object() || !error.contains("details") || !error.at("details").is_array())
    {
        return false;
    }

    for (const nlohmann::json& detail : error.at("details"))
    {
        if (HasString(detail, "errorCode", "UNREGISTERED"))
        {
            return true;
        }

        if (!detail.is_object() || !detail.contains("fieldViolations") || !detail.at("fieldViolations").is_array())
        {
            continue;
        }

        const nlohmann::json& violations = detail.at("fieldViolations");
        if (std::ranges::any_of(violations, [](const nlohmann::json& violation) { return HasString(violation, "field", "message.token"); }))
        {
            return true;
        }
    }

    return false;
}

[[nodiscard]] bool IsSuccess(const HttpResult& response)
{
    return response.Status >= 200 && response.Status < 300;
}

[[nodiscard]] std::string BuildFcmPayload(const std::string& deviceToken, const PushData& data)
{
    nlohmann::json payload;
    nlohmann::json& message = payload["message"];
    message["token"] = deviceToken;
    message["android"]["priority"] = "high";
    message["data"] = data;
    return payload.dump();
}

} // namespace

std::string SerializePushData(const PushData& data)
{
    return nlohmann::json(data).dump();
}

PushServer::PushServer(const Options::PushConfig& options, std::shared_ptr<IFcmTransport> transport, std::shared_ptr<IWebPushTransport> webPushTransport, std::shared_ptr<VapidSigner> vapidSigner, std::shared_ptr<ISessionValidator> sessionValidator, std::shared_ptr<IPushDeviceStore> deviceStore, Logger& logger)
    : m_Options(options)
    , m_Transport(std::move(transport))
    , m_WebPushTransport(std::move(webPushTransport))
    , m_VapidSigner(std::move(vapidSigner))
    , m_SessionValidator(std::move(sessionValidator))
    , m_DeviceStore(std::move(deviceStore))
    , m_Logger(logger)
{
}

drogon::Task<SubscribeResult> PushServer::Subscribe(uuids::uuid userId, std::string deviceToken, std::string platform, std::string deviceName, std::optional<WebPushSubscription> subscription)
{
    const std::string identity = uuids::to_string(userId);
    const std::string deviceHash = HashDeviceToken(deviceToken);
    PushDevice device{ .DeviceName = deviceName, .DeviceToken = std::move(deviceToken), .Platform = std::move(platform), .LastSeen = std::chrono::system_clock::now(), .Subscription = std::move(subscription) };
    const PushDeviceUpsertResult result = co_await m_DeviceStore->UpsertDevice(deviceName, userId, std::move(device));

    switch (result)
    {
    case PushDeviceUpsertResult::Inserted:
        m_Logger.Info("[push] New device registration: {} for {}", deviceHash, identity);
        co_return SubscribeResult::Subscribed;
    case PushDeviceUpsertResult::Updated:
        m_Logger.Info("[push] Refreshed device registration: {} for {}", deviceHash, identity);
        co_return SubscribeResult::Subscribed;
    case PushDeviceUpsertResult::Failed:
        break;
    }

    // Reporting success here would leave the app believing it is registered while no push can reach it
    m_Logger.Error("[push] Could not store the device registration for {}", identity);
    co_return SubscribeResult::Unavailable;
}

drogon::Task<UnsubscribeResult> PushServer::Unsubscribe(uuids::uuid userId, std::string deviceToken)
{
    const std::string identity = uuids::to_string(userId);
    const std::string deviceHash = HashDeviceToken(deviceToken);
    const PushDeviceRemoveResult result = co_await m_DeviceStore->RemoveDevice(userId, std::move(deviceToken));

    switch (result)
    {
    case PushDeviceRemoveResult::Removed:
        m_Logger.Info("[push] Removed device registration: {} for {}", deviceHash, identity);
        co_return UnsubscribeResult::Unsubscribed;
    case PushDeviceRemoveResult::NotFound:
        co_return UnsubscribeResult::NotFound;
    case PushDeviceRemoveResult::Failed:
        break;
    }

    m_Logger.Error("[push] Could not remove a device registration for {}", identity);
    co_return UnsubscribeResult::Unavailable;
}

drogon::Task<std::expected<SendSummary, Error>> PushServer::SendToUser(uuids::uuid userId, PushData data, std::string excludeDeviceToken)
{
    // Read on every send, so devices registered through other instances are reached too
    const std::optional<std::vector<PushDevice>> devices = co_await m_DeviceStore->FindDevices(userId);
    if (!devices.has_value())
    {
        co_return std::unexpected(Error{ "the device store could not be read" });
    }

    const std::string identity = uuids::to_string(userId);
    const std::chrono::system_clock::time_point now = std::chrono::system_clock::now();
    const std::chrono::days deviceExpiry(m_Options.DeviceExpiryDays);

    const std::string message = SerializePushData(data); // what a browser receives

    SendSummary summary;
    for (const PushDevice& device : *devices)
    {
        if (!excludeDeviceToken.empty() && device.DeviceToken == excludeDeviceToken)
        {
            continue;
        }

        const std::string deviceHash = HashDeviceToken(device.DeviceToken);
        bool isGone = false;
        if (now - device.LastSeen >= deviceExpiry)
        {
            m_Logger.Info("[push] Removing expired device {} of {}", deviceHash, identity);
            isGone = true;
        }
        else if (device.Platform != "android" && !device.Subscription.has_value())
        {
            ++summary.Skipped;
        }
        else
        {
            DeviceSendResult result = DeviceSendResult::Failed;
            if (device.Platform == "android")
            {
                result = co_await SendToAndroidDevice(device.DeviceToken, data);
            }
            else
            {
                result = co_await SendToBrowser(*device.Subscription, message);
            }

            switch (result)
            {
            case DeviceSendResult::Sent:
                m_Logger.Debug("[push] Sent to device {} of {}", deviceHash, identity);
                ++summary.Sent;
                break;
            case DeviceSendResult::Gone:
                m_Logger.Info("[push] Removing device {} of {}, which its push service no longer knows", deviceHash, identity);
                isGone = true;
                break;
            case DeviceSendResult::Failed:
                m_Logger.Warn("[push] Could not send to device {} of {}", deviceHash, identity);
                ++summary.Failed;
                break;
            }
        }

        if (isGone)
        {
            // Counted even when the store fails here: the device gets no push, and the next send tries again
            static_cast<void>(co_await m_DeviceStore->RemoveDevice(userId, device.DeviceToken));
            ++summary.Removed;
        }
    }

    co_return summary;
}

drogon::Task<std::expected<void, Error>> PushServer::Login()
{
    std::expected<std::string, Error> assertion = CreateServiceAccountJwt(m_Options.ClientEmail, m_Options.FcmPrivateKeyPath, std::chrono::system_clock::now());
    if (!assertion.has_value())
    {
        co_return std::unexpected(assertion.error());
    }

    HttpResult response = co_await m_Transport->FetchAccessToken(std::move(*assertion));
    if (response.Status == 0)
    {
        co_return std::unexpected(Error{ "the OAuth token request failed: " + response.Body });
    }

    if (!IsSuccess(response))
    {
        co_return std::unexpected(Error{ fmt::format("the OAuth token request was answered with HTTP {}: {}", response.Status, response.Body) });
    }

    std::expected<nlohmann::json, Error> responseJson = ParseJsonObject(response.Body);
    SecureZero(response.Body);
    if (!responseJson.has_value() || !responseJson->contains("access_token") || !responseJson->at("access_token").is_string())
    {
        co_return std::unexpected(Error{ "the OAuth response did not contain an access_token" });
    }

    const std::scoped_lock lock(m_AccessTokenLock);
    SecureZero(m_AccessToken);
    m_AccessToken = std::move(responseJson->at("access_token").get_ref<std::string&>());
    co_return std::expected<void, Error>();
}

drogon::Task<PushServer::DeviceSendResult> PushServer::SendToAndroidDevice(std::string deviceToken, PushData data)
{
    const std::string payloadJson = BuildFcmPayload(deviceToken, data);

    std::string accessToken = CurrentAccessToken();
    HttpResult response = co_await m_Transport->SendFcmMessage(accessToken, m_Options.ProjectId, payloadJson);
    if (response.Status == 401)
    {
        const bool isRefreshed = co_await RefreshAccessToken(std::move(accessToken));
        if (!isRefreshed)
        {
            co_return DeviceSendResult::Failed;
        }

        // Retried once only: a second 401 falls through to the error handling below
        accessToken = CurrentAccessToken();
        response = co_await m_Transport->SendFcmMessage(accessToken, m_Options.ProjectId, payloadJson);
    }
    SecureZero(accessToken);

    if (IsSuccess(response))
    {
        co_return DeviceSendResult::Sent;
    }

    if (response.Status == 0)
    {
        m_Logger.Warn("[push] The FCM request failed: {}", response.Body);
        co_return DeviceSendResult::Failed;
    }

    if (IsUnregisteredTokenError(response.Body))
    {
        co_return DeviceSendResult::Gone;
    }

    // The body is left out because FCM's error can quote the message
    m_Logger.Warn("[push] FCM answered HTTP {}", response.Status);
    co_return DeviceSendResult::Failed;
}

drogon::Task<PushServer::DeviceSendResult> PushServer::SendToBrowser(WebPushSubscription subscription, std::string message)
{
    // Checked on every send, not only at registration: the server must never make a request to another host
    const std::expected<Url, Error> endpoint = ParseWebPushEndpoint(subscription.Endpoint);
    if (!endpoint.has_value())
    {
        m_Logger.Warn("[push] A stored endpoint is not on a known push service");
        co_return DeviceSendResult::Failed;
    }
    const std::string host = endpoint->Origin.substr(endpoint->Origin.rfind('/') + 1);

    std::expected<std::vector<uint8_t>, Error> body = EncryptWebPushMessage(subscription, message);
    if (!body.has_value())
    {
        m_Logger.Warn("[push] Could not encrypt for {}: {}", host, body.error().Message);
        co_return DeviceSendResult::Failed;
    }

    std::expected<std::string, Error> authorization = m_VapidSigner->CreateAuthorization(endpoint->Origin, std::chrono::system_clock::now());
    if (!authorization.has_value())
    {
        m_Logger.Warn("[push] Could not sign for {}: {}", host, authorization.error().Message);
        co_return DeviceSendResult::Failed;
    }

    const HttpResult response = co_await m_WebPushTransport->Send(*endpoint, std::move(*authorization), std::move(*body));
    if (IsSuccess(response))
    {
        co_return DeviceSendResult::Sent;
    }

    // The only answers that say the subscription is gone (RFC 8030 section 7.3); anything else may work later
    if (response.Status == 404 || response.Status == 410)
    {
        co_return DeviceSendResult::Gone;
    }

    // Only the status and the host: the path of an endpoint is its secret
    if (response.Status == 0)
    {
        m_Logger.Warn("[push] The request to {} failed", host);
    }
    else
    {
        m_Logger.Warn("[push] {} answered HTTP {}", host, response.Status);
    }
    co_return DeviceSendResult::Failed;
}

drogon::Task<bool> PushServer::RefreshAccessToken(std::string rejectedToken)
{
    const std::chrono::steady_clock::time_point requestedAt = std::chrono::steady_clock::now();
    const std::unique_lock<drogon::Mutex> loginLock = co_await m_LoginLock.scoped_lock();

    // Unlocking resumes the next waiter inside the unlock call, which would nest once per waiting send. Going through
    // the event loop's queue first keeps the stack flat.
    trantor::EventLoop* const loop = trantor::EventLoop::getEventLoopOfCurrentThread();
    if (loop != nullptr)
    {
        co_await drogon::queueInLoopCoro(loop, std::function<void()>([]() {}));
    }

    if (CurrentAccessToken() != rejectedToken)
    {
        co_return true;
    }

    // A login that failed while this send waited counts for it too; otherwise, when Google is down, every waiting
    // send would sit through a timeout of its own, one after the other
    if (m_LastLoginFailure >= requestedAt)
    {
        co_return false;
    }

    const std::expected<void, Error> login = co_await Login();
    if (!login.has_value())
    {
        m_LastLoginFailure = std::chrono::steady_clock::now();
        m_Logger.Error("[push] FCM login failed: {}", login.error().Message);
        co_return false;
    }

    co_return true;
}

std::string PushServer::CurrentAccessToken()
{
    const std::scoped_lock lock(m_AccessTokenLock);
    return m_AccessToken;
}

} // namespace QuikPush

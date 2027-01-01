// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#pragma once

#include <pushserver/auth/isessionvalidator.hpp>
#include <pushserver/data/ipushdevicestore.hpp>
#include <pushserver/options.hpp>
#include <pushserver/push/ifcmtransport.hpp>
#include <pushserver/push/iwebpushtransport.hpp>
#include <pushserver/push/vapidsigner.hpp>
#include <pushserver/push/webpushsubscription.hpp>
#include <pushserver/utils/error.hpp>

#include <drogon/utils/coroutine.h>
#include <stduuid/uuid.h>

#include <chrono>
#include <cstdint>
#include <expected>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>

namespace QuikPush
{

class Logger;

/**
 * @brief The custom key/value pairs a push carries to the app.
 */
using PushData = std::map<std::string, std::string>;

/**
 * @brief The data as one JSON object, which is what a browser receives. The size limit of data is counted on it.
 * @param data Keys and values in UTF-8.
 */
[[nodiscard]] std::string SerializePushData(const PushData& data);

/**
 * @brief The outcome of PushServer::Subscribe.
 */
enum class SubscribeResult : uint8_t
{
    Subscribed,
    InvalidSession,
    Unavailable // the auth service or the device store failed; nothing was registered
};

/**
 * @brief The outcome of PushServer::Unsubscribe.
 */
enum class UnsubscribeResult : uint8_t
{
    Unsubscribed,
    InvalidSession,
    NotFound,
    Unavailable // the auth service or the device store failed; the device may still be registered
};

/**
 * @brief What happened to each of a user's devices during one send. The excluded device is not counted.
 */
struct SendSummary
{
    uint32_t Sent = 0;    // FCM or the browser's push service accepted the message
    uint32_t Failed = 0;  // network, login or push service error; the device is kept and a later send may work
    uint32_t Removed = 0; // expired, or FCM or the push service no longer knows the device
    uint32_t Skipped = 0; // neither Android nor a browser with a subscription, which the server cannot send to yet
};

/**
 * @brief Registers devices for users and sends pushes to them, to Android devices through FCM and to browsers with Web
 *        Push. Thread-safe.
 *
 * It must stay alive until every returned task has finished.
 */
class PushServer final
{
public:
    /**
     * @brief Creates the server without logging in to FCM. A send that gets a 401 logs in by itself.
     * @param options The push settings; they are copied.
     * @param transport Carries the OAuth and FCM HTTP calls.
     * @param webPushTransport Carries the requests to the push services of browsers.
     * @param vapidSigner Identifies the server to those push services.
     * @param sessionValidator Resolves subscribe and unsubscribe session tokens to users.
     * @param deviceStore Holds the registered devices; every send reads them from it.
     * @param logger Must outlive the server.
     */
    PushServer(const Options::PushConfig& options, std::shared_ptr<IFcmTransport> transport, std::shared_ptr<IWebPushTransport> webPushTransport, std::shared_ptr<VapidSigner> vapidSigner, std::shared_ptr<ISessionValidator> sessionValidator, std::shared_ptr<IPushDeviceStore> deviceStore, Logger& logger);

    /**
     * @brief Registers a device for the session's user, or refreshes its name, platform, subscription and last-seen time.
     * @param sessionToken The session token of the app's user.
     * @param deviceToken The device's FCM or APNs token, or the identifier that a website chose for a browser.
     * @param platform One of the platforms ParseSubscribeRequest accepts, in lowercase.
     * @param deviceName The name shown when the user lists their devices.
     * @param subscription The Web Push subscription of a browser; std::nullopt for other devices, and clears a stored one.
     */
    [[nodiscard]] drogon::Task<SubscribeResult> Subscribe(uuids::uuid userId, std::string deviceToken, std::string platform, std::string deviceName, std::optional<WebPushSubscription> subscription);

    /**
     * @brief Removes a device from the session's user. Other users registered on the same device keep it.
     */
    [[nodiscard]] drogon::Task<UnsubscribeResult> Unsubscribe(uuids::uuid userId, std::string deviceToken);

    /**
     * @brief Sends a push to every device of a user, and removes the devices that are expired or gone.
     * @param userId The user to notify.
     * @param data The key/value pairs for the app.
     * @param excludeDeviceToken A device that is not sent to, so the one that made a change does not notify itself;
     *                           empty excludes nothing.
     * @return What happened to each device (all zero for a user without devices), or an Error when the device store
     *         could not be read.
     */
    [[nodiscard]] drogon::Task<std::expected<SendSummary, Error>> SendToUser(uuids::uuid userId, PushData data, std::string excludeDeviceToken);

    /**
     * @brief Logs in to FCM with the service account, replacing the current access token.
     */
    [[nodiscard]] drogon::Task<std::expected<void, Error>> Login();

private:
    enum class DeviceSendResult : uint8_t
    {
        Sent,
        Gone, // FCM or the push service no longer knows the device
        Failed
    };

    /**
     * @brief Sends to one Android device, logging in again and retrying once on a 401.
     */
    [[nodiscard]] drogon::Task<DeviceSendResult> SendToAndroidDevice(std::string deviceToken, PushData data);

    /**
     * @brief Encrypts a message for one browser and sends it to its push service.
     * @param message The data, serialized.
     */
    [[nodiscard]] drogon::Task<DeviceSendResult> SendToBrowser(WebPushSubscription subscription, std::string message);

    /**
     * @brief Logs in again after FCM rejected an access token, unless another send already did.
     * @param rejectedToken The access token FCM answered 401 to.
     * @return True when a newer access token is in place.
     */
    [[nodiscard]] drogon::Task<bool> RefreshAccessToken(std::string rejectedToken);

    [[nodiscard]] std::string CurrentAccessToken();

    Options::PushConfig m_Options;
    std::shared_ptr<IFcmTransport> m_Transport;
    std::shared_ptr<IWebPushTransport> m_WebPushTransport;
    std::shared_ptr<VapidSigner> m_VapidSigner;
    std::shared_ptr<ISessionValidator> m_SessionValidator;
    std::shared_ptr<IPushDeviceStore> m_DeviceStore;
    Logger& m_Logger;

    std::mutex m_AccessTokenLock; // guards m_AccessToken
    std::string m_AccessToken;

    drogon::Mutex m_LoginLock; // serializes RefreshAccessToken, so concurrent 401s share one login; guards m_LastLoginFailure
    std::chrono::steady_clock::time_point m_LastLoginFailure;
};

} // namespace QuikPush

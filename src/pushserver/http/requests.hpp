// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#pragma once

#include <pushserver/data/token.hpp>
#include <pushserver/push/pushserver.hpp>
#include <pushserver/push/webpushsubscription.hpp>
#include <pushserver/utils/error.hpp>

#include <expected>
#include <optional>
#include <string>
#include <string_view>

namespace QuikPush
{

struct DeviceRequest
{
    DeviceRequest() = default;

    template <class T1Arg, class T2Arg>
        requires std::constructible_from<std::string, T1Arg> && std::constructible_from<std::string, T2Arg>
    explicit DeviceRequest(T1Arg&& deviceName, T2Arg&& deviceToken)
        : DeviceName(std::forward<T1Arg>(deviceName))
        , DeviceToken(std::forward<T2Arg>(deviceToken))
    {
    }

    std::string DeviceName;
    std::string DeviceToken;
};

/**
 * @brief The body of PUT /v1/devices.
 */
struct SubscribeRequest final : public DeviceRequest
{
    SubscribeRequest() = default;

    template <class T1Arg, class T2Arg, class T3Arg, class T4Arg>
        requires std::constructible_from<std::string, T1Arg> && std::constructible_from<std::string, T2Arg>
    explicit SubscribeRequest(T1Arg&& deviceName, T2Arg&& deviceToken, T3Arg&& platform, T4Arg&& sessionToken)
        : DeviceRequest(std::forward<T1Arg>(deviceName), std::forward<T2Arg>(deviceToken))
        , Platform(std::forward<T3Arg>(platform))
        , SessionToken(std::forward<T4Arg>(sessionToken))
    {
    }

    std::string Platform;
    std::optional<std::string> SessionToken;
    std::optional<WebPushSubscription> Subscription{}; // set for the browser platforms only
};

/**
 * @brief The body of DELETE /v1/devices.
 */
struct UnsubscribeRequest final : public DeviceRequest
{
    template <class T1Arg, class T2Arg, class T3Arg>
        requires std::constructible_from<std::string, T1Arg> && std::constructible_from<std::string, T2Arg>
    explicit UnsubscribeRequest(T1Arg&& deviceName, T2Arg&& deviceToken, T3Arg&& sessionToken)
        : DeviceRequest(std::forward<T1Arg>(deviceName), std::forward<T2Arg>(deviceToken))
        , SessionToken(std::forward<T3Arg>(sessionToken))
    {
    }

    std::optional<std::string> SessionToken;
};

/**
 * @brief The body of POST /v1/messages.
 */
// Moving a std::map may throw with Visual Studio's standard library, and so may moving this struct
struct SendRequest final // NOLINT(bugprone-exception-escape)
{
    PushData Data{};
    std::string ExcludeDeviceToken; // empty when nothing is excluded
    bool Wait{ false };              // answer after sending instead of right away
};

struct LoginRequest final
{
    std::string Username;
    std::string Password;
};

struct RegisterRequest final
{
    std::string Username;
    std::string Password;
    std::string Email;
};

/**
 * @brief Parses and checks the body of PUT /v1/devices. A browser platform needs its Web Push subscription in "extra",
 *        which is ignored for the other platforms.
 * @return The request, or an Error to show the caller. It names the invalid field and never quotes its value.
 */
[[nodiscard]] std::expected<SubscribeRequest, Error> ParseSubscribeRequest(std::string_view body);

/**
 * @brief Parses and checks the body of DELETE /v1/devices; errors are as for ParseSubscribeRequest.
 */
[[nodiscard]] std::expected<UnsubscribeRequest, Error> ParseUnsubscribeRequest(std::string_view body);

/**
 * @brief Parses and checks the body of a send; errors are as for ParseSubscribeRequest.
 *
 * Data that cannot be sent (too large, or a key that FCM reserves) is refused here, so the caller learns about it even when
 * it does not wait for the send. A body with the reserved field "to" is refused whatever its value: ignoring it would
 * send a message that is meant for somebody else to the caller's own devices.
 */
[[nodiscard]] std::expected<SendRequest, Error> ParseSendRequest(std::string_view body);

/**
 * @brief Parses and checks the body of POST /v1/auth/login.
 */
[[nodiscard]] std::expected<LoginRequest, Error> ParseLoginRequest(std::string_view body);

/**
 * @brief Parses and checks the body of POST /v1/auth/register.
 */
[[nodiscard]] std::expected<RegisterRequest, Error> ParseRegisterRequest(std::string_view body);

/**
 * @brief Reads the token from an "Authorization: Bearer <token>" header value.
 * @return The token, or std::nullopt when the value is empty or uses another scheme.
 */
[[nodiscard]] std::optional<std::string> ReadBearerToken(std::string_view authorization);

/**
 * @brief Parses and checks the body of POST /v1/auth/tokens. Its expires_at is in seconds since the epoch.
 * @return The request, or an Error to show the caller. It names the invalid field and never quotes its value.
 */
[[nodiscard]] std::expected<NewUserToken, Error> ParseNewUserTokenRequest(std::string_view body);

} // namespace QuikPush

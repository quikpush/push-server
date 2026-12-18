// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#pragma once

#include <pushserver/push/pushserver.hpp>
#include <pushserver/utils/error.hpp>

#include <expected>
#include <optional>
#include <string>
#include <string_view>

namespace QuikPush
{

/**
 * @brief The body of PUT /v1/devices.
 */
struct SubscribeRequest final
{
    std::string DeviceToken;
    std::string Platform;
    std::optional<std::string> SessionToken;
};

/**
 * @brief The body of DELETE /v1/devices.
 */
struct UnsubscribeRequest final
{
    std::string DeviceToken;
    std::optional<std::string> SessionToken;
};

/**
 * @brief The body of POST /v1/users/{user-id}/messages.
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
 * @brief Parses and checks the body of PUT /v1/devices.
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
 * Data that FCM would reject (too large, or a reserved key) is refused here, so the caller learns about it even when
 * it does not wait for the send.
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

} // namespace QuikPush

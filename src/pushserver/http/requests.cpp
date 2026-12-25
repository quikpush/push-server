// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#include <pushserver/http/requests.hpp>

#include <pushserver/data/token.hpp>
#include <pushserver/push/pushserver.hpp>
#include <pushserver/utils/error.hpp>
#include <pushserver/utils/json.hpp>
#include <pushserver/utils/secret.hpp>

#include <fmt/format.h>
#include <nlohmann/json.hpp>
#include <nlohmann/json_fwd.hpp>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace QuikPush
{

namespace
{

// Postgres refuses index entries over about 2700 bytes, and the token shares one with the user id
constexpr size_t MAX_DEVICE_TOKEN_LENGTH = 2048;
constexpr size_t MAX_DEVICE_NAME_BYTES = 2048;
constexpr size_t MAX_TOKEN_NAME_BYTES = 2048; // shares an index entry with the user id too
constexpr size_t MAX_SESSION_TOKEN_LENGTH = 8192;
constexpr size_t MAX_DATA_BYTES = 4096; // FCM's limit for a data message

bool IsWellFormedDeviceName(std::string_view name)
{
    if (name.empty() || name.size() > MAX_DEVICE_NAME_BYTES)
    {
        return false;
    }

    // Spaces and UTF-8 text are fine; the JSON parser already refused invalid UTF-8
    return std::ranges::none_of(name, [](char character) { return (character >= '\0' && character < ' ') || character == '\x7f'; });
}

std::expected<std::string, Error> ReadDeviceName(const nlohmann::json& body)
{
    const auto it = body.find("device_name");
    if (it == body.end())
    {
        return "Unknown";
    }

    if (!it->is_string() || !IsWellFormedDeviceName(it->get_ref<const std::string&>()))
    {
        return std::unexpected(Error{ "device_name must be a string of 1 to 2048 bytes without control characters" });
    }

    return it->get<std::string>();
}

std::expected<std::string, Error> ReadDeviceToken(const nlohmann::json& body, const char* const key)
{
    const auto it = body.find(key);
    if (it == body.end() || !it->is_string() || !IsWellFormedToken(it->get_ref<const std::string&>(), MAX_DEVICE_TOKEN_LENGTH))
    {
        return std::unexpected(Error{ std::string(key) + " must be a string of 1 to 2048 visible ASCII characters" });
    }

    return it->get<std::string>();
}

std::expected<std::optional<std::string>, Error> ReadSessionToken(const nlohmann::json& body)
{
    const auto it = body.find("session_token");
    if (it == body.end())
    {
        return std::nullopt;
    }

    if (!it->is_string() || !IsWellFormedToken(it->get_ref<const std::string&>(), MAX_SESSION_TOKEN_LENGTH))
    {
        return std::unexpected(Error{ "session_token must be a string of 1 to 8192 visible ASCII characters" });
    }

    return it->get<std::string>();
}

std::expected<DeviceRequest, Error> ReadDeviceRequest(const nlohmann::json& body)
{
    std::expected<std::string, Error> deviceName = ReadDeviceName(body);
    if (!deviceName.has_value())
    {
        return std::unexpected(deviceName.error());
    }

    std::expected<std::string, Error> deviceToken = ReadDeviceToken(body, "device_token");
    if (!deviceToken.has_value())
    {
        return std::unexpected(deviceToken.error());
    }

    return DeviceRequest(std::move(*deviceName), std::move(*deviceToken));
}

bool IsReservedDataKey(std::string_view key)
{
    return key == "from" || key == "message_type" || key.starts_with("google.") || key.starts_with("gcm.");
}

std::expected<PushData, Error> ReadData(const nlohmann::json& body)
{
    const auto it = body.find("data");
    if (it == body.end() || !it->is_object() || it->empty())
    {
        return std::unexpected(Error{ "data must be an object with at least one key" });
    }

    PushData data;
    size_t totalBytes = 0;
    for (const auto& [key, value] : it->items())
    {
        if (key.empty() || IsReservedDataKey(key))
        {
            return std::unexpected(Error{ "data must not use an empty key or one that FCM reserves: from, message_type, google.* and gcm.*" });
        }

        if (!value.is_string())
        {
            return std::unexpected(Error{ "data values must be strings" });
        }

        const std::string& text = value.get_ref<const std::string&>();
        totalBytes += key.size() + text.size();
        data.emplace(key, text);
    }

    if (totalBytes > MAX_DATA_BYTES)
    {
        return std::unexpected(Error{ "data must not be larger than 4096 bytes" });
    }

    return data;
}

} // namespace

std::expected<SubscribeRequest, Error> ParseSubscribeRequest(std::string_view body)
{
    const std::expected<nlohmann::json, Error> json = ParseJsonObject(body);
    if (!json.has_value())
    {
        return std::unexpected(json.error());
    }

    std::expected<std::optional<std::string>, Error> sessionToken = ReadSessionToken(*json);
    if (!sessionToken.has_value())
    {
        return std::unexpected(sessionToken.error());
    }

    std::expected<DeviceRequest, Error> device = ReadDeviceRequest(*json);
    if (!device.has_value())
    {
        return std::unexpected(device.error());
    }

    const auto platformIt = json->find("platform");
    if (platformIt == json->end() || (*platformIt != "android" && *platformIt != "ios"))
    {
        return std::unexpected(Error{ "platform must be \"android\" or \"ios\"" });
    }

    return SubscribeRequest(std::move(device->DeviceName), std::move(device->DeviceToken), platformIt->get<std::string>(), std::move(*sessionToken));
}

std::expected<UnsubscribeRequest, Error> ParseUnsubscribeRequest(std::string_view body)
{
    const std::expected<nlohmann::json, Error> json = ParseJsonObject(body);
    if (!json.has_value())
    {
        return std::unexpected(json.error());
    }

    std::expected<std::optional<std::string>, Error> sessionToken = ReadSessionToken(*json);
    if (!sessionToken.has_value())
    {
        return std::unexpected(sessionToken.error());
    }

    std::expected<DeviceRequest, Error> device = ReadDeviceRequest(*json);
    if (!device.has_value())
    {
        return std::unexpected(device.error());
    }

    return UnsubscribeRequest(std::move(device->DeviceName), std::move(device->DeviceToken), std::move(*sessionToken));
}

std::expected<SendRequest, Error> ParseSendRequest(std::string_view body)
{
    const std::expected<nlohmann::json, Error> json = ParseJsonObject(body);
    if (!json.has_value())
    {
        return std::unexpected(json.error());
    }

    const std::expected<PushData, Error> data = ReadData(*json);
    if (!data.has_value())
    {
        return std::unexpected(data.error());
    }

    SendRequest request{ .Data = *data, .ExcludeDeviceToken = std::string(), .Wait = false };
    if (json->contains("exclude_device_token"))
    {
        const std::expected<std::string, Error> excluded = ReadDeviceToken(*json, "exclude_device_token");
        if (!excluded.has_value())
        {
            return std::unexpected(excluded.error());
        }
        request.ExcludeDeviceToken = *excluded;
    }

    const auto waitIt = json->find("wait");
    if (waitIt != json->end())
    {
        if (!waitIt->is_boolean())
        {
            return std::unexpected(Error{ "wait must be true or false" });
        }
        request.Wait = waitIt->get<bool>();
    }

    return request;
}

template <class T>
std::expected<T, Error> ReadJsonValue(const nlohmann::json& json, std::string_view fieldName)
{
    const nlohmann::json::const_iterator iter = json.find(fieldName);
    if (iter == json.end())
    {
        return std::unexpected(Error{ fmt::format("Missing '{}' field in request body", fieldName) });
    }

    if constexpr (std::is_same_v<T, std::string>)
    {
        if (!iter->is_string())
        {
            return std::unexpected(Error{ fmt::format("type of '{}' is {} (expected string)", fieldName, iter->type_name()) });
        }

        return iter->get<T>();
    }
    else if constexpr (std::numeric_limits<T>::is_integer)
    {
        if (!iter->is_number_integer())
        {
            return std::unexpected(Error{ fmt::format("type of '{}' is {} (expected integer)", fieldName, iter->type_name()) });
        }
        else if (iter->get<uint64_t>() > std::numeric_limits<T>::max())
        {
            return std::unexpected(Error{ fmt::format("value of '{}' is {} (greater than max value for type)", fieldName, iter->get<uint64_t>()) });
        }

        return iter->get<T>();
    }
    else if constexpr (std::is_same_v<T, std::chrono::system_clock::time_point>)
    {
        std::expected<uint64_t, Error> val = ReadJsonValue<uint64_t>(json, fieldName);
        if (!val.has_value())
        {
            return std::unexpected(val.error());
        }
        return T{ val.value() };
    }
    else
    {
        static_assert(false, "Unhandled type");
    }
}

template <class T>
std::expected<std::optional<T>, Error> ReadOptionalJsonValue(const nlohmann::json& json, std::string_view fieldName)
{
    const nlohmann::json::const_iterator iter = json.find(fieldName);
    if (iter == json.end())
    {
        return std::nullopt;
    }

    if constexpr (std::is_same_v<T, std::string>)
    {
        if (!iter->is_string())
        {
            return std::unexpected(Error{ fmt::format("type of '{}' is {} (expected string)", fieldName, iter->type_name()) });
        }

        return iter->get<T>();
    }
    else if constexpr (std::numeric_limits<T>::is_integer)
    {
        if (!iter->is_number_integer())
        {
            return std::unexpected(Error{ fmt::format("type of '{}' is {} (expected integer)", fieldName, iter->type_name()) });
        }
        else if (iter->get<uint64_t>() > std::numeric_limits<T>::max())
        {
            return std::unexpected(Error{ fmt::format("value of '{}' is {} (greater than max value for type)", fieldName, iter->get<uint64_t>()) });
        }

        return iter->get<T>();
    }
    else if constexpr (std::is_same_v<T, std::chrono::system_clock::time_point>)
    {
        std::expected<uint64_t, Error> val = ReadJsonValue<uint64_t>(json, fieldName);
        if (!val.has_value())
        {
            return std::unexpected(val.error());
        }
        return T{ std::chrono::milliseconds{ val.value() } };
    }
    else
    {
        static_assert(false, "Unhandled type");
    }
}

std::expected<LoginRequest, Error> ParseLoginRequest(std::string_view body)
{
    const std::expected<nlohmann::json, Error> json = ParseJsonObject(body);
    if (!json.has_value())
    {
        return std::unexpected(json.error());
    }

    const std::expected<std::string, Error> usernameValue = ReadJsonValue<std::string>(json.value(), "username");
    if (!usernameValue.has_value())
    {
        return std::unexpected(usernameValue.error());
    }

    const std::expected<std::string, Error> passwordValue = ReadJsonValue<std::string>(json.value(), "password");
    if (!passwordValue.has_value())
    {
        return std::unexpected(passwordValue.error());
    }

    return LoginRequest{ .Username = usernameValue.value(), .Password = passwordValue.value() };
}

std::expected<RegisterRequest, Error> ParseRegisterRequest(std::string_view body)
{
    const std::expected<nlohmann::json, Error> json = ParseJsonObject(body);
    if (!json.has_value())
    {
        return std::unexpected(json.error());
    }

    const std::expected<std::string, Error> usernameValue = ReadJsonValue<std::string>(json.value(), "username");
    if (!usernameValue.has_value())
    {
        return std::unexpected(usernameValue.error());
    }

    const std::expected<std::string, Error> passwordValue = ReadJsonValue<std::string>(json.value(), "password");
    if (!passwordValue.has_value())
    {
        return std::unexpected(passwordValue.error());
    }

    const std::expected<std::string, Error> emailValue = ReadJsonValue<std::string>(json.value(), "email");
    if (!emailValue.has_value())
    {
        return std::unexpected(emailValue.error());
    }

    return RegisterRequest{ .Username = usernameValue.value(), .Password = passwordValue.value(), .Email = emailValue.value() };
}

std::expected<NewUserToken, Error> ParseNewUserTokenRequest(std::string_view body)
{
    const std::expected<nlohmann::json, Error> json = ParseJsonObject(body);
    if (!json.has_value())
    {
        return std::unexpected(json.error());
    }

    NewUserToken newUserToken;
    std::expected<std::string, Error> nameValue = ReadJsonValue<std::string>(json.value(), "name");
    if (!nameValue.has_value())
    {
        return std::unexpected(nameValue.error());
    }
    else if (nameValue->size() > MAX_TOKEN_NAME_BYTES)
    {
        return std::unexpected(Error{ "name must not be longer than 2048 bytes" });
    }

    newUserToken.Name = std::move(nameValue.value());

    std::expected<std::optional<std::string>, Error> descriptionValue = ReadOptionalJsonValue<std::string>(json.value(), "description");
    if (!descriptionValue.has_value())
    {
        return std::unexpected(descriptionValue.error());
    }
    else if (descriptionValue->has_value())
    {
        newUserToken.Description = std::move(**descriptionValue);
    }

    const std::expected<std::optional<std::chrono::system_clock::time_point>, Error> expiresAtValue = ReadOptionalJsonValue<std::chrono::system_clock::time_point>(json.value(), "expires_at");
    if (!expiresAtValue.has_value())
    {
        return std::unexpected(expiresAtValue.error());
    }
    else if (expiresAtValue->has_value())
    {
        newUserToken.ExpiresAt = expiresAtValue.value();
    }

    const std::expected<uint16_t, Error> permissionsValue = ReadJsonValue<uint16_t>(json.value(), "permissions");
    if (!permissionsValue.has_value())
    {
        return std::unexpected(permissionsValue.error());
    }
    newUserToken.Permissions = permissionsValue.value();

    return newUserToken;
}

std::optional<std::string> ReadBearerToken(std::string_view authorization)
{
    constexpr std::string_view scheme = "bearer ";
    if (authorization.size() <= scheme.size())
    {
        return std::nullopt;
    }

    // The scheme's case does not matter (RFC 9110 section 11.1)
    const auto equalsIgnoringCase = [](char left, char right) { return std::tolower(static_cast<unsigned char>(left)) == right; };
    if (!std::ranges::equal(authorization.substr(0, scheme.size()), scheme, equalsIgnoringCase))
    {
        return std::nullopt;
    }

    const size_t tokenStart = authorization.find_first_not_of(' ', scheme.size());
    if (tokenStart == std::string_view::npos)
    {
        return std::nullopt;
    }

    const std::string_view token = authorization.substr(tokenStart);
    return std::string(token.substr(0, token.find_last_not_of(' ') + 1));
}

} // namespace QuikPush

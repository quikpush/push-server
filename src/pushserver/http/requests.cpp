// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#include <pushserver/http/requests.hpp>

#include <pushserver/auth/permissions.hpp>
#include <pushserver/data/token.hpp>
#include <pushserver/push/pushserver.hpp>
#include <pushserver/push/webpushencryption.hpp>
#include <pushserver/push/webpushsubscription.hpp>
#include <pushserver/utils/error.hpp>
#include <pushserver/utils/json.hpp>
#include <pushserver/utils/secret.hpp>

#include <fmt/format.h>
#include <fmt/ranges.h>
#include <nlohmann/json.hpp>
#include <nlohmann/json_fwd.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <limits>
#include <optional>
#include <span>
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
constexpr size_t MAX_TOKEN_DESCRIPTION_BYTES = 2048;
constexpr size_t MAX_SESSION_TOKEN_LENGTH = 8192;
// Counted on the data as one JSON object, which is what a browser receives. It is under FCM's 4096 bytes and Web Push's
// limit, so what is accepted can be sent to every device.
constexpr size_t MAX_DATA_BYTES = 3584;
static_assert(MAX_DATA_BYTES <= WEB_PUSH_MAX_PLAINTEXT_BYTES);

bool HasControlCharacter(std::string_view text)
{
    // Spaces and UTF-8 text are fine; the JSON parser already refused invalid UTF-8
    return std::ranges::any_of(text, [](char character) { return (character >= '\0' && character < ' ') || character == '\x7f'; });
}

bool IsWellFormedName(std::string_view name, size_t maxBytes)
{
    return !name.empty() && name.size() <= maxBytes && !HasControlCharacter(name);
}

/**
 * @brief Turns seconds since the epoch into a time, or gives std::nullopt when it is not in the future or the clock
 *        cannot represent it.
 */
std::optional<std::chrono::system_clock::time_point> ToFutureTime(int64_t secondsSinceEpoch)
{
    // Compared as seconds, because converting a larger value to the clock's finer unit would overflow
    const std::chrono::sys_seconds time{ std::chrono::seconds{ secondsSinceEpoch } };
    if (time > std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::time_point::max()) || time <= std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now()))
    {
        return std::nullopt;
    }

    return std::chrono::system_clock::time_point{ time };
}

std::expected<std::string, Error> ReadDeviceName(const nlohmann::json& body)
{
    const auto it = body.find("device_name");
    if (it == body.end())
    {
        return "Unknown";
    }

    if (!it->is_string() || !IsWellFormedName(it->get_ref<const std::string&>(), MAX_DEVICE_NAME_BYTES))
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

        data.emplace(key, value.get_ref<const std::string&>());
    }

    if (SerializePushData(data).size() > MAX_DATA_BYTES)
    {
        return std::unexpected(Error{ "data must not be larger than 3584 bytes, counted as a JSON object" });
    }

    return data;
}

// The browsers come last, because BROWSER_PLATFORMS is the end of this list: add a browser at the end, and any other
// platform before "chrome"
constexpr std::array<std::string_view, 12> ACCEPTED_PLATFORMS = { "android", "ios", "windows", "linux", "macos", "chrome", "firefox", "brave", "opera", "edge", "safari", "samsung internet" };

// The platforms that are reached with Web Push
constexpr size_t FIRST_BROWSER_PLATFORM = 5;
constexpr std::span<const std::string_view> BROWSER_PLATFORMS = std::span(ACCEPTED_PLATFORMS).subspan(FIRST_BROWSER_PLATFORM);
static_assert(BROWSER_PLATFORMS.front() == "chrome", "FIRST_BROWSER_PLATFORM must be the index of the first browser");

std::string ToLowercase(std::string text)
{
    // std::tolower is undefined for a negative char, which UTF-8 text can contain
    std::ranges::transform(text, text.begin(), [](unsigned char character) { return static_cast<char>(std::tolower(character)); });
    return text;
}

bool IsAcceptablePlatform(std::string_view platform)
{
    return std::ranges::find(ACCEPTED_PLATFORMS, platform) != ACCEPTED_PLATFORMS.end();
}

bool IsBrowserPlatform(std::string_view platform)
{
    return std::ranges::find(BROWSER_PLATFORMS, platform) != BROWSER_PLATFORMS.end();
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
    std::string platform = platformIt != json->end() && platformIt->is_string() ? ToLowercase(platformIt->get<std::string>()) : std::string();
    if (!IsAcceptablePlatform(platform))
    {
        return std::unexpected(Error{ fmt::format("platform must be one of: {}", fmt::join(ACCEPTED_PLATFORMS, ", ")) });
    }

    std::optional<WebPushSubscription> subscription;
    if (IsBrowserPlatform(platform))
    {
        // A missing "extra" is refused like any other value that is not an object
        const auto extraIt = json->find("extra");
        std::expected<WebPushSubscription, Error> parsed = ParseWebPushSubscription(extraIt != json->end() ? *extraIt : nlohmann::json());
        if (!parsed.has_value())
        {
            return std::unexpected(parsed.error());
        }
        subscription = std::move(*parsed);
    }

    SubscribeRequest request(std::move(device->DeviceName), std::move(device->DeviceToken), std::move(platform), std::move(*sessionToken));
    request.Subscription = std::move(subscription);
    return request;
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

    // Reserved for sending to other users
    if (json->contains("to"))
    {
        return std::unexpected(Error{ "to is reserved and not supported; a message goes only to the devices of the caller" });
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

        // Only positive numbers are stored as unsigned, and one over the int64_t range must not wrap to a negative one
        const bool isInRange = iter->is_number_unsigned() ? std::in_range<T>(iter->get<uint64_t>()) : std::in_range<T>(iter->get<int64_t>());
        if (!isInRange)
        {
            return std::unexpected(Error{ fmt::format("value of '{}' is out of range ({} to {})", fieldName, std::numeric_limits<T>::min(), std::numeric_limits<T>::max()) });
        }

        return iter->get<T>();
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
    // An explicit null means the same as leaving the field out
    if (iter == json.end() || iter->is_null())
    {
        return std::nullopt;
    }

    return ReadJsonValue<T>(json, fieldName);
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
    else if (!IsWellFormedName(*nameValue, MAX_TOKEN_NAME_BYTES))
    {
        return std::unexpected(Error{ "name must be a string of 1 to 2048 bytes without control characters" });
    }

    newUserToken.Name = std::move(nameValue.value());

    std::expected<std::optional<std::string>, Error> descriptionValue = ReadOptionalJsonValue<std::string>(json.value(), "description");
    if (!descriptionValue.has_value())
    {
        return std::unexpected(descriptionValue.error());
    }
    else if (descriptionValue->has_value())
    {
        const std::string& description = **descriptionValue;
        if (description.size() > MAX_TOKEN_DESCRIPTION_BYTES || HasControlCharacter(description))
        {
            return std::unexpected(Error{ "description must be a string of at most 2048 bytes without control characters" });
        }

        newUserToken.Description = std::move(**descriptionValue);
    }

    const std::expected<std::optional<int64_t>, Error> expiresAtValue = ReadOptionalJsonValue<int64_t>(json.value(), "expires_at");
    if (!expiresAtValue.has_value())
    {
        return std::unexpected(expiresAtValue.error());
    }
    else if (expiresAtValue->has_value())
    {
        newUserToken.ExpiresAt = ToFutureTime(**expiresAtValue);
        if (!newUserToken.ExpiresAt.has_value())
        {
            return std::unexpected(Error{ "expires_at must be a time in the future, in seconds since 1970-01-01 UTC" });
        }
    }

    const std::expected<uint16_t, Error> permissionsValue = ReadJsonValue<uint16_t>(json.value(), "permissions");
    if (!permissionsValue.has_value())
    {
        return std::unexpected(permissionsValue.error());
    }
    // A bit without a meaning yet must not be stored, or the token would gain whatever that bit means later
    if ((permissionsValue.value() | DEFINED_TOKEN_PERMISSIONS) != DEFINED_TOKEN_PERMISSIONS)
    {
        return std::unexpected(Error{ "permissions must only use the bits 0x1 (ReadAccount), 0x2 (WriteAccount) and 0x4 (SendMessages)" });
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

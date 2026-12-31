// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#include <pushserver/push/webpushsubscription.hpp>

#include <pushserver/net/url.hpp>
#include <pushserver/push/p256.hpp>
#include <pushserver/utils/base64.hpp>
#include <pushserver/utils/error.hpp>

#include <nlohmann/json.hpp>
#include <nlohmann/json_fwd.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace QuikPush
{

namespace
{

constexpr size_t MAX_ENDPOINT_LENGTH = 2048;
constexpr size_t AUTH_SECRET_BYTES = 16;
constexpr std::string_view HTTPS_SCHEME = "https://";

// The push services of the browsers. Apple and Microsoft use many host names under a domain of their own.
constexpr std::array<std::string_view, 2> PUSH_SERVICE_HOSTS = { "fcm.googleapis.com", "updates.push.services.mozilla.com" };
constexpr std::array<std::string_view, 2> PUSH_SERVICE_DOMAINS = { ".push.apple.com", ".notify.windows.com" };

// Only ASCII, whatever the locale, as host names are
char ToLowerAscii(char character)
{
    return character >= 'A' && character <= 'Z' ? static_cast<char>(character - 'A' + 'a') : character;
}

bool IsHostCharacter(char character)
{
    return (character >= 'a' && character <= 'z') || (character >= '0' && character <= '9') || character == '.' || character == '-';
}

bool IsPushServiceHost(std::string_view host)
{
    if (std::ranges::find(PUSH_SERVICE_HOSTS, host) != PUSH_SERVICE_HOSTS.end())
    {
        return true;
    }

    // An empty label, as in ".push.apple.com" or "a..push.apple.com", is no host name
    if (host.starts_with('.') || host.contains(".."))
    {
        return false;
    }

    return std::ranges::any_of(PUSH_SERVICE_DOMAINS, [host](std::string_view domain) { return host.size() > domain.size() && host.ends_with(domain); });
}

std::expected<std::vector<uint8_t>, Error> ReadKey(const nlohmann::json& keys, const char* const name)
{
    const auto it = keys.find(name);
    std::optional<std::vector<uint8_t>> decoded;
    if (it != keys.end() && it->is_string())
    {
        decoded = DecodeBase64Url(it->get_ref<const std::string&>());
    }

    if (!decoded.has_value())
    {
        return std::unexpected(Error{ std::string("extra.keys.") + name + " must be a base64url string" });
    }

    return std::move(*decoded);
}

} // namespace

std::expected<Url, Error> ParseWebPushEndpoint(std::string_view endpoint)
{
    // '#' starts a fragment, which is not part of a request, and no push service uses a backslash
    const bool isPlain = endpoint.size() <= MAX_ENDPOINT_LENGTH && std::ranges::all_of(endpoint, [](char character) { return character > ' ' && character <= '~' && character != '#' && character != '\\'; });
    if (!isPlain)
    {
        return std::unexpected(Error{ "extra.endpoint must be a URL of at most 2048 visible ASCII characters, without a fragment or backslash" });
    }

    if (endpoint.size() <= HTTPS_SCHEME.size() || !std::ranges::equal(endpoint.substr(0, HTTPS_SCHEME.size()), HTTPS_SCHEME, {}, ToLowerAscii))
    {
        return std::unexpected(Error{ "extra.endpoint must start with https://" });
    }

    const size_t pathStart = endpoint.find('/', HTTPS_SCHEME.size());
    if (pathStart == std::string_view::npos)
    {
        return std::unexpected(Error{ "extra.endpoint must have a path" });
    }

    // The HTTP client splits the host again, at ':', '[' and '/'. So the host may hold nothing but a name: no port, user
    // information, address in brackets or query.
    std::string host(endpoint.substr(HTTPS_SCHEME.size(), pathStart - HTTPS_SCHEME.size()));
    std::ranges::transform(host, host.begin(), ToLowerAscii);
    if (!std::ranges::all_of(host, IsHostCharacter) || !IsPushServiceHost(host))
    {
        return std::unexpected(Error{ "extra.endpoint must be on a known push service" });
    }

    return Url{ .Origin = std::string(HTTPS_SCHEME) + host, .Path = std::string(endpoint.substr(pathStart)) };
}

std::expected<WebPushSubscription, Error> ParseWebPushSubscription(const nlohmann::json& extra)
{
    if (!extra.is_object())
    {
        return std::unexpected(Error{ "extra must be an object with the Web Push subscription of the browser" });
    }

    const auto endpointIt = extra.find("endpoint");
    if (endpointIt == extra.end() || !endpointIt->is_string())
    {
        return std::unexpected(Error{ "extra.endpoint must be a string" });
    }

    const std::expected<Url, Error> endpoint = ParseWebPushEndpoint(endpointIt->get_ref<const std::string&>());
    if (!endpoint.has_value())
    {
        return std::unexpected(endpoint.error());
    }

    const auto keysIt = extra.find("keys");
    if (keysIt == extra.end() || !keysIt->is_object())
    {
        return std::unexpected(Error{ "extra.keys must be an object" });
    }

    const std::expected<std::vector<uint8_t>, Error> p256dh = ReadKey(*keysIt, "p256dh");
    if (!p256dh.has_value())
    {
        return std::unexpected(p256dh.error());
    }

    if (!LoadP256PublicKey(*p256dh).has_value())
    {
        return std::unexpected(Error{ "extra.keys.p256dh must be an uncompressed P-256 public key of 65 bytes" });
    }

    const std::expected<std::vector<uint8_t>, Error> auth = ReadKey(*keysIt, "auth");
    if (!auth.has_value())
    {
        return std::unexpected(auth.error());
    }

    if (auth->size() != AUTH_SECRET_BYTES)
    {
        return std::unexpected(Error{ "extra.keys.auth must be 16 bytes" });
    }

    return WebPushSubscription{ .Endpoint = endpoint->Origin + endpoint->Path, .P256dh = EncodeBase64Url(*p256dh), .Auth = EncodeBase64Url(*auth) };
}

} // namespace QuikPush

// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#include <pushserver/net/url.hpp>
#include <pushserver/push/webpushsubscription.hpp>
#include <pushserver/utils/error.hpp>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>
#include <nlohmann/json_fwd.hpp>

#include <expected>
#include <string>
#include <string_view>

namespace QuikPush::Tests
{

namespace
{

// The receiver's key and secret of the example in RFC 8291 section 5
constexpr const char* P256DH = "BCVxsr7N_eNgVRqvHtD0zTZsEc6-VV-JvLexhqUzORcxaOzi6-AYWXvTBHm4bjyPjs7Vd8pZGH6SRpkNtoIAiw4";
constexpr const char* AUTH = "BTBZMqHH6r4Tts7J_aSIgg";
constexpr const char* ENDPOINT = "https://fcm.googleapis.com/fcm/send/abc:APA91b";

nlohmann::json Subscription(const std::string& endpoint = ENDPOINT, const std::string& p256dh = P256DH, const std::string& auth = AUTH)
{
    return nlohmann::json{ { "endpoint", endpoint }, { "expirationTime", nullptr }, { "keys", { { "p256dh", p256dh }, { "auth", auth } } } };
}

} // namespace

TEST_CASE("ParseWebPushSubscription reads what a browser gives", "[webpush]")
{
    const std::expected<WebPushSubscription, Error> subscription = ParseWebPushSubscription(Subscription());
    REQUIRE(subscription.has_value());
    CHECK(*subscription == WebPushSubscription{ .Endpoint = ENDPOINT, .P256dh = P256DH, .Auth = AUTH });
}

TEST_CASE("ParseWebPushSubscription stores the keys without padding and ignores other members", "[webpush]")
{
    nlohmann::json extra = Subscription(ENDPOINT, std::string(P256DH) + "=", std::string(AUTH) + "==");
    extra["expirationTime"] = "not a time";
    extra["other"] = 1;

    const std::expected<WebPushSubscription, Error> subscription = ParseWebPushSubscription(extra);
    REQUIRE(subscription.has_value());
    CHECK(subscription->P256dh == P256DH);
    CHECK(subscription->Auth == AUTH);
}

TEST_CASE("ParseWebPushEndpoint accepts every push service and splits the endpoint", "[webpush]")
{
    for (const std::string host : { "fcm.googleapis.com", "updates.push.services.mozilla.com", "web.push.apple.com", "a.b.push.apple.com", "wns2-par02p.notify.windows.com" })
    {
        CAPTURE(host);
        const std::expected<Url, Error> url = ParseWebPushEndpoint("https://" + host + "/wpush/v2/abc");
        REQUIRE(url.has_value());
        CHECK(url->Origin == "https://" + host);
        CHECK(url->Path == "/wpush/v2/abc");
    }
}

TEST_CASE("ParseWebPushEndpoint lowercases the scheme and host but keeps the path and query", "[webpush]")
{
    const std::string endpoint = "HTTPS://WNS2.Notify.Windows.COM/w/?token=BQYAAAB%2bKc&A=b@c:D/?E";
    const std::expected<Url, Error> url = ParseWebPushEndpoint(endpoint);
    REQUIRE(url.has_value());
    CHECK(url->Origin == "https://wns2.notify.windows.com");
    CHECK(url->Path == "/w/?token=BQYAAAB%2bKc&A=b@c:D/?E");

    const std::expected<WebPushSubscription, Error> subscription = ParseWebPushSubscription(Subscription(endpoint));
    REQUIRE(subscription.has_value());
    CHECK(subscription->Endpoint == "https://wns2.notify.windows.com/w/?token=BQYAAAB%2bKc&A=b@c:D/?E");

    // A stored endpoint splits into the same parts
    const std::expected<Url, Error> stored = ParseWebPushEndpoint(subscription->Endpoint);
    REQUIRE(stored.has_value());
    CHECK(stored->Origin == url->Origin);
    CHECK(stored->Path == url->Path);
}

TEST_CASE("ParseWebPushEndpoint refuses everything but an https URL of a push service", "[webpush]")
{
    for (const std::string_view endpoint : {
             "",
             "https://",
             "http://fcm.googleapis.com/a",
             "ftp://fcm.googleapis.com/a",
             "fcm.googleapis.com/a",
             "//fcm.googleapis.com/a",
             "https:/fcm.googleapis.com/a",
             // No path, or a query where the path belongs
             "https://fcm.googleapis.com",
             "https://fcm.googleapis.com?a=/b",
             "https://web.push.apple.com?.push.apple.com/a",
             // Other hosts, internal ones among them
             "https:///a",
             "https://127.0.0.1/a",
             "https://169.254.169.254/latest/meta-data",
             "https://[::1]/a",
             "https://localhost/a",
             "https://example.com/a",
             "https://fcm.googleapis.com.evil.com/a",
             "https://evilfcm.googleapis.com/a",
             "https://a.fcm.googleapis.com/a",
             "https://fcm.googleapis.com./a",
             "https://evilpush.apple.com/a",
             "https://push.apple.com/a",
             "https://.push.apple.com/a",
             "https://a..push.apple.com/a",
             "https://.a.push.apple.com/a",
             "https://notify.windows.com/a",
             "https://web.push.apple.com.evil.com/a",
             // Ports, user information and other ways to make the host end elsewhere
             "https://fcm.googleapis.com:443/a",
             "https://fcm.googleapis.com:/a",
             "https://127.0.0.1:80@fcm.googleapis.com/a",
             "https://user@fcm.googleapis.com/a",
             "https://fcm.googleapis.com@127.0.0.1/a",
             "https://127.0.0.1\\@web.push.apple.com/a",
             "https://127.0.0.1\\.push.apple.com/a",
             "https://127.0.0.1#.push.apple.com/a",
             "https://127.0.0.1?.push.apple.com/a",
             "https://127.0.0.1:1.push.apple.com/a",
             "https://[::1].push.apple.com/a",
             "https://127.0.0.1%2f.push.apple.com/a",
             // Fragments, spaces, control and non-ASCII characters
             "https://fcm.googleapis.com/a#b",
             "https://fcm.googleapis.com/a\\b",
             "https://fcm.googleapis.com/a b",
             "https://fcm.googleapis.com/a\r\nHost: evil",
             "https://fcm.googleapis.com/a\x7f",
             "https://fcm.googleapis.com/\xC3\xA9",
             "https://fcm.googleapis\u3002com/a",
             " https://fcm.googleapis.com/a" })
    {
        CAPTURE(endpoint);
        const std::expected<WebPushSubscription, Error> subscription = ParseWebPushSubscription(Subscription(std::string(endpoint)));
        REQUIRE_FALSE(subscription.has_value());
        CHECK(subscription.error().Message.starts_with("extra.endpoint "));
    }

    CHECK_FALSE(ParseWebPushEndpoint(std::string_view("https://fcm.googleapis.com/a\0b", 30)).has_value());
}

TEST_CASE("ParseWebPushEndpoint limits the endpoint to 2048 characters", "[webpush]")
{
    const std::string start = "https://fcm.googleapis.com/";
    CHECK(ParseWebPushEndpoint(start + std::string(2048 - start.size(), 'a')).has_value());
    CHECK_FALSE(ParseWebPushEndpoint(start + std::string(2049 - start.size(), 'a')).has_value());
}

TEST_CASE("ParseWebPushSubscription refuses keys that cannot be used", "[webpush]")
{
    const std::string p256dh(P256DH);
    for (const std::string& key : {
             std::string(),
             std::string("not base64url!"),
             p256dh.substr(0, p256dh.size() - 2),                                  // 63 bytes
             p256dh + "AA",                                                         // 66 bytes
             p256dh.substr(0, p256dh.size() - 1) + "8",                             // a point that is not on the curve
             std::string(87, 'A'),                                                  // 65 zero bytes
             "B" + std::string(86, 'A'),                                            // 0x04 and the point (0, 0)
             std::string("AiVxsr7N_eNgVRqvHtD0zTZsEc6-VV-JvLexhqUzORcx"),           // the same point compressed
             "BiVx" + p256dh.substr(4) })                                           // and in the hybrid form
    {
        CAPTURE(key);
        const std::expected<WebPushSubscription, Error> subscription = ParseWebPushSubscription(Subscription(ENDPOINT, key));
        REQUIRE_FALSE(subscription.has_value());
        CHECK(subscription.error().Message.starts_with("extra.keys.p256dh "));
    }

    for (const std::string auth : { "", "BTBZMqHH6r4Tts7J_aSI", "BTBZMqHH6r4Tts7J_aSIggAA", "BTBZMqHH6r4Tts7J+aSIgg" })
    {
        CAPTURE(auth);
        const std::expected<WebPushSubscription, Error> subscription = ParseWebPushSubscription(Subscription(ENDPOINT, P256DH, auth));
        REQUIRE_FALSE(subscription.has_value());
        CHECK(subscription.error().Message.starts_with("extra.keys.auth "));
    }
}

TEST_CASE("ParseWebPushSubscription names a missing or wrong member without quoting anything", "[webpush]")
{
    for (const char* const text : { "null", "7", R"("SECRET")", "[]" })
    {
        CAPTURE(text);
        const std::expected<WebPushSubscription, Error> subscription = ParseWebPushSubscription(nlohmann::json::parse(text));
        REQUIRE_FALSE(subscription.has_value());
        CHECK(subscription.error().Message == "extra must be an object with the Web Push subscription of the browser");
    }

    for (const std::string member : { "/endpoint", "/keys", "/keys/p256dh", "/keys/auth" })
    {
        const std::string name = member == "/endpoint" || member == "/keys" ? member.substr(1) : "keys." + member.substr(6);
        const nlohmann::json::json_pointer pointer(member);
        for (const nlohmann::json& value : { nlohmann::json(), nlohmann::json(7), nlohmann::json::array({ "SECRET" }) })
        {
            CAPTURE(member, value.dump());
            nlohmann::json extra = Subscription();
            extra[pointer] = value;
            const std::expected<WebPushSubscription, Error> subscription = ParseWebPushSubscription(extra);
            REQUIRE_FALSE(subscription.has_value());
            CHECK(subscription.error().Message.starts_with("extra." + name + " "));
            CHECK_FALSE(subscription.error().Message.contains("SECRET"));
        }

        CAPTURE(member);
        nlohmann::json extra = Subscription();
        extra[pointer.parent_pointer()].erase(pointer.back());
        const std::expected<WebPushSubscription, Error> subscription = ParseWebPushSubscription(extra);
        REQUIRE_FALSE(subscription.has_value());
        CHECK(subscription.error().Message.starts_with("extra." + name + " "));
    }

    const std::expected<WebPushSubscription, Error> refused = ParseWebPushSubscription(Subscription("https://SECRET.example/a"));
    REQUIRE_FALSE(refused.has_value());
    CHECK_FALSE(refused.error().Message.contains("SECRET"));
}

} // namespace QuikPush::Tests

// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#include <pushserver/data/token.hpp>
#include <pushserver/http/requests.hpp>
#include <pushserver/push/pushserver.hpp>
#include <pushserver/push/webpushsubscription.hpp>
#include <pushserver/utils/error.hpp>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstdint>
#include <expected>
#include <string>

namespace QuikPush::Tests
{

namespace
{

// The receiver's key and secret of the example in RFC 8291 section 5
constexpr const char* SUBSCRIPTION = R"({"endpoint":"https://fcm.googleapis.com/fcm/send/abc","expirationTime":null,"keys":{"p256dh":"BCVxsr7N_eNgVRqvHtD0zTZsEc6-VV-JvLexhqUzORcxaOzi6-AYWXvTBHm4bjyPjs7Vd8pZGH6SRpkNtoIAiw4","auth":"BTBZMqHH6r4Tts7J_aSIgg"}})";

} // namespace

TEST_CASE("ParseSubscribeRequest reads a device", "[http]")
{
    const std::expected<SubscribeRequest, Error> request = ParseSubscribeRequest(R"({"device_token":"phone","platform":"ios","session_token":"session"})");
    REQUIRE(request.has_value());
    CHECK(request->DeviceToken == "phone");
    CHECK(request->Platform == "ios");
    CHECK(request->SessionToken == "session");

    const std::expected<SubscribeRequest, Error> withoutSession = ParseSubscribeRequest(R"({"device_token":"phone","platform":"android"})");
    REQUIRE(withoutSession.has_value());
    CHECK_FALSE(withoutSession->SessionToken.has_value());
}

TEST_CASE("ParseSubscribeRequest rejects invalid fields", "[http]")
{
    for (const char* const body : { "", "[]", R"({"platform":"android"})", R"({"device_token":"","platform":"android"})", R"({"device_token":7,"platform":"android"})", R"({"device_token":"a b","platform":"android"})", R"({"device_token":"phone"})", R"({"device_token":"phone","platform":"web"})", R"({"device_token":"phone","platform":1})", R"({"device_token":"phone","platform":"android","session_token":null})", R"({"device_token":"phone","platform":"android","session_token":"a\r\nb"})" })
    {
        CAPTURE(body);
        CHECK_FALSE(ParseSubscribeRequest(body).has_value());
    }
}

TEST_CASE("ParseSubscribeRequest accepts every supported platform", "[http]")
{
    for (const std::string platform : { "android", "ios", "windows", "linux", "macos", "chrome", "firefox", "brave", "opera", "edge", "safari", "samsung internet" })
    {
        CAPTURE(platform);
        const std::expected<SubscribeRequest, Error> request = ParseSubscribeRequest(R"({"device_token":"phone","platform":")" + platform + R"(","extra":)" + SUBSCRIPTION + "}");
        REQUIRE(request.has_value());
        CHECK(request->Platform == platform);
    }
}

TEST_CASE("ParseSubscribeRequest turns the platform into lowercase", "[http]")
{
    const std::expected<SubscribeRequest, Error> android = ParseSubscribeRequest(R"({"device_token":"phone","platform":"Android"})");
    REQUIRE(android.has_value());
    CHECK(android->Platform == "android");

    const std::expected<SubscribeRequest, Error> samsung = ParseSubscribeRequest(std::string(R"({"device_token":"phone","platform":"Samsung Internet","extra":)") + SUBSCRIPTION + "}");
    REQUIRE(samsung.has_value());
    CHECK(samsung->Platform == "samsung internet");
}

TEST_CASE("ParseSubscribeRequest needs the subscription of a browser", "[http]")
{
    for (const std::string platform : { "chrome", "firefox", "brave", "opera", "edge", "safari", "samsung internet", "Chrome" })
    {
        CAPTURE(platform);
        const std::string start = R"({"device_token":"phone","platform":")" + platform + "\"";
        const std::expected<SubscribeRequest, Error> request = ParseSubscribeRequest(std::string(start).append(R"(,"extra":)").append(SUBSCRIPTION).append("}"));
        REQUIRE(request.has_value());
        REQUIRE(request->Subscription.has_value());
        CHECK(request->Subscription->Endpoint == "https://fcm.googleapis.com/fcm/send/abc");

        for (const char* const end : { "}", R"(,"extra":null})", R"(,"extra":"text"})", R"(,"extra":{}})" })
        {
            CAPTURE(end);
            const std::expected<SubscribeRequest, Error> refused = ParseSubscribeRequest(start + end);
            REQUIRE_FALSE(refused.has_value());
            CHECK(refused.error().Message.starts_with("extra"));
        }
    }
}

TEST_CASE("ParseSubscribeRequest ignores extra for the other platforms", "[http]")
{
    for (const std::string platform : { "android", "ios", "windows", "linux", "macos" })
    {
        for (const std::string& extra : { std::string(SUBSCRIPTION), std::string("null"), std::string(R"("text")"), std::string(R"({"endpoint":7})") })
        {
            CAPTURE(platform, extra);
            const std::expected<SubscribeRequest, Error> request = ParseSubscribeRequest(std::string(R"({"device_token":"phone","platform":")").append(platform).append(R"(","extra":)").append(extra).append("}"));
            REQUIRE(request.has_value());
            CHECK_FALSE(request->Subscription.has_value());
        }
    }
}

TEST_CASE("ParseSubscribeRequest rejects unknown platforms and names the accepted ones", "[http]")
{
    for (const std::string platform : { "", "web", "android ", "andro\u00efd" })
    {
        CAPTURE(platform);
        const std::expected<SubscribeRequest, Error> request = ParseSubscribeRequest(R"({"device_token":"phone","platform":")" + platform + R"("})");
        REQUIRE_FALSE(request.has_value());
        CHECK(request.error().Message == "platform must be one of: android, ios, windows, linux, macos, chrome, firefox, brave, opera, edge, safari, samsung internet");
    }
}

TEST_CASE("ParseSubscribeRequest reads an optional device name", "[http]")
{
    const std::expected<SubscribeRequest, Error> unnamed = ParseSubscribeRequest(R"({"device_token":"phone","platform":"android"})");
    REQUIRE(unnamed.has_value());
    CHECK(unnamed->DeviceName == "Unknown");

    for (const std::string& name : { std::string("Pixel 8"), std::string("T\xC3\xA9l\xC3\xA9phone"), std::string(2048, 'a') })
    {
        CAPTURE(name);
        const std::expected<SubscribeRequest, Error> named = ParseSubscribeRequest(R"({"device_token":"phone","platform":"android","device_name":")" + name + R"("})");
        REQUIRE(named.has_value());
        CHECK(named->DeviceName == name);
    }
}

TEST_CASE("ParseSubscribeRequest rejects an invalid device name", "[http]")
{
    for (const std::string& name : { std::string(R"("")"), std::string("7"), std::string("null"), std::string(R"("a\nb")"), std::string(R"("a\u0000b")"), std::string(R"("a\u007fb")"), "\"" + std::string(2049, 'a') + "\"" })
    {
        CAPTURE(name);
        CHECK_FALSE(ParseSubscribeRequest(R"({"device_token":"phone","platform":"android","device_name":)" + name + "}").has_value());
    }
}

TEST_CASE("ParseSubscribeRequest limits the device token to 2048 characters", "[http]")
{
    const std::string longest(2048, 'a');
    CHECK(ParseSubscribeRequest(R"({"platform":"android","device_token":")" + longest + R"("})").has_value());
    CHECK_FALSE(ParseSubscribeRequest(R"({"platform":"android","device_token":")" + longest + R"(a"})").has_value());
}

TEST_CASE("Request errors never quote a token", "[http]")
{
    const std::expected<SubscribeRequest, Error> request = ParseSubscribeRequest(R"({"device_token":"SECRET TOKEN","platform":"android"})");
    REQUIRE_FALSE(request.has_value());
    CHECK(request.error().Message.find("SECRET") == std::string::npos);
}

TEST_CASE("ParseUnsubscribeRequest needs only the device token", "[http]")
{
    const std::expected<UnsubscribeRequest, Error> request = ParseUnsubscribeRequest(R"({"device_token":"phone"})");
    REQUIRE(request.has_value());
    CHECK(request->DeviceToken == "phone");
    CHECK_FALSE(request->SessionToken.has_value());
    CHECK_FALSE(ParseUnsubscribeRequest("{}").has_value());
}

TEST_CASE("ParseSendRequest reads data and options", "[http]")
{
    const std::expected<SendRequest, Error> minimal = ParseSendRequest(R"({"data":{"type":"new_mail"}})");
    REQUIRE(minimal.has_value());
    CHECK(minimal->Data == PushData{ { "type", "new_mail" } });
    CHECK(minimal->ExcludeDeviceToken.empty());
    CHECK_FALSE(minimal->Wait);

    const std::expected<SendRequest, Error> full = ParseSendRequest(R"({"data":{"a":"1","b":""},"exclude_device_token":"phone","wait":true})");
    REQUIRE(full.has_value());
    CHECK(full->Data.size() == 2);
    CHECK(full->ExcludeDeviceToken == "phone");
    CHECK(full->Wait);
}

TEST_CASE("ParseSendRequest rejects invalid fields and data FCM would refuse", "[http]")
{
    for (const char* const body : { "{}", R"({"data":{}})", R"({"data":"text"})", R"({"data":{"a":1}})", R"({"data":{"":"a"}})", R"({"data":{"from":"a"}})", R"({"data":{"message_type":"a"}})", R"({"data":{"google.x":"a"}})", R"({"data":{"gcm.x":"a"}})", R"({"data":{"a":"b"},"wait":1})", R"({"data":{"a":"b"},"exclude_device_token":""})" })
    {
        CAPTURE(body);
        CHECK_FALSE(ParseSendRequest(body).has_value());
    }
}

namespace
{

/**
 * @brief Whether a send with this data is accepted; the data is given to the parser as the JSON that it is measured as.
 */
bool IsAccepted(const PushData& data)
{
    return ParseSendRequest(R"({"data":)" + SerializePushData(data) + "}").has_value();
}

} // namespace

TEST_CASE("ParseSendRequest limits data to 3584 bytes of JSON", "[http]")
{
    // {"a":""} takes 8 bytes
    const std::string largest(3576, 'x');
    CHECK(SerializePushData({ { "a", largest } }).size() == 3584);
    CHECK(IsAccepted({ { "a", largest } }));
    CHECK_FALSE(IsAccepted({ { "a", largest + "x" } }));

    const std::expected<SendRequest, Error> tooLarge = ParseSendRequest(R"({"data":{"a":")" + largest + R"(x"}})");
    REQUIRE_FALSE(tooLarge.has_value());
    CHECK(tooLarge.error().Message == "data must not be larger than 3584 bytes, counted as a JSON object");

    // Whitespace of the request is not counted
    CHECK(ParseSendRequest("{ \"data\" : { \"a\" : \"" + largest + "\" } }").has_value());
}

TEST_CASE("The size limit of data counts escapes", "[http]")
{
    // A quote is written as two bytes
    const std::string rest(3574, 'x');
    CHECK(IsAccepted({ { "a", rest + "\"" } }));
    CHECK_FALSE(IsAccepted({ { "a", rest + "x\"" } }));
}

TEST_CASE("The size limit of data counts what surrounds keys and values", "[http]")
{
    // 357 members like "k100":"" and their commas take 3570 bytes; ,"z":"" and the braces take 8
    PushData data;
    for (int number = 100; number < 457; ++number)
    {
        data.emplace("k" + std::to_string(number), "");
    }
    data.emplace("z", std::string(6, 'x'));
    CHECK(SerializePushData(data).size() == 3584);
    CHECK(IsAccepted(data));

    data.at("z") += "x";
    CHECK_FALSE(IsAccepted(data));
}

TEST_CASE("The size limit of data counts the bytes of UTF-8", "[http]")
{
    std::string accented; // 1788 characters of two bytes each
    for (int i = 0; i < 1788; ++i)
    {
        accented += "\xC3\xA9";
    }
    CHECK(SerializePushData({ { "a", accented } }).size() == 3584);
    CHECK(IsAccepted({ { "a", accented } }));
    CHECK_FALSE(IsAccepted({ { "a", accented + "x" } }));
}

TEST_CASE("ParseSendRequest rejects the reserved field to whatever its value", "[http]")
{
    for (const char* const value : { "null", "false", "0", R"("")", R"("SECRET-USER")", "[]", "{}" })
    {
        CAPTURE(value);
        const std::expected<SendRequest, Error> request = ParseSendRequest(std::string(R"({"data":{"a":"b"},"to":)") + value + "}");
        REQUIRE_FALSE(request.has_value());
        CHECK(request.error().Message == "to is reserved and not supported; a message goes only to the devices of the caller");
    }

    // Only the field itself is reserved: the app may use the name in its data, and other unknown fields are ignored
    CHECK(ParseSendRequest(R"({"data":{"to":"b"}})").has_value());
    CHECK(ParseSendRequest(R"({"data":{"a":"b"},"To":"c","other":1})").has_value());
}

namespace
{

int64_t SecondsFromNow(std::chrono::seconds offset)
{
    return std::chrono::duration_cast<std::chrono::seconds>((std::chrono::system_clock::now() + offset).time_since_epoch()).count();
}

std::expected<NewUserToken, Error> ParseTokenWithField(const std::string& field, const std::string& value)
{
    return ParseNewUserTokenRequest(R"({"name":"ci","permissions":0,")" + field + "\":" + value + "}");
}

std::expected<NewUserToken, Error> ParseTokenWithName(const std::string& value)
{
    return ParseNewUserTokenRequest(R"({"permissions":0,"name":)" + value + "}");
}

} // namespace

TEST_CASE("ParseNewUserTokenRequest reads every field and leaves optional ones empty", "[http]")
{
    const int64_t expiresAt = SecondsFromNow(std::chrono::hours(1));
    const std::expected<NewUserToken, Error> full = ParseNewUserTokenRequest(R"({"name":"ci","description":"For the build","permissions":7,"expires_at":)" + std::to_string(expiresAt) + "}");
    REQUIRE(full.has_value());
    CHECK(full->Name == "ci");
    CHECK(full->Description == "For the build");
    CHECK(full->Permissions == 7);
    REQUIRE(full->ExpiresAt.has_value());
    CHECK(full->ExpiresAt->time_since_epoch() == std::chrono::seconds(expiresAt));

    const std::expected<NewUserToken, Error> minimal = ParseNewUserTokenRequest(R"({"name":"ci","permissions":0})");
    REQUIRE(minimal.has_value());
    CHECK_FALSE(minimal->Description.has_value());
    CHECK_FALSE(minimal->ExpiresAt.has_value());
}

TEST_CASE("ParseNewUserTokenRequest treats a null optional field like a missing one", "[http]")
{
    for (const char* const fields : { R"("description":null)", R"("expires_at":null)", R"("description":null,"expires_at":null)" })
    {
        CAPTURE(fields);
        const std::expected<NewUserToken, Error> request = ParseNewUserTokenRequest(std::string(R"({"name":"ci","permissions":0,)") + fields + "}");
        REQUIRE(request.has_value());
        CHECK_FALSE(request->Description.has_value());
        CHECK_FALSE(request->ExpiresAt.has_value());
    }
}

TEST_CASE("ParseNewUserTokenRequest accepts an expiry up to the last second of the clock", "[http]")
{
    const int64_t last = std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::time_point::max()).time_since_epoch().count();

    const std::expected<NewUserToken, Error> request = ParseTokenWithField("expires_at", std::to_string(last));
    REQUIRE(request.has_value());
    REQUIRE(request->ExpiresAt.has_value());
    CHECK(request->ExpiresAt->time_since_epoch() == std::chrono::seconds(last));

    CHECK_FALSE(ParseTokenWithField("expires_at", std::to_string(last + 1)).has_value());
}

TEST_CASE("ParseNewUserTokenRequest rejects an expiry that is not a future time in seconds", "[http]")
{
    const std::string past = std::to_string(SecondsFromNow(-std::chrono::hours(1)));
    const std::string now = std::to_string(SecondsFromNow(std::chrono::seconds(0)));
    const std::string milliseconds = std::to_string(SecondsFromNow(std::chrono::hours(1)) * 1000);

    // Also both ends of int64_t, one past it and the largest uint64_t, which would wrap to -1
    for (const std::string& value : { past, now, milliseconds, std::string("0"), std::string("-1"), std::string("9999999999999999"), std::string("9223372036854775807"), std::string("-9223372036854775808"), std::string("9223372036854775808"), std::string("18446744073709551615"), std::string("1.5"), std::string(R"("4102444800")") })
    {
        CAPTURE(value);
        CHECK_FALSE(ParseTokenWithField("expires_at", value).has_value());
    }
}

TEST_CASE("ParseNewUserTokenRequest checks the name", "[http]")
{
    for (const std::string& name : { std::string("My laptop"), std::string("T\xC3\xA9l\xC3\xA9phone"), std::string(2048, 'a') })
    {
        CAPTURE(name);
        const std::expected<NewUserToken, Error> request = ParseTokenWithName("\"" + name + "\"");
        REQUIRE(request.has_value());
        CHECK(request->Name == name);
    }

    for (const std::string& name : { std::string(R"("")"), std::string("7"), std::string("null"), std::string(R"("a\nb")"), std::string(R"("a\u0000b")"), std::string(R"("a\u007fb")"), "\"" + std::string(2049, 'a') + "\"" })
    {
        CAPTURE(name);
        CHECK_FALSE(ParseTokenWithName(name).has_value());
    }
    CHECK_FALSE(ParseNewUserTokenRequest(R"({"permissions":0})").has_value());
}

TEST_CASE("ParseNewUserTokenRequest checks the description, which may be empty", "[http]")
{
    for (const std::string& description : { std::string(), std::string("For the \xC3\xA9quipe"), std::string(2048, 'a') })
    {
        CAPTURE(description);
        const std::expected<NewUserToken, Error> request = ParseTokenWithField("description", "\"" + description + "\"");
        REQUIRE(request.has_value());
        CHECK(request->Description == description);
    }

    for (const std::string& description : { std::string("7"), std::string(R"("a\nb")"), std::string(R"("a\u0000b")"), std::string(R"("a\u007fb")"), "\"" + std::string(2049, 'a') + "\"" })
    {
        CAPTURE(description);
        CHECK_FALSE(ParseTokenWithField("description", description).has_value());
    }
}

TEST_CASE("ParseNewUserTokenRequest rejects permissions outside 16 bits", "[http]")
{
    for (const char* const value : { "-1", "65536", "18446744073709551615", "1.5", "null" })
    {
        CAPTURE(value);
        CHECK_FALSE(ParseNewUserTokenRequest(std::string(R"({"name":"ci","permissions":)") + value + "}").has_value());
    }
}

TEST_CASE("ParseNewUserTokenRequest accepts every combination of the defined permission bits", "[http]")
{
    for (const uint16_t permissions : { 0, 1, 2, 3, 4, 5, 6, 7 })
    {
        CAPTURE(permissions);
        const std::expected<NewUserToken, Error> request = ParseNewUserTokenRequest(R"({"name":"ci","permissions":)" + std::to_string(permissions) + "}");
        REQUIRE(request.has_value());
        CHECK(request->Permissions == permissions);
    }
}

TEST_CASE("ParseNewUserTokenRequest rejects permission bits without a meaning", "[http]")
{
    // The first undefined bit, alone and with each defined one, the highest bit and all of them
    for (const char* const value : { "8", "9", "10", "12", "15", "32768", "65535" })
    {
        CAPTURE(value);
        const std::expected<NewUserToken, Error> request = ParseNewUserTokenRequest(std::string(R"({"name":"ci","permissions":)") + value + "}");
        REQUIRE_FALSE(request.has_value());
        CHECK(request.error().Message.contains("permissions"));
    }
}

TEST_CASE("ReadBearerToken reads the token of the Bearer scheme only", "[http]")
{
    CHECK(ReadBearerToken("Bearer abc") == "abc");
    CHECK(ReadBearerToken("bearer  abc ") == "abc");
    CHECK_FALSE(ReadBearerToken("").has_value());
    CHECK_FALSE(ReadBearerToken("Bearer").has_value());
    CHECK_FALSE(ReadBearerToken("Bearer   ").has_value());
    CHECK_FALSE(ReadBearerToken("Basic abc").has_value());
    CHECK_FALSE(ReadBearerToken("abc").has_value());
}

} // namespace QuikPush::Tests

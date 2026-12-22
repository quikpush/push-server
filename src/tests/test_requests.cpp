// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#include <pushserver/http/requests.hpp>
#include <pushserver/utils/error.hpp>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

#include <expected>
#include <string>

namespace QuikPush::Tests
{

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

    const std::string largest(4095, 'x');
    CHECK(ParseSendRequest(R"({"data":{"a":")" + largest + R"("}})").has_value());
    CHECK_FALSE(ParseSendRequest(R"({"data":{"a":")" + largest + R"(x"}})").has_value());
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

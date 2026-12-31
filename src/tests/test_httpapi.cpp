// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#include <pushserver/data/ipushdevicestore.hpp>
#include <pushserver/http/httpapi.hpp>
#include <pushserver/net/httpclientpool.hpp>
#include <pushserver/options.hpp>
#include <pushserver/push/pushserver.hpp>
#include <pushserver/push/webpushsubscription.hpp>
#include <pushserver/utils/logger.hpp>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <drogon/HttpRequest.h>
#include <drogon/HttpResponse.h>
#include <drogon/HttpTypes.h>
#include <drogon/utils/coroutine.h>
#include <nlohmann/json.hpp>
#include <nlohmann/json_fwd.hpp>
#include <tests/support/fakefcmtransport.hpp>
#include <tests/support/fakekratos.hpp>
#include <tests/support/fakepushdevicestore.hpp>
#include <tests/support/fakesessionvalidator.hpp>
#include <tests/support/faketokenstore.hpp>
#include <tests/support/fakeusagestore.hpp>
#include <tests/support/fakewebpushtransport.hpp>
#include <tests/support/signingkey.hpp>
#include <tests/support/webpushkeys.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace QuikPush::Tests
{

namespace
{

constexpr const char* API_KEY = "0123456789abcdef0123456789abcdef";
constexpr const char* ALICE = "3d10043a-7658-4eac-aed6-f72fd0067f4b";
constexpr const char* ALICE_TOKEN = "alice-session";
constexpr const char* BOB = "7c2e9a4b-3d5f-4e6a-8b7c-9d0e1f2a3b02";
constexpr const char* BOB_TOKEN = "bob-session";
constexpr const char* PHONE = "fcm-token-phone";
constexpr const char* SUBSCRIBE_BODY = R"({"device_token":"fcm-token-phone","platform":"android"})";
constexpr const char* SUBSCRIBE_BODY_WITH_SESSION = R"({"device_token":"fcm-token-phone","platform":"android","session_token":"alice-session"})";
constexpr const char* UNSUBSCRIBE_BODY = R"({"device_token":"fcm-token-phone"})";
constexpr const char* SEND_BODY = R"({"data":{"type":"ping"}})";
constexpr const char* SEND_AND_WAIT_BODY = R"({"data":{"type":"ping"},"wait":true})";

constexpr size_t MAX_PENDING_SENDS = 2;

/**
 * @brief The HTTP handlers on a push server with fakes; requests are passed in without a network.
 */
class HttpApiFixture
{
protected:
    HttpApiFixture()
        : m_AliceId(uuids::uuid::from_string(ALICE).value())
        , m_Transport(std::make_shared<FakeFcmTransport>())
        , m_Store(std::make_shared<FakePushDeviceStore>())
        , m_Logger(LogLevel::Fatal)
        , m_Options(CreateOptions())
        , m_Api(CreatePushServer(), API_KEY, MAX_PENDING_SENDS, m_Store, std::make_shared<FakeTokenStore>(), std::make_shared<FakeUsageStore>(), m_Logger, m_Options)
    {
        m_Kratos.AddSession(ALICE_TOKEN, ALICE);
        m_Kratos.AddSession(BOB_TOKEN, BOB);

        m_Options.Server.RegistrationAllowed = true;
    }

    [[nodiscard]] static drogon::HttpRequestPtr CreateRequest(const std::string& body, const std::string& bearerToken = std::string())
    {
        drogon::HttpRequestPtr request = drogon::HttpRequest::newHttpRequest();
        request->setBody(body);
        if (!bearerToken.empty())
        {
            request->addHeader("Authorization", "Bearer " + bearerToken);
        }
        return request;
    }

    [[nodiscard]] drogon::HttpResponsePtr Subscribe(const std::string& body, const std::string& bearerToken = std::string())
    {
        return drogon::sync_wait(m_Api.Subscribe(CreateRequest(body, bearerToken)));
    }

    [[nodiscard]] drogon::HttpResponsePtr Unsubscribe(const std::string& body, const std::string& bearerToken = std::string())
    {
        return drogon::sync_wait(m_Api.Unsubscribe(CreateRequest(body, bearerToken)));
    }

    [[nodiscard]] drogon::HttpResponsePtr Send(const std::string& body, const std::string& bearerToken = ALICE_TOKEN)
    {
        return drogon::sync_wait(m_Api.Send(CreateRequest(body, bearerToken)));
    }

    void SeedPhone()
    {
        m_Store->SeedDevice(m_AliceId, PushDevice{ .DeviceName = "unknown", .DeviceToken = PHONE, .Platform = "android", .LastSeen = std::chrono::system_clock::now() });
    }

    [[nodiscard]] bool IsPhoneStored() const
    {
        return m_Store->FindDevice(m_AliceId, PHONE).has_value();
    }

    uuids::uuid m_AliceId;
    std::shared_ptr<FakeFcmTransport> m_Transport;
    FakeKratos m_Kratos;
    std::shared_ptr<FakePushDeviceStore> m_Store;
    Logger m_Logger;
    Options m_Options;
    HttpApi m_Api;

private:
    [[nodiscard]] Options CreateOptions() const
    {
        Options options;
        options.Kratos.PublicUrl = m_Kratos.Url();
        return options;
    }

    [[nodiscard]] std::shared_ptr<PushServer> CreatePushServer()
    {
        Options::PushConfig options;
        options.ProjectId = "quikpush-test";
        options.ClientEmail = "push@example.com";
        options.FcmPrivateKeyPath = SharedSigningKey().Path();
        return std::make_shared<PushServer>(options, m_Transport, std::make_shared<FakeWebPushTransport>(), CreateTestVapidSigner(), std::make_shared<FakeSessionValidator>(), m_Store, m_Logger);
    }
};

} // namespace

TEST_CASE_METHOD(HttpApiFixture, "PUT devices takes the session token from the header or the body", "[http]")
{
    SECTION("header")
    {
        CHECK(Subscribe(SUBSCRIBE_BODY, ALICE_TOKEN)->getStatusCode() == drogon::k204NoContent);
    }
    SECTION("body")
    {
        CHECK(Subscribe(SUBSCRIBE_BODY_WITH_SESSION)->getStatusCode() == drogon::k204NoContent);
    }
    CHECK(IsPhoneStored());
}

TEST_CASE_METHOD(HttpApiFixture, "The header's session token wins over the body's", "[http]")
{
    const drogon::HttpResponsePtr response = Subscribe(SUBSCRIBE_BODY_WITH_SESSION, "expired-session");

    CHECK(response->getStatusCode() == drogon::k401Unauthorized);
    CHECK_FALSE(IsPhoneStored());
}

TEST_CASE_METHOD(HttpApiFixture, "PUT devices maps failures to status codes", "[http]")
{
    CHECK(Subscribe("{}", ALICE_TOKEN)->getStatusCode() == drogon::k400BadRequest);

    const drogon::HttpResponsePtr unauthorized = Subscribe(SUBSCRIBE_BODY);
    CHECK(unauthorized->getStatusCode() == drogon::k401Unauthorized);
    CHECK(unauthorized->getHeader("WWW-Authenticate") == "Bearer");
    CHECK(nlohmann::json::parse(unauthorized->getBody()).contains("error"));

    m_Kratos.SetUnavailable(true);
    CHECK(Subscribe(SUBSCRIBE_BODY, ALICE_TOKEN)->getStatusCode() == drogon::k503ServiceUnavailable);
}

TEST_CASE_METHOD(HttpApiFixture, "DELETE devices maps outcomes to status codes", "[http]")
{
    SeedPhone();

    CHECK(Unsubscribe("{}", ALICE_TOKEN)->getStatusCode() == drogon::k400BadRequest);
    CHECK(Unsubscribe(UNSUBSCRIBE_BODY)->getStatusCode() == drogon::k401Unauthorized);
    CHECK(Unsubscribe(UNSUBSCRIBE_BODY, "expired-session")->getStatusCode() == drogon::k401Unauthorized);

    m_Kratos.SetUnavailable(true);
    CHECK(Unsubscribe(UNSUBSCRIBE_BODY, ALICE_TOKEN)->getStatusCode() == drogon::k503ServiceUnavailable);
    m_Kratos.SetUnavailable(false);
    CHECK(IsPhoneStored());

    m_Store->SetRemoveFails(true);
    CHECK(Unsubscribe(UNSUBSCRIBE_BODY, ALICE_TOKEN)->getStatusCode() == drogon::k503ServiceUnavailable);
    m_Store->SetRemoveFails(false);

    CHECK(Unsubscribe(UNSUBSCRIBE_BODY, ALICE_TOKEN)->getStatusCode() == drogon::k204NoContent);
    CHECK(Unsubscribe(UNSUBSCRIBE_BODY, ALICE_TOKEN)->getStatusCode() == drogon::k404NotFound);
}

TEST_CASE_METHOD(HttpApiFixture, "POST messages needs a valid session token", "[http]")
{
    SeedPhone();

    CHECK(Send(SEND_AND_WAIT_BODY, "")->getStatusCode() == drogon::k401Unauthorized);
    CHECK(Send(SEND_AND_WAIT_BODY, "wrong")->getStatusCode() == drogon::k401Unauthorized);
    CHECK(m_Transport->GetSends().empty());
}

TEST_CASE_METHOD(HttpApiFixture, "POST messages rejects an invalid body", "[http]")
{
    CHECK(Send("{}")->getStatusCode() == drogon::k400BadRequest);
}

TEST_CASE_METHOD(HttpApiFixture, "POST messages with wait answers 200 with the counts", "[http]")
{
    SeedPhone();

    const drogon::HttpResponsePtr response = Send(SEND_AND_WAIT_BODY);

    REQUIRE(response->getStatusCode() == drogon::k200OK);
    CHECK(nlohmann::json::parse(response->getBody()) == nlohmann::json::parse(R"({"sent":1,"failed":0,"removed":0,"skipped":0})"));
    CHECK(m_Api.ActiveCount() == 0);

    m_Store->SetFindFails(true);
    CHECK(Send(SEND_AND_WAIT_BODY)->getStatusCode() == drogon::k503ServiceUnavailable);
}

TEST_CASE_METHOD(HttpApiFixture, "POST messages answers 202 before the push is sent", "[http]")
{
    SeedPhone();
    m_Transport->SendGate().Close();

    CHECK(Send(SEND_BODY)->getStatusCode() == drogon::k202Accepted);
    CHECK(m_Api.ActiveCount() == 1);

    m_Transport->SendGate().Open();
    CHECK(m_Api.ActiveCount() == 0);
    CHECK(m_Transport->GetSentDeviceTokens() == std::vector<std::string>{ PHONE });
}

TEST_CASE_METHOD(HttpApiFixture, "POST messages answers 503 at the limit of pending sends", "[http]")
{
    SeedPhone();
    m_Transport->SendGate().Close();
    for (size_t i = 0; i < MAX_PENDING_SENDS; ++i)
    {
        REQUIRE(Send(SEND_BODY)->getStatusCode() == drogon::k202Accepted);
    }

    CHECK(Send(SEND_BODY)->getStatusCode() == drogon::k503ServiceUnavailable);
    CHECK(Subscribe(SUBSCRIBE_BODY, ALICE_TOKEN)->getStatusCode() == drogon::k204NoContent);

    m_Transport->SendGate().Open();
    CHECK(Send(SEND_BODY)->getStatusCode() == drogon::k202Accepted);
}

TEST_CASE_METHOD(HttpApiFixture, "Closing the API refuses new work and lets pending sends finish", "[http]")
{
    SeedPhone();
    m_Transport->SendGate().Close();
    REQUIRE(Send(SEND_BODY)->getStatusCode() == drogon::k202Accepted);

    m_Api.Close();

    CHECK(Send(SEND_BODY)->getStatusCode() == drogon::k503ServiceUnavailable);
    CHECK(Subscribe(SUBSCRIBE_BODY, ALICE_TOKEN)->getStatusCode() == drogon::k503ServiceUnavailable);
    CHECK(m_Api.ActiveCount() == 1);
    m_Transport->SendGate().Open();
    CHECK(m_Api.ActiveCount() == 0);
}

namespace
{

constexpr const char* BOB_PHONE = "fcm-token-bob-phone";
constexpr const char* TABLET = "fcm-token-tablet";
constexpr const char* LEGACY_TOKEN = "legacy-session";
constexpr const char* LEGACY_IDENTITY = "not-a-uuid";
constexpr const char* IOS_SUBSCRIBE_BODY = R"({"device_token":"fcm-token-phone","platform":"ios"})";
constexpr const char* UNSUBSCRIBE_BODY_WITH_SESSION = R"({"device_token":"fcm-token-phone","session_token":"alice-session"})";
constexpr const char* SEND_EXCLUDING_TABLET_BODY = R"({"data":{"type":"ping"},"wait":true,"exclude_device_token":"fcm-token-tablet"})";
constexpr const char* UNREGISTERED_FCM_BODY = R"({"error":{"code":404,"message":"Requested entity was not found.","status":"NOT_FOUND","details":[{"@type":"type.googleapis.com/google.firebase.fcm.v1.FcmError","errorCode":"UNREGISTERED"}]}})";
constexpr const char* UNAVAILABLE_FCM_BODY = R"({"error":{"code":503,"message":"The service is currently unavailable.","status":"UNAVAILABLE"}})";
constexpr const char* UNREACHABLE_KRATOS_URL = "http://127.0.0.1:1";
constexpr const char* KRATOS_WHOAMI_PATH = "/sessions/whoami";
constexpr size_t BEARER_TOKEN_LIMIT = 8192;
constexpr size_t REFUSED_REQUEST_COUNT = MAX_PENDING_SENDS + 3;

/**
 * @brief The base fixture plus a second user, helpers, and a second API whose auth service is a closed port.
 */
class HttpApiExtendedFixture : public HttpApiFixture
{
protected:
    HttpApiExtendedFixture()
        : m_BobId(uuids::uuid::from_string(BOB).value())
        , m_OfflineOptions(CreateOfflineOptions())
        , m_OfflineApi(CreateOfflinePushServer(), API_KEY, MAX_PENDING_SENDS, m_Store, std::make_shared<FakeTokenStore>(), std::make_shared<FakeUsageStore>(), m_Logger, m_OfflineOptions)
    {
    }

    [[nodiscard]] drogon::HttpResponsePtr OfflineSubscribe(const std::string& body, const std::string& bearerToken)
    {
        return drogon::sync_wait(m_OfflineApi.Subscribe(CreateRequest(body, bearerToken)));
    }

    [[nodiscard]] drogon::HttpResponsePtr OfflineUnsubscribe(const std::string& body, const std::string& bearerToken)
    {
        return drogon::sync_wait(m_OfflineApi.Unsubscribe(CreateRequest(body, bearerToken)));
    }

    [[nodiscard]] drogon::HttpResponsePtr OfflineSend(const std::string& body, const std::string& bearerToken)
    {
        return drogon::sync_wait(m_OfflineApi.Send(CreateRequest(body, bearerToken)));
    }

    void SeedDeviceFor(const uuids::uuid& userId, const std::string& deviceToken, const std::string& platform)
    {
        m_Store->SeedDevice(userId, PushDevice{ .DeviceName = "unknown", .DeviceToken = deviceToken, .Platform = platform, .LastSeen = std::chrono::system_clock::now() });
    }

    [[nodiscard]] bool IsStoredFor(const uuids::uuid& userId, const std::string& deviceToken) const
    {
        return m_Store->FindDevice(userId, deviceToken).has_value();
    }

    [[nodiscard]] size_t KratosRequestCount() const
    {
        return m_Kratos.GetRequests().size();
    }

    /**
     * @brief Waits a little for background sends to finish.
     */
    [[nodiscard]] bool WaitUntilIdle() const
    {
        for (int attempt = 0; attempt < 200; ++attempt)
        {
            if (m_Api.ActiveCount() == 0)
            {
                return true;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        return false;
    }

    /**
     * @brief Whether the body is {"error": "<reason>"} with a reason that is not empty.
     */
    [[nodiscard]] static bool HasErrorReason(const drogon::HttpResponsePtr& response)
    {
        const nlohmann::json json = nlohmann::json::parse(response->getBody(), nullptr, false);
        return json.is_object() && json.contains("error") && json["error"].is_string() && !json["error"].get<std::string>().empty();
    }

    [[nodiscard]] static nlohmann::json ParseBody(const drogon::HttpResponsePtr& response)
    {
        return nlohmann::json::parse(response->getBody(), nullptr, false);
    }

    uuids::uuid m_BobId;

private:
    [[nodiscard]] static Options CreateOfflineOptions()
    {
        Options options;
        options.Kratos.PublicUrl = UNREACHABLE_KRATOS_URL;
        options.Kratos.AdminUrl = UNREACHABLE_KRATOS_URL;
        return options;
    }

    [[nodiscard]] std::shared_ptr<PushServer> CreateOfflinePushServer()
    {
        Options::PushConfig options;
        options.ProjectId = "quikpush-test";
        options.ClientEmail = "push@example.com";
        options.FcmPrivateKeyPath = SharedSigningKey().Path();
        return std::make_shared<PushServer>(options, m_Transport, std::make_shared<FakeWebPushTransport>(), CreateTestVapidSigner(), std::make_shared<FakeSessionValidator>(), m_Store, m_Logger);
    }

    Options m_OfflineOptions;
    HttpApi m_OfflineApi;
};

} // namespace

// Subscribe

TEST_CASE_METHOD(HttpApiExtendedFixture, "PUT devices stores the iOS platform", "[http]")
{
    CHECK(Subscribe(IOS_SUBSCRIBE_BODY, ALICE_TOKEN)->getStatusCode() == drogon::k204NoContent);

    const std::optional<PushDevice> device = m_Store->FindDevice(m_AliceId, PHONE);
    REQUIRE(device.has_value());
    CHECK(device->Platform == "ios");
}

TEST_CASE_METHOD(HttpApiExtendedFixture, "PUT devices stores a mixed-case platform in lowercase", "[http]")
{
    CHECK(Subscribe(R"({"device_token":"fcm-token-phone","platform":"Android"})", ALICE_TOKEN)->getStatusCode() == drogon::k204NoContent);

    const std::optional<PushDevice> device = m_Store->FindDevice(m_AliceId, PHONE);
    REQUIRE(device.has_value());
    CHECK(device->Platform == "android");
}

TEST_CASE_METHOD(HttpApiExtendedFixture, "PUT devices stores the subscription of a browser and refuses a browser without one", "[http]")
{
    CHECK(Subscribe(R"({"device_token":"fcm-token-phone","platform":"Chrome"})", ALICE_TOKEN)->getStatusCode() == drogon::k400BadRequest);
    CHECK_FALSE(IsPhoneStored());

    // The receiver's key and secret of the example in RFC 8291 section 5
    const std::string body = R"({"device_token":"fcm-token-phone","platform":"Chrome","extra":{"endpoint":"https://fcm.googleapis.com/fcm/send/abc","expirationTime":null,"keys":{"p256dh":"BCVxsr7N_eNgVRqvHtD0zTZsEc6-VV-JvLexhqUzORcxaOzi6-AYWXvTBHm4bjyPjs7Vd8pZGH6SRpkNtoIAiw4","auth":"BTBZMqHH6r4Tts7J_aSIgg"}}})";
    CHECK(Subscribe(body, ALICE_TOKEN)->getStatusCode() == drogon::k204NoContent);

    const std::optional<PushDevice> device = m_Store->FindDevice(m_AliceId, PHONE);
    REQUIRE(device.has_value());
    CHECK(device->Platform == "chrome");
    REQUIRE(device->Subscription.has_value());
    CHECK(device->Subscription->Endpoint == "https://fcm.googleapis.com/fcm/send/abc");
}

TEST_CASE_METHOD(HttpApiExtendedFixture, "PUT devices stores the device name", "[http]")
{
    CHECK(Subscribe(R"({"device_token":"fcm-token-phone","platform":"android","device_name":"Pixel 8"})", ALICE_TOKEN)->getStatusCode() == drogon::k204NoContent);

    const std::optional<PushDevice> device = m_Store->FindDevice(m_AliceId, PHONE);
    REQUIRE(device.has_value());
    CHECK(device->DeviceName == "Pixel 8");
}

TEST_CASE_METHOD(HttpApiExtendedFixture, "PUT devices registers a known device again with 204 and refreshes it", "[http]")
{
    const std::chrono::system_clock::time_point now = std::chrono::system_clock::now();
    m_Store->SeedDevice(m_AliceId, PushDevice{ .DeviceName = "unknown", .DeviceToken = PHONE, .Platform = "android", .LastSeen = now - std::chrono::hours(1) });

    CHECK(Subscribe(IOS_SUBSCRIBE_BODY, ALICE_TOKEN)->getStatusCode() == drogon::k204NoContent);

    const std::optional<PushDevice> device = m_Store->FindDevice(m_AliceId, PHONE);
    REQUIRE(device.has_value());
    CHECK(device->Platform == "ios");
    CHECK(device->LastSeen > now - std::chrono::minutes(1));
}

TEST_CASE_METHOD(HttpApiExtendedFixture, "PUT devices answers 503 with a reason when the store write fails", "[http]")
{
    m_Store->SetUpsertFails(true);

    const drogon::HttpResponsePtr response = Subscribe(SUBSCRIBE_BODY, ALICE_TOKEN);

    CHECK(response->getStatusCode() == drogon::k503ServiceUnavailable);
    CHECK(HasErrorReason(response));
    CHECK_FALSE(IsPhoneStored());
}

TEST_CASE_METHOD(HttpApiExtendedFixture, "PUT devices stores the device under the session's user only", "[http]")
{
    CHECK(Subscribe(SUBSCRIBE_BODY, BOB_TOKEN)->getStatusCode() == drogon::k204NoContent);

    CHECK(IsStoredFor(m_BobId, PHONE));
    CHECK_FALSE(IsStoredFor(m_AliceId, PHONE));
}

TEST_CASE_METHOD(HttpApiExtendedFixture, "PUT devices refuses a session whose identity id is not a UUID and stores nothing", "[http]")
{
    m_Kratos.AddSession(LEGACY_TOKEN, LEGACY_IDENTITY);

    const drogon::HttpResponsePtr response = Subscribe(SUBSCRIBE_BODY, LEGACY_TOKEN);

    CHECK(response->getStatusCode() == drogon::k400BadRequest);
    CHECK(HasErrorReason(response));
    CHECK_FALSE(IsStoredFor(m_AliceId, PHONE));
    CHECK_FALSE(IsStoredFor(m_BobId, PHONE));
}

TEST_CASE_METHOD(HttpApiExtendedFixture, "PUT devices accepts a header token of the longest allowed length", "[http]")
{
    const std::string longestToken(BEARER_TOKEN_LIMIT, 'a');
    m_Kratos.AddSession(longestToken, ALICE);

    CHECK(Subscribe(SUBSCRIBE_BODY, longestToken)->getStatusCode() == drogon::k204NoContent);
    CHECK(IsPhoneStored());
}

TEST_CASE_METHOD(HttpApiExtendedFixture, "PUT devices refuses a malformed header token without falling back to the body's", "[http]")
{
    std::string badToken;
    SECTION("longer than 8192 characters")
    {
        badToken = std::string(BEARER_TOKEN_LIMIT + 1, 'a');
    }
    SECTION("with a control character")
    {
        badToken = std::string("abc\x01") + "def";
    }
    const size_t requestsBefore = KratosRequestCount();

    const drogon::HttpResponsePtr response = Subscribe(SUBSCRIBE_BODY_WITH_SESSION, badToken);

    CHECK(response->getStatusCode() == drogon::k401Unauthorized);
    CHECK(response->getHeader("WWW-Authenticate") == "Bearer");
    CHECK(HasErrorReason(response));
    CHECK_FALSE(IsPhoneStored());
    CHECK(KratosRequestCount() == requestsBefore);
}

TEST_CASE_METHOD(HttpApiExtendedFixture, "PUT devices with an invalid body and no header token makes no auth service request", "[http]")
{
    std::string body;
    SECTION("an empty object")
    {
        body = "{}";
    }
    SECTION("not JSON")
    {
        body = "not json";
    }
    SECTION("an empty body")
    {
        body = "";
    }
    const size_t requestsBefore = KratosRequestCount();

    const drogon::HttpResponsePtr response = Subscribe(body);

    CHECK(response->getStatusCode() == drogon::k400BadRequest);
    CHECK(HasErrorReason(response));
    CHECK(KratosRequestCount() == requestsBefore);
}

TEST_CASE_METHOD(HttpApiExtendedFixture, "PUT devices answers 503 when the auth service answers 503", "[http]")
{
    m_Kratos.FailRequests("GET", KRATOS_WHOAMI_PATH, 503, "the auth service is down");

    const drogon::HttpResponsePtr response = Subscribe(SUBSCRIBE_BODY, ALICE_TOKEN);

    CHECK(response->getStatusCode() == drogon::k503ServiceUnavailable);
    CHECK(HasErrorReason(response));
    CHECK_FALSE(IsPhoneStored());
}

TEST_CASE_METHOD(HttpApiExtendedFixture, "PUT devices gives a reason even when the auth service sends none", "[http]")
{
    m_Kratos.FailRequests("GET", KRATOS_WHOAMI_PATH, 503, "");

    CHECK(HasErrorReason(Subscribe(SUBSCRIBE_BODY, ALICE_TOKEN)));
}

TEST_CASE_METHOD(HttpApiExtendedFixture, "PUT devices answers 503 when the auth service is unreachable", "[http]")
{
    const drogon::HttpResponsePtr response = OfflineSubscribe(SUBSCRIBE_BODY, ALICE_TOKEN);

    CHECK(response->getStatusCode() == drogon::k503ServiceUnavailable);
    CHECK(HasErrorReason(response));
    CHECK_FALSE(IsPhoneStored());
}

TEST_CASE_METHOD(HttpApiExtendedFixture, "PUT devices adds WWW-Authenticate when the auth service rejects the token", "[http]")
{
    const drogon::HttpResponsePtr response = Subscribe(SUBSCRIBE_BODY, "expired-session");

    CHECK(response->getStatusCode() == drogon::k401Unauthorized);
    CHECK(response->getHeader("WWW-Authenticate") == "Bearer");
    CHECK(HasErrorReason(response));
}

TEST_CASE_METHOD(HttpApiExtendedFixture, "Refused device requests free their slots", "[http]")
{
    std::function<drogon::HttpResponsePtr()> refused;
    SECTION("no token")
    {
        refused = [this]() { return Subscribe(SUBSCRIBE_BODY); };
    }
    SECTION("an invalid body")
    {
        refused = [this]() { return Subscribe("{}", ALICE_TOKEN); };
    }
    SECTION("a token the auth service rejects")
    {
        refused = [this]() { return Unsubscribe(UNSUBSCRIBE_BODY, "expired-session"); };
    }
    SECTION("a malformed header token")
    {
        refused = [this]() { return Subscribe(SUBSCRIBE_BODY, std::string(BEARER_TOKEN_LIMIT + 1, 'a')); };
    }
    SECTION("a failed store write")
    {
        m_Store->SetUpsertFails(true);
        refused = [this]() { return Subscribe(SUBSCRIBE_BODY, ALICE_TOKEN); };
    }
    SECTION("an unavailable auth service")
    {
        m_Kratos.SetUnavailable(true);
        refused = [this]() { return Unsubscribe(UNSUBSCRIBE_BODY, ALICE_TOKEN); };
    }

    for (size_t i = 0; i < REFUSED_REQUEST_COUNT; ++i)
    {
        CHECK(refused()->getStatusCode() >= drogon::k400BadRequest);
    }
    m_Store->SetUpsertFails(false);
    m_Kratos.SetUnavailable(false);

    CHECK(m_Api.ActiveCount() == 0);
    CHECK(Subscribe(SUBSCRIBE_BODY, ALICE_TOKEN)->getStatusCode() == drogon::k204NoContent);
    CHECK(Unsubscribe(UNSUBSCRIBE_BODY, ALICE_TOKEN)->getStatusCode() == drogon::k204NoContent);
    CHECK(m_Api.ActiveCount() == 0);
}

// Unsubscribe

TEST_CASE_METHOD(HttpApiExtendedFixture, "DELETE devices takes the session token from the body", "[http]")
{
    SeedPhone();

    CHECK(Unsubscribe(UNSUBSCRIBE_BODY_WITH_SESSION)->getStatusCode() == drogon::k204NoContent);
    CHECK_FALSE(IsPhoneStored());
}

TEST_CASE_METHOD(HttpApiExtendedFixture, "DELETE devices lets the header's session token win over the body's", "[http]")
{
    SeedPhone();

    SECTION("an invalid header token is refused")
    {
        CHECK(Unsubscribe(UNSUBSCRIBE_BODY_WITH_SESSION, "expired-session")->getStatusCode() == drogon::k401Unauthorized);
    }
    SECTION("another user's header token removes nothing of Alice's")
    {
        CHECK(Unsubscribe(UNSUBSCRIBE_BODY_WITH_SESSION, BOB_TOKEN)->getStatusCode() == drogon::k404NotFound);
    }

    CHECK(IsPhoneStored());
}

TEST_CASE_METHOD(HttpApiExtendedFixture, "DELETE devices leaves another user's registration of the same device alone", "[http]")
{
    SeedPhone();
    SeedDeviceFor(m_BobId, PHONE, "android");

    CHECK(Unsubscribe(UNSUBSCRIBE_BODY, BOB_TOKEN)->getStatusCode() == drogon::k204NoContent);

    CHECK_FALSE(IsStoredFor(m_BobId, PHONE));
    CHECK(IsPhoneStored());
}

TEST_CASE_METHOD(HttpApiExtendedFixture, "DELETE devices refuses a session whose identity id is not a UUID", "[http]")
{
    SeedPhone();
    m_Kratos.AddSession(LEGACY_TOKEN, LEGACY_IDENTITY);

    const drogon::HttpResponsePtr response = Unsubscribe(UNSUBSCRIBE_BODY, LEGACY_TOKEN);

    CHECK(response->getStatusCode() == drogon::k400BadRequest);
    CHECK(HasErrorReason(response));
    CHECK(IsPhoneStored());
}

TEST_CASE_METHOD(HttpApiExtendedFixture, "DELETE devices refuses a malformed header token without falling back to the body's", "[http]")
{
    SeedPhone();
    std::string badToken;
    SECTION("longer than 8192 characters")
    {
        badToken = std::string(BEARER_TOKEN_LIMIT + 1, 'a');
    }
    SECTION("with a control character")
    {
        badToken = std::string("abc\x01") + "def";
    }
    const size_t requestsBefore = KratosRequestCount();

    const drogon::HttpResponsePtr response = Unsubscribe(UNSUBSCRIBE_BODY_WITH_SESSION, badToken);

    CHECK(response->getStatusCode() == drogon::k401Unauthorized);
    CHECK(response->getHeader("WWW-Authenticate") == "Bearer");
    CHECK(IsPhoneStored());
    CHECK(KratosRequestCount() == requestsBefore);
}

TEST_CASE_METHOD(HttpApiExtendedFixture, "DELETE devices with an invalid body and no header token makes no auth service request", "[http]")
{
    const size_t requestsBefore = KratosRequestCount();

    const drogon::HttpResponsePtr response = Unsubscribe("{}");

    CHECK(response->getStatusCode() == drogon::k400BadRequest);
    CHECK(HasErrorReason(response));
    CHECK(KratosRequestCount() == requestsBefore);
}

TEST_CASE_METHOD(HttpApiExtendedFixture, "DELETE devices answers 503 when the auth service answers 503", "[http]")
{
    SeedPhone();
    m_Kratos.FailRequests("GET", KRATOS_WHOAMI_PATH, 503, "the auth service is down");

    const drogon::HttpResponsePtr response = Unsubscribe(UNSUBSCRIBE_BODY, ALICE_TOKEN);

    CHECK(response->getStatusCode() == drogon::k503ServiceUnavailable);
    CHECK(HasErrorReason(response));
    CHECK(IsPhoneStored());
}

TEST_CASE_METHOD(HttpApiExtendedFixture, "DELETE devices answers 503 when the auth service is unreachable", "[http]")
{
    SeedPhone();

    const drogon::HttpResponsePtr response = OfflineUnsubscribe(UNSUBSCRIBE_BODY, ALICE_TOKEN);

    CHECK(response->getStatusCode() == drogon::k503ServiceUnavailable);
    CHECK(HasErrorReason(response));
    CHECK(IsPhoneStored());
}

TEST_CASE_METHOD(HttpApiExtendedFixture, "DELETE devices adds WWW-Authenticate when the auth service rejects the token", "[http]")
{
    SeedPhone();

    const drogon::HttpResponsePtr response = Unsubscribe(UNSUBSCRIBE_BODY, "expired-session");

    CHECK(response->getStatusCode() == drogon::k401Unauthorized);
    CHECK(response->getHeader("WWW-Authenticate") == "Bearer");
    CHECK(IsPhoneStored());
}

// Send

TEST_CASE_METHOD(HttpApiExtendedFixture, "POST messages goes only to the devices of the session's user", "[http]")
{
    SeedPhone();
    SeedDeviceFor(m_BobId, BOB_PHONE, "android");

    const drogon::HttpResponsePtr response = Send(SEND_AND_WAIT_BODY);

    REQUIRE(response->getStatusCode() == drogon::k200OK);
    CHECK(ParseBody(response).at("sent") == 1);
    CHECK(m_Transport->GetSentDeviceTokens() == std::vector<std::string>{ PHONE });

    m_Transport->ClearRecords();
    REQUIRE(Send(SEND_AND_WAIT_BODY, BOB_TOKEN)->getStatusCode() == drogon::k200OK);
    CHECK(m_Transport->GetSentDeviceTokens() == std::vector<std::string>{ BOB_PHONE });
}

TEST_CASE_METHOD(HttpApiExtendedFixture, "POST messages leaves out the excluded device", "[http]")
{
    SeedPhone();
    SeedDeviceFor(m_AliceId, TABLET, "android");

    const drogon::HttpResponsePtr response = Send(SEND_EXCLUDING_TABLET_BODY);

    REQUIRE(response->getStatusCode() == drogon::k200OK);
    CHECK(ParseBody(response) == nlohmann::json::parse(R"({"sent":1,"failed":0,"removed":0,"skipped":0})"));
    CHECK(m_Transport->GetSentDeviceTokens() == std::vector<std::string>{ PHONE });
    CHECK(IsStoredFor(m_AliceId, TABLET));
}

TEST_CASE_METHOD(HttpApiExtendedFixture, "POST messages with wait counts skipped, failed and removed devices", "[http]")
{
    nlohmann::json expected;
    bool isPhoneKept = true;
    SECTION("an iOS device is skipped")
    {
        m_Store->SeedDevice(m_AliceId, PushDevice{ .DeviceName = "unknown", .DeviceToken = PHONE, .Platform = "ios", .LastSeen = std::chrono::system_clock::now() });
        expected = nlohmann::json::parse(R"({"sent":0,"failed":0,"removed":0,"skipped":1})");
    }
    SECTION("an FCM failure is counted as failed")
    {
        SeedPhone();
        m_Transport->QueueSendResponse(PHONE, HttpResult{ .Status = 503, .Body = UNAVAILABLE_FCM_BODY });
        expected = nlohmann::json::parse(R"({"sent":0,"failed":1,"removed":0,"skipped":0})");
    }
    SECTION("an unregistered token is removed")
    {
        SeedPhone();
        m_Transport->QueueSendResponse(PHONE, HttpResult{ .Status = 404, .Body = UNREGISTERED_FCM_BODY });
        expected = nlohmann::json::parse(R"({"sent":0,"failed":0,"removed":1,"skipped":0})");
        isPhoneKept = false;
    }

    const drogon::HttpResponsePtr response = Send(SEND_AND_WAIT_BODY);

    REQUIRE(response->getStatusCode() == drogon::k200OK);
    CHECK(ParseBody(response) == expected);
    CHECK(IsPhoneStored() == isPhoneKept);
}

TEST_CASE_METHOD(HttpApiExtendedFixture, "POST messages refuses the API key", "[http]")
{
    SeedPhone();

    CHECK(Send(SEND_AND_WAIT_BODY, API_KEY)->getStatusCode() == drogon::k401Unauthorized);
    CHECK(Send(SEND_BODY, API_KEY)->getStatusCode() == drogon::k401Unauthorized);
    CHECK(m_Transport->GetSends().empty());
}

TEST_CASE_METHOD(HttpApiExtendedFixture, "POST messages adds WWW-Authenticate when the auth service rejects the token", "[http]")
{
    const drogon::HttpResponsePtr response = Send(SEND_AND_WAIT_BODY, "expired-session");

    CHECK(response->getStatusCode() == drogon::k401Unauthorized);
    CHECK(response->getHeader("WWW-Authenticate") == "Bearer");
    CHECK(HasErrorReason(response));
}

TEST_CASE_METHOD(HttpApiExtendedFixture, "POST messages answers 503 and sends nothing when the auth service answers 503", "[http]")
{
    SeedPhone();
    m_Kratos.FailRequests("GET", KRATOS_WHOAMI_PATH, 503, "the auth service is down");

    const drogon::HttpResponsePtr waited = Send(SEND_AND_WAIT_BODY);
    CHECK(waited->getStatusCode() == drogon::k503ServiceUnavailable);
    CHECK(HasErrorReason(waited));
    CHECK(Send(SEND_BODY)->getStatusCode() == drogon::k503ServiceUnavailable);

    CHECK(m_Transport->GetSends().empty());
    CHECK(m_Api.ActiveCount() == 0);
}

TEST_CASE_METHOD(HttpApiExtendedFixture, "POST messages answers 503 and sends nothing when the auth service is unreachable", "[http]")
{
    SeedPhone();

    const drogon::HttpResponsePtr response = OfflineSend(SEND_AND_WAIT_BODY, ALICE_TOKEN);

    CHECK(response->getStatusCode() == drogon::k503ServiceUnavailable);
    CHECK(HasErrorReason(response));
    CHECK(m_Transport->GetSends().empty());
}

TEST_CASE_METHOD(HttpApiExtendedFixture, "Refused sends free their slots", "[http]")
{
    SeedPhone();
    std::function<drogon::HttpResponsePtr()> refused;
    SECTION("no token")
    {
        refused = [this]() { return Send(SEND_BODY, ""); };
    }
    SECTION("a token the auth service rejects")
    {
        refused = [this]() { return Send(SEND_BODY, "expired-session"); };
    }
    SECTION("a malformed header token")
    {
        refused = [this]() { return Send(SEND_BODY, std::string(BEARER_TOKEN_LIMIT + 1, 'a')); };
    }
    SECTION("an invalid body")
    {
        refused = [this]() { return Send("{}"); };
    }
    SECTION("an unavailable auth service")
    {
        m_Kratos.SetUnavailable(true);
        refused = [this]() { return Send(SEND_BODY); };
    }
    SECTION("a waited send whose store lookup fails")
    {
        m_Store->SetFindFails(true);
        refused = [this]() { return Send(SEND_AND_WAIT_BODY); };
    }

    for (size_t i = 0; i < REFUSED_REQUEST_COUNT; ++i)
    {
        CHECK(refused()->getStatusCode() >= drogon::k400BadRequest);
    }
    m_Kratos.SetUnavailable(false);
    m_Store->SetFindFails(false);

    CHECK(m_Api.ActiveCount() == 0);
    CHECK(Send(SEND_AND_WAIT_BODY)->getStatusCode() == drogon::k200OK);
    CHECK(Send(SEND_BODY)->getStatusCode() == drogon::k202Accepted);
    CHECK(WaitUntilIdle());
}

TEST_CASE_METHOD(HttpApiExtendedFixture, "A waited send counts as active while it runs", "[http]")
{
    SeedPhone();
    m_Transport->SendGate().Close();
    drogon::HttpResponsePtr response;
    std::thread sender([this, &response]() { response = Send(SEND_AND_WAIT_BODY); });

    bool hasReachedGate = false;
    for (int attempt = 0; attempt < 500 && !hasReachedGate; ++attempt)
    {
        hasReachedGate = m_Transport->SendGate().WaitingCount() == 1;
        if (!hasReachedGate)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
    }
    const size_t activeWhileRunning = m_Api.ActiveCount();
    m_Transport->SendGate().Open();
    sender.join();

    CHECK(hasReachedGate);
    CHECK(activeWhileRunning == 1);
    REQUIRE(response);
    CHECK(response->getStatusCode() == drogon::k200OK);
    CHECK(m_Api.ActiveCount() == 0);
}

TEST_CASE_METHOD(HttpApiExtendedFixture, "A background send whose store lookup fails still answers 202 and frees its slot", "[http]")
{
    SeedPhone();
    m_Store->SetFindFails(true);

    CHECK(Send(SEND_BODY)->getStatusCode() == drogon::k202Accepted);

    CHECK(WaitUntilIdle());
    CHECK(m_Transport->GetSends().empty());
    m_Store->SetFindFails(false);
    CHECK(Send(SEND_AND_WAIT_BODY)->getStatusCode() == drogon::k200OK);
}

// Close

TEST_CASE_METHOD(HttpApiExtendedFixture, "Closing the API refuses DELETE devices with 503 and keeps the device", "[http]")
{
    SeedPhone();
    m_Api.Close();

    const drogon::HttpResponsePtr response = Unsubscribe(UNSUBSCRIBE_BODY, ALICE_TOKEN);

    CHECK(response->getStatusCode() == drogon::k503ServiceUnavailable);
    CHECK(HasErrorReason(response));
    CHECK(IsPhoneStored());
    CHECK(m_Api.ActiveCount() == 0);
}

TEST_CASE_METHOD(HttpApiExtendedFixture, "Closing the API refuses PUT devices and stores nothing", "[http]")
{
    m_Api.Close();

    CHECK(Subscribe(SUBSCRIBE_BODY, ALICE_TOKEN)->getStatusCode() == drogon::k503ServiceUnavailable);
    CHECK_FALSE(IsPhoneStored());
}

TEST_CASE_METHOD(HttpApiExtendedFixture, "Closing the API refuses POST messages and sends nothing", "[http]")
{
    SeedPhone();
    m_Api.Close();

    CHECK(Send(SEND_AND_WAIT_BODY)->getStatusCode() == drogon::k503ServiceUnavailable);
    CHECK(m_Transport->GetSends().empty());
}

// ListDevices

namespace
{

constexpr int64_t PHONE_LAST_SEEN_MS = 1767225600123;
constexpr int64_t TABLET_LAST_SEEN_MS = 1767312000456;

/**
 * @brief The extended fixture plus a helper that calls GET /v1/devices.
 */
class HttpApiListDevicesFixture : public HttpApiExtendedFixture
{
protected:
    HttpApiListDevicesFixture()
        : m_OfflineListOptions(CreateOfflineListOptions())
        , m_OfflineListApi(CreateOfflineListApi())
    {
    }

    [[nodiscard]] drogon::HttpResponsePtr ListDevices(const std::string& body, const std::string& bearerToken = std::string())
    {
        return drogon::sync_wait(m_Api.ListDevices(CreateRequest(body, bearerToken)));
    }

    [[nodiscard]] drogon::HttpResponsePtr OfflineListDevices(const std::string& body, const std::string& bearerToken)
    {
        return drogon::sync_wait(m_OfflineListApi->ListDevices(CreateRequest(body, bearerToken)));
    }

    void SeedNamedDevice(const uuids::uuid& userId, const std::string& name, const std::string& deviceToken, const std::string& platform, int64_t lastSeenMs)
    {
        const std::chrono::system_clock::time_point lastSeen{ std::chrono::milliseconds(lastSeenMs) };
        m_Store->SeedDevice(userId, PushDevice{ .DeviceName = name, .DeviceToken = deviceToken, .Platform = platform, .LastSeen = lastSeen });
    }

    /**
     * @brief The entry of the "devices" array whose token matches, or null when there is none.
     */
    [[nodiscard]] static nlohmann::json FindListedDevice(const nlohmann::json& body, const std::string& deviceToken)
    {
        for (const nlohmann::json& device : body.at("devices"))
        {
            if (device.at("token") == deviceToken)
            {
                return device;
            }
        }
        return nlohmann::json();
    }

private:
    [[nodiscard]] static Options CreateOfflineListOptions()
    {
        Options options;
        options.Kratos.PublicUrl = UNREACHABLE_KRATOS_URL;
        options.Kratos.AdminUrl = UNREACHABLE_KRATOS_URL;
        return options;
    }

    [[nodiscard]] std::unique_ptr<HttpApi> CreateOfflineListApi()
    {
        Options::PushConfig pushOptions;
        pushOptions.ProjectId = "quikpush-test";
        pushOptions.ClientEmail = "push@example.com";
        pushOptions.FcmPrivateKeyPath = SharedSigningKey().Path();
        std::shared_ptr<PushServer> pushServer = std::make_shared<PushServer>(pushOptions, m_Transport, std::make_shared<FakeWebPushTransport>(), CreateTestVapidSigner(), std::make_shared<FakeSessionValidator>(), m_Store, m_Logger);
        return std::make_unique<HttpApi>(std::move(pushServer), API_KEY, MAX_PENDING_SENDS, m_Store, std::make_shared<FakeTokenStore>(), std::make_shared<FakeUsageStore>(), m_Logger, m_OfflineListOptions);
    }

    Options m_OfflineListOptions;

protected:
    std::unique_ptr<HttpApi> m_OfflineListApi;
};

} // namespace

TEST_CASE_METHOD(HttpApiListDevicesFixture, "GET devices lists the caller's devices with name, token, last_seen and platform", "[http]")
{
    SeedNamedDevice(m_AliceId, "Alice's phone", PHONE, "android", PHONE_LAST_SEEN_MS);
    SeedNamedDevice(m_AliceId, "Alice's tablet", TABLET, "ios", TABLET_LAST_SEEN_MS);

    const drogon::HttpResponsePtr response = ListDevices(SUBSCRIBE_BODY, ALICE_TOKEN);

    REQUIRE(response->getStatusCode() == drogon::k200OK);
    CHECK(response->getContentType() == drogon::CT_APPLICATION_JSON);
    const nlohmann::json body = ParseBody(response);
    REQUIRE(body.is_object());
    CHECK(body.at("num_devices") == 2);
    REQUIRE(body.at("devices").is_array());
    CHECK(body.at("devices").size() == 2);

    const nlohmann::json phone = FindListedDevice(body, PHONE);
    REQUIRE(phone.is_object());
    CHECK(phone.at("name") == "Alice's phone");
    CHECK(phone.at("platform") == "android");
    CHECK(phone.at("last_seen") == PHONE_LAST_SEEN_MS);

    const nlohmann::json tablet = FindListedDevice(body, TABLET);
    REQUIRE(tablet.is_object());
    CHECK(tablet.at("name") == "Alice's tablet");
    CHECK(tablet.at("platform") == "ios");
    CHECK(tablet.at("last_seen") == TABLET_LAST_SEEN_MS);
}

TEST_CASE_METHOD(HttpApiListDevicesFixture, "GET devices does not return the subscription of a browser", "[http]")
{
    m_Store->SeedDevice(m_AliceId, PushDevice{ .DeviceName = "laptop", .DeviceToken = PHONE, .Platform = "firefox", .LastSeen = std::chrono::system_clock::now(), .Subscription = WebPushSubscription{ .Endpoint = "https://fcm.googleapis.com/SECRET-ENDPOINT", .P256dh = "SECRET-KEY", .Auth = "SECRET-AUTH" } });

    const drogon::HttpResponsePtr response = ListDevices(SUBSCRIBE_BODY, ALICE_TOKEN);

    REQUIRE(response->getStatusCode() == drogon::k200OK);
    CHECK(ParseBody(response).at("num_devices") == 1);
    CHECK_FALSE(std::string(response->body()).contains("SECRET"));
}

TEST_CASE_METHOD(HttpApiListDevicesFixture, "GET devices answers 200 with an empty list when the user has no devices", "[http]")
{
    const drogon::HttpResponsePtr response = ListDevices(SUBSCRIBE_BODY, ALICE_TOKEN);

    REQUIRE(response->getStatusCode() == drogon::k200OK);
    const nlohmann::json body = ParseBody(response);
    CHECK(body.at("num_devices") == 0);
    REQUIRE(body.at("devices").is_array());
    CHECK(body.at("devices").empty());
}

TEST_CASE_METHOD(HttpApiListDevicesFixture, "GET devices lists only the session user's devices", "[http]")
{
    SeedNamedDevice(m_AliceId, "Alice's phone", PHONE, "android", PHONE_LAST_SEEN_MS);
    SeedNamedDevice(m_BobId, "Bob's phone", BOB_PHONE, "android", TABLET_LAST_SEEN_MS);

    SECTION("Alice sees only her device")
    {
        const nlohmann::json body = ParseBody(ListDevices(SUBSCRIBE_BODY, ALICE_TOKEN));
        CHECK(body.at("num_devices") == 1);
        CHECK(FindListedDevice(body, PHONE).is_object());
        CHECK(FindListedDevice(body, BOB_PHONE).is_null());
    }
    SECTION("Bob sees only his device")
    {
        const nlohmann::json body = ParseBody(ListDevices(SUBSCRIBE_BODY, BOB_TOKEN));
        CHECK(body.at("num_devices") == 1);
        CHECK(FindListedDevice(body, BOB_PHONE).is_object());
        CHECK(FindListedDevice(body, PHONE).is_null());
    }
}

TEST_CASE_METHOD(HttpApiListDevicesFixture, "GET devices lists the same device token once for each user who registered it", "[http]")
{
    SeedNamedDevice(m_AliceId, "Shared", PHONE, "android", PHONE_LAST_SEEN_MS);
    SeedNamedDevice(m_BobId, "Shared", PHONE, "android", PHONE_LAST_SEEN_MS);

    CHECK(ParseBody(ListDevices(SUBSCRIBE_BODY, ALICE_TOKEN)).at("num_devices") == 1);
    CHECK(ParseBody(ListDevices(SUBSCRIBE_BODY, BOB_TOKEN)).at("num_devices") == 1);
}

TEST_CASE_METHOD(HttpApiListDevicesFixture, "GET devices num_devices matches the length of the devices array", "[http]")
{
    const std::vector<std::string> tokens{ "fcm-a", "fcm-b", "fcm-c", "fcm-d", "fcm-e" };
    for (const std::string& token : tokens)
    {
        SeedNamedDevice(m_AliceId, token, token, "android", PHONE_LAST_SEEN_MS);
    }

    const nlohmann::json body = ParseBody(ListDevices(SUBSCRIBE_BODY, ALICE_TOKEN));

    CHECK(body.at("num_devices") == tokens.size());
    CHECK(body.at("devices").size() == tokens.size());
    for (const std::string& token : tokens)
    {
        CHECK(FindListedDevice(body, token).is_object());
    }
}

TEST_CASE_METHOD(HttpApiListDevicesFixture, "GET devices does not change the stored devices", "[http]")
{
    SeedNamedDevice(m_AliceId, "Alice's phone", PHONE, "android", PHONE_LAST_SEEN_MS);

    REQUIRE(ListDevices(SUBSCRIBE_BODY, ALICE_TOKEN)->getStatusCode() == drogon::k200OK);

    const std::optional<PushDevice> device = m_Store->FindDevice(m_AliceId, PHONE);
    REQUIRE(device.has_value());
    CHECK(device->DeviceName == "Alice's phone");
    CHECK(device->Platform == "android");
    CHECK(std::chrono::duration_cast<std::chrono::milliseconds>(device->LastSeen.time_since_epoch()).count() == PHONE_LAST_SEEN_MS);
}

TEST_CASE_METHOD(HttpApiListDevicesFixture, "GET devices without a token answers 401 with a challenge and a reason", "[http]")
{
    const size_t requestsBefore = KratosRequestCount();

    const drogon::HttpResponsePtr response = ListDevices(SUBSCRIBE_BODY);

    CHECK(response->getStatusCode() == drogon::k401Unauthorized);
    CHECK(response->getHeader("WWW-Authenticate") == "Bearer");
    CHECK(HasErrorReason(response));
    CHECK(KratosRequestCount() == requestsBefore);
}

TEST_CASE_METHOD(HttpApiListDevicesFixture, "GET devices adds WWW-Authenticate when the auth service rejects the token", "[http]")
{
    SeedPhone();

    const drogon::HttpResponsePtr response = ListDevices(SUBSCRIBE_BODY, "expired-session");

    CHECK(response->getStatusCode() == drogon::k401Unauthorized);
    CHECK(response->getHeader("WWW-Authenticate") == "Bearer");
    CHECK(HasErrorReason(response));
    CHECK_FALSE(response->getBody().contains(PHONE));
}

TEST_CASE_METHOD(HttpApiListDevicesFixture, "GET devices refuses a malformed header token without asking the auth service", "[http]")
{
    std::string badToken;
    SECTION("longer than 8192 characters")
    {
        badToken = std::string(BEARER_TOKEN_LIMIT + 1, 'a');
    }
    SECTION("with a control character")
    {
        badToken = std::string("abc\x01") + "def";
    }
    const size_t requestsBefore = KratosRequestCount();

    const drogon::HttpResponsePtr response = ListDevices(SUBSCRIBE_BODY_WITH_SESSION, badToken);

    CHECK(response->getStatusCode() == drogon::k401Unauthorized);
    CHECK(response->getHeader("WWW-Authenticate") == "Bearer");
    CHECK(HasErrorReason(response));
    CHECK(KratosRequestCount() == requestsBefore);
}

TEST_CASE_METHOD(HttpApiListDevicesFixture, "GET devices accepts a header token of the longest allowed length", "[http]")
{
    const std::string longestToken(BEARER_TOKEN_LIMIT, 'a');
    m_Kratos.AddSession(longestToken, ALICE);
    SeedPhone();

    const drogon::HttpResponsePtr response = ListDevices(SUBSCRIBE_BODY, longestToken);

    REQUIRE(response->getStatusCode() == drogon::k200OK);
    CHECK(ParseBody(response).at("num_devices") == 1);
}

TEST_CASE_METHOD(HttpApiListDevicesFixture, "GET devices with another user's header token lists that user's devices, not the body's", "[http]")
{
    SeedPhone();

    const nlohmann::json body = ParseBody(ListDevices(SUBSCRIBE_BODY_WITH_SESSION, BOB_TOKEN));

    CHECK(body.at("num_devices") == 0);
}

TEST_CASE_METHOD(HttpApiListDevicesFixture, "GET devices ignores the body", "[http]")
{
    std::string body;
    SECTION("no body")
    {
        body = "";
    }
    SECTION("not JSON")
    {
        body = "not json";
    }
    SeedPhone();

    const drogon::HttpResponsePtr response = ListDevices(body, ALICE_TOKEN);

    REQUIRE(response->getStatusCode() == drogon::k200OK);
    CHECK(ParseBody(response).at("num_devices") == 1);
}

TEST_CASE_METHOD(HttpApiListDevicesFixture, "GET devices answers 503 when the auth service answers 503", "[http]")
{
    SeedPhone();
    m_Kratos.FailRequests("GET", KRATOS_WHOAMI_PATH, 503, "the auth service is down");

    const drogon::HttpResponsePtr response = ListDevices(SUBSCRIBE_BODY, ALICE_TOKEN);

    CHECK(response->getStatusCode() == drogon::k503ServiceUnavailable);
    CHECK(HasErrorReason(response));
}

TEST_CASE_METHOD(HttpApiListDevicesFixture, "GET devices answers 503 when the auth service is unavailable", "[http]")
{
    m_Kratos.SetUnavailable(true);

    CHECK(ListDevices(SUBSCRIBE_BODY, ALICE_TOKEN)->getStatusCode() == drogon::k503ServiceUnavailable);
}

TEST_CASE_METHOD(HttpApiListDevicesFixture, "GET devices answers 503 when the auth service is unreachable", "[http]")
{
    const drogon::HttpResponsePtr response = OfflineListDevices(SUBSCRIBE_BODY, ALICE_TOKEN);

    CHECK(response->getStatusCode() == drogon::k503ServiceUnavailable);
    CHECK(HasErrorReason(response));
}

TEST_CASE_METHOD(HttpApiListDevicesFixture, "GET devices answers 500 with a reason when the store lookup fails", "[http]")
{
    SeedPhone();
    m_Store->SetFindFails(true);

    const drogon::HttpResponsePtr response = ListDevices(SUBSCRIBE_BODY, ALICE_TOKEN);

    CHECK(response->getStatusCode() == drogon::k500InternalServerError);
    CHECK(HasErrorReason(response));
    CHECK(IsPhoneStored());
}

TEST_CASE_METHOD(HttpApiListDevicesFixture, "GET devices refuses a session whose identity id is not a UUID", "[http]")
{
    m_Kratos.AddSession(LEGACY_TOKEN, LEGACY_IDENTITY);

    const drogon::HttpResponsePtr response = ListDevices(SUBSCRIBE_BODY, LEGACY_TOKEN);

    CHECK(response->getStatusCode() >= drogon::k400BadRequest);
    CHECK(HasErrorReason(response));
}

TEST_CASE_METHOD(HttpApiListDevicesFixture, "Closing the API refuses GET devices with 503", "[http]")
{
    SeedPhone();
    m_Api.Close();

    const drogon::HttpResponsePtr response = ListDevices(SUBSCRIBE_BODY, ALICE_TOKEN);

    CHECK(response->getStatusCode() == drogon::k503ServiceUnavailable);
    CHECK(HasErrorReason(response));
    CHECK(m_Api.ActiveCount() == 0);
}

TEST_CASE_METHOD(HttpApiListDevicesFixture, "GET devices frees its slot whether it succeeds or is refused", "[http]")
{
    SeedPhone();
    std::function<drogon::HttpResponsePtr()> request;
    SECTION("a successful listing")
    {
        request = [this]() { return ListDevices(SUBSCRIBE_BODY, ALICE_TOKEN); };
    }
    SECTION("no token")
    {
        request = [this]() { return ListDevices(SUBSCRIBE_BODY); };
    }
    SECTION("a token the auth service rejects")
    {
        request = [this]() { return ListDevices(SUBSCRIBE_BODY, "expired-session"); };
    }
    SECTION("an unavailable auth service")
    {
        m_Kratos.SetUnavailable(true);
        request = [this]() { return ListDevices(SUBSCRIBE_BODY, ALICE_TOKEN); };
    }
    SECTION("a failed store lookup")
    {
        m_Store->SetFindFails(true);
        request = [this]() { return ListDevices(SUBSCRIBE_BODY, ALICE_TOKEN); };
    }

    for (size_t i = 0; i < REFUSED_REQUEST_COUNT; ++i)
    {
        CHECK(request());
    }
    m_Kratos.SetUnavailable(false);
    m_Store->SetFindFails(false);

    CHECK(m_Api.ActiveCount() == 0);
    CHECK(ListDevices(SUBSCRIBE_BODY, ALICE_TOKEN)->getStatusCode() == drogon::k200OK);
    CHECK(Subscribe(SUBSCRIBE_BODY, ALICE_TOKEN)->getStatusCode() == drogon::k204NoContent);
    CHECK(m_Api.ActiveCount() == 0);
}

namespace
{

constexpr const char* VAPID_PUBLIC_KEY = "vapid-public-key";
constexpr const char* VAPID_PRIVATE_KEY = "vapid-private-key";

/**
 * @brief The extended fixture with VAPID keys in its options.
 */
class HttpApiVapidFixture : public HttpApiExtendedFixture
{
protected:
    HttpApiVapidFixture()
    {
        m_Options.Vapid.PublicKey = VAPID_PUBLIC_KEY;
        m_Options.Vapid.PrivateKey = VAPID_PRIVATE_KEY;
    }

    [[nodiscard]] drogon::HttpResponsePtr GetVapidPublicKey(const std::string& bearerToken = std::string())
    {
        return drogon::sync_wait(m_Api.GetVapidPublicKey(CreateRequest("", bearerToken)));
    }
};

} // namespace

TEST_CASE_METHOD(HttpApiVapidFixture, "GET vapid public-key answers 200 with only the configured public key", "[http]")
{
    const drogon::HttpResponsePtr response = GetVapidPublicKey();

    REQUIRE(response->getStatusCode() == drogon::k200OK);
    CHECK(response->getContentType() == drogon::CT_APPLICATION_JSON);
    // The whole body is compared, so that the private key cannot be in it
    CHECK(nlohmann::json::parse(response->getBody()) == nlohmann::json{ { "public_key", VAPID_PUBLIC_KEY } });
}

TEST_CASE_METHOD(HttpApiVapidFixture, "GET vapid public-key ignores the session token and makes no auth service request", "[http]")
{
    m_Kratos.SetUnavailable(true);

    for (const std::string& token : { std::string(), std::string(ALICE_TOKEN), std::string("expired-session") })
    {
        INFO(token);
        CHECK(GetVapidPublicKey(token)->getStatusCode() == drogon::k200OK);
    }
    CHECK(KratosRequestCount() == 0);
}

} // namespace QuikPush::Tests

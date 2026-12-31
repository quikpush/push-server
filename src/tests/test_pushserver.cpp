// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#include <pushserver/data/ipushdevicestore.hpp>
#include <pushserver/net/httpclientpool.hpp>
#include <pushserver/options.hpp>
#include <pushserver/push/pushserver.hpp>
#include <pushserver/push/webpushsubscription.hpp>
#include <pushserver/utils/base64.hpp>
#include <pushserver/utils/error.hpp>
#include <pushserver/utils/logger.hpp>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <drogon/utils/coroutine.h>
#include <nlohmann/json.hpp>
#include <nlohmann/json_fwd.hpp>
#include <stduuid/uuid.h>
#include <tests/support/fakefcmtransport.hpp>
#include <tests/support/fakepushdevicestore.hpp>
#include <tests/support/fakesessionvalidator.hpp>
#include <tests/support/fakewebpushtransport.hpp>
#include <tests/support/signingkey.hpp>
#include <tests/support/webpushkeys.hpp>
#include <trantor/net/EventLoop.h>
#include <trantor/net/EventLoopThread.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <latch>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace QuikPush::Tests
{

namespace
{

constexpr std::array<uuids::uuid::value_type, 16> ALICE_USER_ID_BYTES{ { 0x3d, 0x10, 0x04, 0x3a, 0x76, 0x58, 0x4e, 0xac, 0xae, 0xd6, 0xf7, 0x2f, 0xd0, 0x06, 0x7f, 0x4b } };
constexpr uuids::uuid ALICE_USER_ID(ALICE_USER_ID_BYTES);

constexpr const char* PHONE = "fcm-token-phone";
constexpr const char* TABLET = "fcm-token-tablet";
constexpr const char* IPHONE = "apns-token-iphone";

constexpr const char* PROJECT_ID = "quikpush-test";
constexpr const char* CLIENT_EMAIL = "push@quikpush-test.iam.gserviceaccount.com";

constexpr const char* UNREGISTERED_BODY = R"({"error":{"code":404,"message":"Requested entity was not found.","status":"NOT_FOUND","details":[{"@type":"type.googleapis.com/google.firebase.fcm.v1.FcmError","errorCode":"UNREGISTERED"}]}})";
constexpr const char* INVALID_TOKEN_BODY = R"({"error":{"code":400,"message":"The registration token is not a valid FCM registration token","status":"INVALID_ARGUMENT","details":[{"@type":"type.googleapis.com/google.firebase.fcm.v1.FcmError","errorCode":"INVALID_ARGUMENT"},{"@type":"type.googleapis.com/google.rpc.BadRequest","fieldViolations":[{"field":"message.token","description":"The registration token is not a valid FCM registration token"}]}]}})";
constexpr const char* INVALID_DATA_BODY = R"({"error":{"code":400,"message":"Invalid data payload key: gcm.test","status":"INVALID_ARGUMENT","details":[{"@type":"type.googleapis.com/google.firebase.fcm.v1.FcmError","errorCode":"INVALID_ARGUMENT"},{"@type":"type.googleapis.com/google.rpc.BadRequest","fieldViolations":[{"field":"message.data[0].key","description":"Invalid data payload key: gcm.test"}]}]}})";
constexpr const char* UNAVAILABLE_BODY = R"({"error":{"code":503,"message":"The service is currently unavailable.","status":"UNAVAILABLE"}})";
constexpr const char* UNAUTHENTICATED_BODY = R"({"error":{"code":401,"message":"Request had invalid authentication credentials.","status":"UNAUTHENTICATED"}})";

uuids::uuid AliceId()
{
    return uuids::uuid::from_string("3d10043a-7658-4eac-aed6-f72fd0067f4b").value();
}

uuids::uuid BobId()
{
    return uuids::uuid::from_string("7c2e9a4b-3d5f-4e6a-8b7c-9d0e1f2a3b02").value();
}

uuids::uuid NumberedUserId(uint8_t number)
{
    return uuids::uuid(std::array<uint8_t, 16>{ 0, 0, 0, 0, 0, 0, 0x40, 0, 0x80, 0, 0, 0, 0, 0, 0, number });
}

// A function, because GCC 13 crashes on a braced list inside a co_await expression
PushData PingData()
{
    return PushData{ { "type", "ping" } };
}

int64_t ToEpochSeconds(std::chrono::system_clock::time_point timePoint)
{
    return std::chrono::duration_cast<std::chrono::seconds>(timePoint.time_since_epoch()).count();
}

/**
 * @brief A push server on fakes. It starts without logging in to FCM.
 */
class PushFixture
{
protected:
    PushFixture()
        : m_Transport(std::make_shared<FakeFcmTransport>())
        , m_WebPush(std::make_shared<FakeWebPushTransport>())
        , m_Sessions(std::make_shared<FakeSessionValidator>())
        , m_Store(std::make_shared<FakePushDeviceStore>())
        , m_Logger(LogLevel::Fatal)
    {
        m_Options.ProjectId = PROJECT_ID;
        m_Options.ClientEmail = CLIENT_EMAIL;
        m_Options.FcmPrivateKeyPath = SharedSigningKey().Path();
        m_Server = CreateServer();
    }

    [[nodiscard]] std::unique_ptr<PushServer> CreateServer()
    {
        return std::make_unique<PushServer>(m_Options, m_Transport, m_WebPush, CreateTestVapidSigner(), m_Sessions, m_Store, m_Logger);
    }

    [[nodiscard]] SubscribeResult Subscribe(uuids::uuid userId, const std::string& deviceToken, const std::string& platform = "android")
    {
        return drogon::sync_wait(m_Server->Subscribe(userId, deviceToken, platform, "unknown", std::nullopt));
    }

    [[nodiscard]] UnsubscribeResult Unsubscribe(uuids::uuid userId, const std::string& deviceToken)
    {
        return drogon::sync_wait(m_Server->Unsubscribe(userId, deviceToken));
    }

    /**
     * @brief Sends a push whose devices can be read, and returns the summary.
     */
    [[nodiscard]] SendSummary Send(const uuids::uuid& userId, const std::string& excludeDeviceToken = std::string())
    {
        const std::expected<SendSummary, Error> summary = drogon::sync_wait(m_Server->SendToUser(userId, PingData(), excludeDeviceToken));
        REQUIRE(summary.has_value());
        return *summary;
    }

    /**
     * @brief Sends a push and returns the device tokens the transport was asked to reach, sorted.
     */
    [[nodiscard]] std::vector<std::string> SendAndCollect(const uuids::uuid& userId)
    {
        m_Transport->ClearRecords();
        static_cast<void>(Send(userId));
        return m_Transport->GetSentDeviceTokens();
    }

    [[nodiscard]] std::expected<void, Error> Login()
    {
        return drogon::sync_wait(m_Server->Login());
    }

    void SeedDevice(const uuids::uuid& userId, const std::string& deviceToken, std::chrono::system_clock::duration age)
    {
        m_Store->SeedDevice(userId, PushDevice{ .DeviceName = "unknown", .DeviceToken = deviceToken, .Platform = "android", .LastSeen = std::chrono::system_clock::now() - age });
    }

    /**
     * @brief Stores a browser whose identifier is the last part of its endpoint.
     */
    void SeedBrowser(const uuids::uuid& userId, const std::string& name, std::chrono::system_clock::duration age = std::chrono::seconds(0))
    {
        SeedSubscription(userId, name, TestSubscription("https://fcm.googleapis.com/fcm/send/" + name), age);
    }

    void SeedSubscription(const uuids::uuid& userId, const std::string& name, const WebPushSubscription& subscription, std::chrono::system_clock::duration age = std::chrono::seconds(0))
    {
        m_Store->SeedDevice(userId, PushDevice{ .DeviceName = "unknown", .DeviceToken = name, .Platform = "web", .LastSeen = std::chrono::system_clock::now() - age, .Subscription = subscription });
    }

    [[nodiscard]] bool IsStored(const uuids::uuid& userId, const std::string& deviceToken) const
    {
        return m_Store->FindDevice(userId, deviceToken).has_value();
    }

    Options::PushConfig m_Options;
    std::shared_ptr<FakeFcmTransport> m_Transport;
    std::shared_ptr<FakeWebPushTransport> m_WebPush;
    std::shared_ptr<FakeSessionValidator> m_Sessions;
    std::shared_ptr<FakePushDeviceStore> m_Store;
    Logger m_Logger;
    std::unique_ptr<PushServer> m_Server;
};

} // namespace

// Subscribe

TEST_CASE_METHOD(PushFixture, "Subscribe stores a new device under the session's user", "[push]")
{
    const std::chrono::system_clock::time_point before = std::chrono::system_clock::now();

    REQUIRE(Subscribe(ALICE_USER_ID, PHONE) == SubscribeResult::Subscribed);

    const std::optional<PushDevice> device = m_Store->FindDevice(AliceId(), PHONE);
    REQUIRE(device.has_value());
    CHECK(device->LastSeen >= before);
    CHECK(device->LastSeen <= std::chrono::system_clock::now());
    CHECK(SendAndCollect(AliceId()) == std::vector<std::string>{ PHONE });
    CHECK(SendAndCollect(BobId()).empty());
}

TEST_CASE_METHOD(PushFixture, "Subscribe for a known device refreshes its last-seen time without duplicating it", "[push]")
{
    SeedDevice(AliceId(), PHONE, std::chrono::days(3));

    REQUIRE(Subscribe(ALICE_USER_ID, PHONE) == SubscribeResult::Subscribed);

    const std::optional<PushDevice> device = m_Store->FindDevice(AliceId(), PHONE);
    REQUIRE(device.has_value());
    CHECK(device->LastSeen > std::chrono::system_clock::now() - std::chrono::days(1));
    CHECK(SendAndCollect(AliceId()) == std::vector<std::string>{ PHONE });
}

TEST_CASE_METHOD(PushFixture, "Subscribe for a known device stores its new platform", "[push]")
{
    REQUIRE(Subscribe(ALICE_USER_ID, PHONE, "ios") == SubscribeResult::Subscribed);
    REQUIRE(SendAndCollect(AliceId()).empty());

    REQUIRE(Subscribe(ALICE_USER_ID, PHONE, "android") == SubscribeResult::Subscribed);

    CHECK(SendAndCollect(AliceId()) == std::vector<std::string>{ PHONE });
}

TEST_CASE_METHOD(PushFixture, "Subscribe stores a browser's subscription, replaces it and clears it", "[push]")
{
    const WebPushSubscription first{ .Endpoint = "https://fcm.googleapis.com/fcm/send/first", .P256dh = "p256dh", .Auth = "auth" };
    const WebPushSubscription second{ .Endpoint = "https://fcm.googleapis.com/fcm/send/second", .P256dh = "p256dh", .Auth = "auth" };

    for (const std::optional<WebPushSubscription>& subscription : { std::optional(first), std::optional(second), std::optional<WebPushSubscription>() })
    {
        CAPTURE(subscription.has_value());
        REQUIRE(drogon::sync_wait(m_Server->Subscribe(ALICE_USER_ID, PHONE, "chrome", "unknown", subscription)) == SubscribeResult::Subscribed);

        const std::optional<PushDevice> device = m_Store->FindDevice(ALICE_USER_ID, PHONE);
        REQUIRE(device.has_value());
        CHECK(device->Subscription == subscription);
    }
}

TEST_CASE_METHOD(PushFixture, "Subscribe reports a failed write", "[push]")
{
    m_Store->SetUpsertFails(true);

    CHECK(Subscribe(ALICE_USER_ID, PHONE) == SubscribeResult::Unavailable);
}

TEST_CASE_METHOD(PushFixture, "One device can be registered for several users", "[push]")
{
    REQUIRE(Subscribe(ALICE_USER_ID, PHONE) == SubscribeResult::Subscribed);
    REQUIRE(Subscribe(BobId(), PHONE) == SubscribeResult::Subscribed);

    CHECK(SendAndCollect(AliceId()) == std::vector<std::string>{ PHONE });
    CHECK(SendAndCollect(BobId()) == std::vector<std::string>{ PHONE });
}

// Unsubscribe

TEST_CASE_METHOD(PushFixture, "Unsubscribe does not touch another user's registration of the device", "[push]")
{
    REQUIRE(Subscribe(BobId(), PHONE) == SubscribeResult::Subscribed);

    CHECK(Unsubscribe(ALICE_USER_ID, PHONE) == UnsubscribeResult::NotFound);
    CHECK(IsStored(BobId(), PHONE));
}

TEST_CASE_METHOD(PushFixture, "Unsubscribe removes only the named device", "[push]")
{
    REQUIRE(Subscribe(ALICE_USER_ID, PHONE) == SubscribeResult::Subscribed);
    REQUIRE(Subscribe(ALICE_USER_ID, TABLET) == SubscribeResult::Subscribed);

    CHECK(Unsubscribe(ALICE_USER_ID, PHONE) == UnsubscribeResult::Unsubscribed);

    CHECK_FALSE(IsStored(AliceId(), PHONE));
    CHECK(SendAndCollect(AliceId()) == std::vector<std::string>{ TABLET });
}

TEST_CASE_METHOD(PushFixture, "Unsubscribe reports a failed delete", "[push]")
{
    REQUIRE(Subscribe(ALICE_USER_ID, PHONE) == SubscribeResult::Subscribed);
    m_Store->SetRemoveFails(true);

    CHECK(Unsubscribe(ALICE_USER_ID, PHONE) == UnsubscribeResult::Unavailable);
}

TEST_CASE_METHOD(PushFixture, "Devices registered through one instance are reached by another on the same store", "[push]")
{
    const std::unique_ptr<PushServer> otherInstance = CreateServer();
    REQUIRE(drogon::sync_wait(otherInstance->Subscribe(ALICE_USER_ID, PHONE, "android", "unknown", std::nullopt)) == SubscribeResult::Subscribed);

    CHECK(SendAndCollect(AliceId()) == std::vector<std::string>{ PHONE });

    REQUIRE(Unsubscribe(ALICE_USER_ID, PHONE) == UnsubscribeResult::Unsubscribed);
    const std::expected<SendSummary, Error> summary = drogon::sync_wait(otherInstance->SendToUser(AliceId(), PingData(), ""));
    REQUIRE(summary.has_value());
    CHECK(summary->Sent == 0);
}

// SendToUser

TEST_CASE_METHOD(PushFixture, "SendToUser sends nothing for a user without devices", "[push]")
{
    const SendSummary summary = Send(AliceId());

    CHECK(summary.Sent + summary.Failed + summary.Removed + summary.Skipped == 0);
    CHECK(m_Transport->GetSends().empty());
}

TEST_CASE_METHOD(PushFixture, "SendToUser returns an error when the store cannot be read", "[push]")
{
    SeedDevice(AliceId(), PHONE, std::chrono::hours(1));
    m_Store->SetFindFails(true);

    CHECK_FALSE(drogon::sync_wait(m_Server->SendToUser(AliceId(), PingData(), "")).has_value());
    CHECK(m_Transport->GetSends().empty());
}

TEST_CASE_METHOD(PushFixture, "SendToUser sends only to android devices and counts the others as skipped", "[push]")
{
    REQUIRE(Subscribe(ALICE_USER_ID, PHONE) == SubscribeResult::Subscribed);
    REQUIRE(Subscribe(ALICE_USER_ID, IPHONE, "ios") == SubscribeResult::Subscribed);
    REQUIRE(Subscribe(ALICE_USER_ID, TABLET) == SubscribeResult::Subscribed);

    const SendSummary summary = Send(AliceId());

    CHECK(summary.Sent == 2);
    CHECK(summary.Skipped == 1);
    CHECK(m_Transport->GetSentDeviceTokens() == std::vector<std::string>{ PHONE, TABLET });
    CHECK(IsStored(AliceId(), IPHONE));
}

TEST_CASE_METHOD(PushFixture, "SendToUser leaves out the excluded device and keeps it registered", "[push]")
{
    SeedDevice(AliceId(), PHONE, std::chrono::hours(1));
    SeedDevice(AliceId(), TABLET, std::chrono::hours(1));

    const SendSummary summary = Send(AliceId(), PHONE);

    CHECK(summary.Sent == 1);
    CHECK(summary.Skipped == 0);
    CHECK(m_Transport->GetSentDeviceTokens() == std::vector<std::string>{ TABLET });
    CHECK(IsStored(AliceId(), PHONE));
}

TEST_CASE_METHOD(PushFixture, "SendToUser builds the FCM v1 request with the current access token", "[push]")
{
    SeedDevice(AliceId(), PHONE, std::chrono::hours(1));
    REQUIRE(Login().has_value());

    const PushData data{ { "type", "new_mail" }, { "mailbox", "inbox \"1\" \xC3\xA9" } };
    REQUIRE(drogon::sync_wait(m_Server->SendToUser(AliceId(), data, "")).has_value());

    const std::vector<RecordedFcmSend> sends = m_Transport->GetSends();
    REQUIRE(sends.size() == 1);
    CHECK(sends[0].AccessToken == "fake-token-1");
    CHECK(sends[0].ProjectId == PROJECT_ID);

    const nlohmann::json message = nlohmann::json::parse(sends[0].PayloadJson).at("message");
    CHECK(message.at("token") == PHONE);
    CHECK(message.at("android").at("priority") == "high");
    CHECK(message.at("data").get<PushData>() == data);
    CHECK_FALSE(message.contains("notification"));
}

TEST_CASE_METHOD(PushFixture, "SendToUser removes devices that reached the configured age", "[push]")
{
    m_Options.DeviceExpiryDays = 7;
    m_Server = CreateServer();
    SeedDevice(AliceId(), PHONE, std::chrono::days(8));
    SeedDevice(AliceId(), TABLET, std::chrono::days(6));

    const SendSummary summary = Send(AliceId());

    CHECK(summary.Sent == 1);
    CHECK(summary.Removed == 1);
    CHECK(m_Transport->GetSentDeviceTokens() == std::vector<std::string>{ TABLET });
    CHECK_FALSE(IsStored(AliceId(), PHONE));
    CHECK(IsStored(AliceId(), TABLET));
}

TEST_CASE_METHOD(PushFixture, "SendToUser keeps devices for 30 days by default", "[push]")
{
    SeedDevice(AliceId(), PHONE, std::chrono::days(29));
    SeedDevice(AliceId(), TABLET, std::chrono::days(31));

    CHECK(SendAndCollect(AliceId()) == std::vector<std::string>{ PHONE });
}

TEST_CASE_METHOD(PushFixture, "SendToUser removes a device whose token FCM no longer accepts", "[push]")
{
    SeedDevice(AliceId(), PHONE, std::chrono::hours(1));
    SeedDevice(AliceId(), TABLET, std::chrono::hours(1));

    SECTION("unregistered")
    {
        m_Transport->QueueSendResponse(PHONE, HttpResult{ .Status = 404, .Body = UNREGISTERED_BODY });
    }
    SECTION("malformed")
    {
        m_Transport->QueueSendResponse(PHONE, HttpResult{ .Status = 400, .Body = INVALID_TOKEN_BODY });
    }

    const SendSummary summary = Send(AliceId());

    CHECK(summary.Sent == 1);
    CHECK(summary.Removed == 1);
    CHECK_FALSE(IsStored(AliceId(), PHONE));
    CHECK(IsStored(AliceId(), TABLET));
}

TEST_CASE_METHOD(PushFixture, "SendToUser keeps a device after an error that is not about its token", "[push]")
{
    SeedDevice(AliceId(), PHONE, std::chrono::hours(1));

    SECTION("a payload FCM refuses, which comes from the caller")
    {
        m_Transport->QueueSendResponse(PHONE, HttpResult{ .Status = 400, .Body = INVALID_DATA_BODY });
    }
    SECTION("a transient error")
    {
        m_Transport->QueueSendResponse(PHONE, HttpResult{ .Status = 503, .Body = UNAVAILABLE_BODY });
    }
    SECTION("a network failure")
    {
        m_Transport->QueueSendResponse(PHONE, HttpResult{ .Status = 0, .Body = "BadServerAddress" });
    }
    SECTION("an error that is not JSON")
    {
        m_Transport->QueueSendResponse(PHONE, HttpResult{ .Status = 502, .Body = "<html>UNREGISTERED</html>" });
    }
    SECTION("a JSON error of another shape")
    {
        m_Transport->QueueSendResponse(PHONE, HttpResult{ .Status = 400, .Body = R"({"error":{"details":[1,{"errorCode":5},{"fieldViolations":[null,{"field":7}]}]}})" });
    }

    const SendSummary summary = Send(AliceId());

    CHECK(summary.Failed == 1);
    CHECK(summary.Removed == 0);
    CHECK(IsStored(AliceId(), PHONE));
    CHECK(Send(AliceId()).Sent == 1);
}

// Logging in again after a 401

TEST_CASE_METHOD(PushFixture, "A send without a login logs in when FCM answers 401", "[push]")
{
    SeedDevice(AliceId(), PHONE, std::chrono::hours(1));
    m_Transport->RejectAccessToken("");

    CHECK(Send(AliceId()).Sent == 1);
    CHECK(m_Transport->GetAssertions().size() == 1);
}

TEST_CASE_METHOD(PushFixture, "A send logs in again and retries once when FCM answers 401", "[push]")
{
    SeedDevice(AliceId(), PHONE, std::chrono::hours(1));
    REQUIRE(Login().has_value());
    m_Transport->RejectAccessToken("fake-token-1");

    CHECK(Send(AliceId()).Sent == 1);

    const std::vector<RecordedFcmSend> sends = m_Transport->GetSends();
    REQUIRE(sends.size() == 2);
    CHECK(sends[0].AccessToken == "fake-token-1");
    CHECK(sends[1].AccessToken == "fake-token-2");
    CHECK(m_Transport->GetAssertions().size() == 2);
}

TEST_CASE_METHOD(PushFixture, "A send gives up after one retry when FCM keeps answering 401", "[push]")
{
    SeedDevice(AliceId(), PHONE, std::chrono::hours(1));
    REQUIRE(Login().has_value());
    m_Transport->QueueSendResponse(PHONE, HttpResult{ .Status = 401, .Body = UNAUTHENTICATED_BODY });
    m_Transport->QueueSendResponse(PHONE, HttpResult{ .Status = 401, .Body = UNAUTHENTICATED_BODY });

    CHECK(Send(AliceId()).Failed == 1);

    CHECK(m_Transport->GetSends().size() == 2);
    CHECK(m_Transport->GetAssertions().size() == 2);
    CHECK(IsStored(AliceId(), PHONE));
}

TEST_CASE_METHOD(PushFixture, "A send fails without retrying when the new login fails, and a later send logs in", "[push]")
{
    SeedDevice(AliceId(), PHONE, std::chrono::hours(1));
    REQUIRE(Login().has_value());
    m_Transport->RejectAccessToken("fake-token-1");
    m_Transport->QueueTokenResponse(HttpResult{ .Status = 400, .Body = R"({"error":"invalid_grant"})" });

    CHECK(Send(AliceId()).Failed == 1);
    CHECK(m_Transport->GetSends().size() == 1);
    CHECK(m_Transport->GetAssertions().size() == 2);

    CHECK(Send(AliceId()).Sent == 1);
}

// Login

TEST_CASE_METHOD(PushFixture, "Creating the server does not contact the token endpoint", "[push]")
{
    CHECK(m_Transport->GetAssertions().empty());
}

TEST_CASE_METHOD(PushFixture, "Login sends an RS256 service account JWT that the key's public half verifies", "[push]")
{
    const int64_t before = ToEpochSeconds(std::chrono::system_clock::now());
    REQUIRE(Login().has_value());
    const int64_t after = ToEpochSeconds(std::chrono::system_clock::now());

    const std::vector<std::string> assertions = m_Transport->GetAssertions();
    REQUIRE(assertions.size() == 1);
    const std::string& jwt = assertions[0];
    const size_t firstDot = jwt.find('.');
    const size_t lastDot = jwt.rfind('.');
    REQUIRE(firstDot != std::string::npos);
    REQUIRE(firstDot < lastDot);

    const nlohmann::json header = nlohmann::json::parse(DecodeBase64Url(std::string_view(jwt).substr(0, firstDot)).value());
    CHECK(header.at("alg") == "RS256");
    CHECK(header.at("typ") == "JWT");

    const nlohmann::json claims = nlohmann::json::parse(DecodeBase64Url(std::string_view(jwt).substr(firstDot + 1, lastDot - firstDot - 1)).value());
    CHECK(claims.at("iss") == CLIENT_EMAIL);
    CHECK(claims.at("scope") == "https://www.googleapis.com/auth/firebase.messaging");
    CHECK(claims.at("aud") == "https://oauth2.googleapis.com/token");
    const int64_t issuedAt = claims.at("iat").get<int64_t>();
    CHECK(issuedAt >= before);
    CHECK(issuedAt <= after);
    CHECK(claims.at("exp").get<int64_t>() == issuedAt + 3600);

    const std::vector<uint8_t> signature = DecodeBase64Url(std::string_view(jwt).substr(lastDot + 1)).value();
    const std::string signedText = jwt.substr(0, lastDot);
    CHECK(signature.size() == 256);
    CHECK(SharedSigningKey().Verify(signedText, signature));
    CHECK_FALSE(SharedSigningKey().Verify(signedText + "x", signature));
}

TEST_CASE_METHOD(PushFixture, "Login fails when the token endpoint gives no usable token", "[push]")
{
    m_Transport->QueueTokenResponse(HttpResult{ .Status = 400, .Body = R"({"error":"invalid_grant"})" });
    m_Transport->QueueTokenResponse(HttpResult{ .Status = 0, .Body = "BadServerAddress" });
    m_Transport->QueueTokenResponse(HttpResult{ .Status = 200, .Body = R"({"token_type":"Bearer"})" });
    m_Transport->QueueTokenResponse(HttpResult{ .Status = 200, .Body = "not json" });

    for (int attempt = 0; attempt < 4; ++attempt)
    {
        CAPTURE(attempt);
        CHECK_FALSE(Login().has_value());
    }
}

TEST_CASE_METHOD(PushFixture, "Login fails without a request when the private key file is missing", "[push]")
{
    m_Options.FcmPrivateKeyPath = SharedSigningKey().Path().parent_path() / "quikpush-no-such-key.pem";
    m_Server = CreateServer();

    CHECK_FALSE(Login().has_value());
    CHECK(m_Transport->GetAssertions().empty());
}

// Concurrency

TEST_CASE_METHOD(PushFixture, "Sends that wait for the same login share its outcome", "[push][threading]")
{
    constexpr uint8_t senderCount = 16;
    for (uint8_t sender = 0; sender < senderCount; ++sender)
    {
        SeedDevice(NumberedUserId(sender), PHONE, std::chrono::hours(1));
    }
    REQUIRE(Login().has_value());
    m_Transport->RejectAccessToken("fake-token-1");
    m_Transport->TokenGate().Close();

    // On an event loop, as in the running server: every send but the first has to wait for the login lock
    trantor::EventLoopThread loopThread;
    loopThread.run();
    SendSummary total; // changed only on the loop's thread
    std::latch finished(senderCount);
    loopThread.getLoop()->queueInLoop([this, &total, &finished]() {
        for (uint8_t sender = 0; sender < senderCount; ++sender)
        {
            drogon::async_run([this, sender, &total, &finished]() -> drogon::Task<void> {
                const std::expected<SendSummary, Error> summary = co_await m_Server->SendToUser(NumberedUserId(sender), PingData(), "");
                total.Sent += summary->Sent;
                total.Failed += summary->Failed;
                finished.count_down();
            });
        }
    });
    while (m_Transport->TokenGate().WaitingCount() == 0)
    {
        std::this_thread::yield();
    }

    uint32_t expectedSent = senderCount;
    SECTION("a new token")
    {
    }
    SECTION("a failure")
    {
        m_Transport->QueueTokenResponse(HttpResult{ .Status = 0, .Body = "Timeout" });
        expectedSent = 0;
    }
    loopThread.getLoop()->queueInLoop([this]() { m_Transport->TokenGate().Open(); });
    finished.wait();

    CHECK(total.Sent == expectedSent);
    CHECK(total.Failed == senderCount - expectedSent);
    CHECK(m_Transport->GetAssertions().size() == 2);
}

TEST_CASE_METHOD(PushFixture, "Sends that hit 401 on many threads share one login and all succeed", "[push][threading]")
{
    constexpr uint8_t senderCount = 16;
    for (uint8_t sender = 0; sender < senderCount; ++sender)
    {
        SeedDevice(NumberedUserId(sender), PHONE, std::chrono::hours(1));
    }
    REQUIRE(Login().has_value());
    m_Transport->RejectAccessToken("fake-token-1");

    std::latch start(senderCount);
    {
        std::vector<std::jthread> threads;
        threads.reserve(senderCount);
        for (uint8_t sender = 0; sender < senderCount; ++sender)
        {
            threads.emplace_back([this, sender, &start]() {
                start.arrive_and_wait();
                [[maybe_unused]] const std::expected<SendSummary, Error> summary = drogon::sync_wait(m_Server->SendToUser(NumberedUserId(sender), PingData(), ""));
            });
        }
    }

    CHECK(m_Transport->GetAssertions().size() == 2);
    const std::vector<RecordedFcmSend> sends = m_Transport->GetSends();
    CHECK(std::ranges::count(sends, std::string("fake-token-2"), &RecordedFcmSend::AccessToken) == senderCount);
}

TEST_CASE_METHOD(PushFixture, "Subscribe and send can run in parallel", "[push][threading]")
{
    constexpr int threadCount = 4;
    constexpr int devicesPerThread = 50;
    {
        std::vector<std::jthread> threads;
        threads.reserve(threadCount + 1);
        for (int thread = 0; thread < threadCount; ++thread)
        {
            threads.emplace_back([this, thread]() {
                for (int i = 0; i < devicesPerThread; ++i)
                {
                    static_cast<void>(drogon::sync_wait(m_Server->Subscribe(ALICE_USER_ID, "device-" + std::to_string(thread) + "-" + std::to_string(i), "android", "unknown", std::nullopt)));
                }
            });
        }
        threads.emplace_back([this]() {
            for (int i = 0; i < devicesPerThread; ++i)
            {
                [[maybe_unused]] const std::expected<SendSummary, Error> summary = drogon::sync_wait(m_Server->SendToUser(AliceId(), PingData(), ""));
            }
        });
    }

    CHECK(Send(AliceId()).Sent == threadCount * devicesPerThread);
}

// Web Push

TEST_CASE_METHOD(PushFixture, "SendToUser reaches Android devices through FCM and browsers with Web Push", "[push][webpush]")
{
    REQUIRE(Subscribe(ALICE_USER_ID, PHONE) == SubscribeResult::Subscribed);
    REQUIRE(Subscribe(ALICE_USER_ID, IPHONE, "ios") == SubscribeResult::Subscribed);
    REQUIRE(Subscribe(ALICE_USER_ID, "browser-without-subscription", "web") == SubscribeResult::Subscribed);
    const WebPushSubscription subscription = TestSubscription("https://updates.push.services.mozilla.com/wpush/v2/one?x=%2F");
    REQUIRE(drogon::sync_wait(m_Server->Subscribe(ALICE_USER_ID, "browser", "web", "Firefox", subscription)) == SubscribeResult::Subscribed);

    const SendSummary summary = Send(AliceId());

    CHECK(summary.Sent == 2);
    CHECK(summary.Skipped == 2);
    CHECK(summary.Failed == 0);
    CHECK(summary.Removed == 0);
    CHECK(m_Transport->GetSentDeviceTokens() == std::vector<std::string>{ PHONE });
    const std::vector<RecordedWebPushSend> sends = m_WebPush->GetSends();
    REQUIRE(sends.size() == 1);
    CHECK(sends[0].Endpoint.Origin == "https://updates.push.services.mozilla.com");
    CHECK(sends[0].Endpoint.Path == "/wpush/v2/one?x=%2F");
    CHECK(sends[0].Authorization.starts_with("vapid t="));
    CHECK(sends[0].Authorization.ends_with(std::string(", k=") + TEST_VAPID_PUBLIC_KEY));
    CHECK(DecryptWebPushBody(sends[0].Body) == R"({"type":"ping"})");
}

TEST_CASE_METHOD(PushFixture, "SendToUser encrypts the message anew for every browser", "[push][webpush]")
{
    SeedBrowser(AliceId(), "one");
    SeedBrowser(AliceId(), "two");

    CHECK(Send(AliceId()).Sent == 2);

    const std::vector<RecordedWebPushSend> sends = m_WebPush->GetSends();
    REQUIRE(sends.size() == 2);
    CHECK(sends[0].Body != sends[1].Body);
    CHECK(DecryptWebPushBody(sends[0].Body) == R"({"type":"ping"})");
    CHECK(DecryptWebPushBody(sends[1].Body) == R"({"type":"ping"})");
}

TEST_CASE_METHOD(PushFixture, "SendToUser counts a browser as sent when its push service answers 2xx", "[push][webpush]")
{
    for (const int32_t status : { 200, 201, 202, 204 })
    {
        CAPTURE(status);
        SeedBrowser(AliceId(), "one");
        m_WebPush->QueueSendResponse("/fcm/send/one", HttpResult{ .Status = status, .Body = std::string() });

        const SendSummary summary = Send(AliceId());

        CHECK(summary.Sent == 1);
        CHECK(summary.Failed == 0);
        CHECK(IsStored(AliceId(), "one"));
    }
}

TEST_CASE_METHOD(PushFixture, "SendToUser removes a browser whose subscription the push service no longer knows", "[push][webpush]")
{
    for (const int32_t status : { 404, 410 })
    {
        CAPTURE(status);
        SeedBrowser(AliceId(), "one");
        m_WebPush->QueueSendResponse("/fcm/send/one", HttpResult{ .Status = status, .Body = std::string() });

        const SendSummary summary = Send(AliceId());

        CHECK(summary.Removed == 1);
        CHECK(summary.Sent == 0);
        CHECK(summary.Failed == 0);
        CHECK_FALSE(IsStored(AliceId(), "one"));
    }
}

TEST_CASE_METHOD(PushFixture, "SendToUser keeps a browser after any other answer of its push service", "[push][webpush]")
{
    // 0 is a request that got no response
    for (const int32_t status : { 0, 301, 400, 401, 403, 413, 429, 500, 502, 503 })
    {
        CAPTURE(status);
        SeedBrowser(AliceId(), "one");
        m_WebPush->QueueSendResponse("/fcm/send/one", HttpResult{ .Status = status, .Body = std::string() });

        const SendSummary summary = Send(AliceId());

        CHECK(summary.Failed == 1);
        CHECK(summary.Sent == 0);
        CHECK(summary.Removed == 0);
        CHECK(IsStored(AliceId(), "one"));
    }
}

TEST_CASE_METHOD(PushFixture, "SendToUser removes expired browsers and leaves out an excluded one", "[push][webpush]")
{
    SeedBrowser(AliceId(), "old", std::chrono::days(400));
    SeedBrowser(AliceId(), "excluded");
    SeedBrowser(AliceId(), "other");

    const SendSummary summary = Send(AliceId(), "excluded");

    CHECK(summary.Sent == 1);
    CHECK(summary.Removed == 1);
    CHECK(summary.Skipped == 0);
    CHECK(m_WebPush->GetSentPaths() == std::vector<std::string>{ "/fcm/send/other" });
    CHECK_FALSE(IsStored(AliceId(), "old"));
    CHECK(IsStored(AliceId(), "excluded"));
}

TEST_CASE_METHOD(PushFixture, "SendToUser sends nothing to a stored endpoint that is not on a known push service", "[push][webpush]")
{
    for (const char* const endpoint : { "https://attacker.example.com/a", "http://fcm.googleapis.com/a", "http://127.0.0.1:8000/a", "" })
    {
        CAPTURE(endpoint);
        SeedSubscription(AliceId(), "one", TestSubscription(endpoint));

        const SendSummary summary = Send(AliceId());

        CHECK(summary.Failed == 1);
        CHECK(m_WebPush->GetSends().empty());
        CHECK(IsStored(AliceId(), "one"));
    }
}

TEST_CASE_METHOD(PushFixture, "SendToUser keeps a browser whose keys cannot be used and sends it nothing", "[push][webpush]")
{
    WebPushSubscription subscription = TestSubscription("https://fcm.googleapis.com/fcm/send/one");
    subscription.P256dh = "not a key";
    SeedSubscription(AliceId(), "one", subscription);
    SeedBrowser(AliceId(), "two");

    const SendSummary summary = Send(AliceId());

    CHECK(summary.Failed == 1);
    CHECK(summary.Sent == 1);
    CHECK(m_WebPush->GetSentPaths() == std::vector<std::string>{ "/fcm/send/two" });
    CHECK(IsStored(AliceId(), "one"));
}

TEST_CASE_METHOD(PushFixture, "Web Push works when the FCM login fails", "[push][webpush]")
{
    REQUIRE(Subscribe(ALICE_USER_ID, PHONE) == SubscribeResult::Subscribed);
    SeedBrowser(AliceId(), "one");
    // Not logged in yet: FCM refuses the send without a token, and the login that follows fails
    m_Transport->RejectAccessToken(std::string());
    m_Transport->QueueTokenResponse(HttpResult{ .Status = 500, .Body = "{}" });

    const SendSummary summary = Send(AliceId());

    CHECK(summary.Sent == 1);
    CHECK(summary.Failed == 1);
    CHECK(m_Transport->GetAssertions().size() == 1);
    CHECK(m_WebPush->GetSentPaths() == std::vector<std::string>{ "/fcm/send/one" });
    CHECK(IsStored(AliceId(), PHONE));
}

TEST_CASE_METHOD(PushFixture, "FCM works when the push service of a browser is down", "[push][webpush]")
{
    REQUIRE(Subscribe(ALICE_USER_ID, PHONE) == SubscribeResult::Subscribed);
    SeedBrowser(AliceId(), "one");
    m_WebPush->QueueSendResponse("/fcm/send/one", HttpResult{ .Status = 0, .Body = std::string() });

    const SendSummary summary = Send(AliceId());

    CHECK(summary.Sent == 1);
    CHECK(summary.Failed == 1);
    CHECK(m_Transport->GetSentDeviceTokens() == std::vector<std::string>{ PHONE });
    CHECK(IsStored(AliceId(), "one"));
}

} // namespace QuikPush::Tests

// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#include <pushserver/http/httpapi.hpp>
#include <pushserver/utils/logger.hpp>

#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>
#include <tests/support/fakefcmtransport.hpp>
#include <tests/support/fakekratos.hpp>
#include <tests/support/fakepushdevicestore.hpp>
#include <tests/support/fakesessionvalidator.hpp>
#include <tests/support/signingkey.hpp>

#include <chrono>
#include <cstddef>
#include <memory>
#include <string>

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
        , m_Api(CreatePushServer(), API_KEY, MAX_PENDING_SENDS, m_Store, m_Logger, m_Options)
    {
        m_Kratos.AddSession(ALICE_TOKEN, ALICE);
        m_Kratos.AddSession(BOB_TOKEN, BOB);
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

    [[nodiscard]] drogon::HttpResponsePtr Send(const std::string& body, const std::string& bearerToken = ALICE_TOKEN, const std::string& userId = ALICE)
    {
        return drogon::sync_wait(m_Api.Send(CreateRequest(body, bearerToken), userId));
    }

    void SeedPhone()
    {
        m_Store->SeedDevice(m_AliceId, PushDevice{ .DeviceToken = PHONE, .Platform = "android", .LastSeen = std::chrono::system_clock::now() });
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
        return std::make_shared<PushServer>(options, m_Transport, std::make_shared<FakeSessionValidator>(), m_Store, m_Logger);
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

TEST_CASE_METHOD(HttpApiFixture, "POST messages needs the user's own session token", "[http]")
{
    SeedPhone();

    CHECK(Send(SEND_AND_WAIT_BODY, "")->getStatusCode() == drogon::k401Unauthorized);
    CHECK(Send(SEND_AND_WAIT_BODY, "wrong")->getStatusCode() == drogon::k401Unauthorized);
    CHECK(Send(SEND_AND_WAIT_BODY, BOB_TOKEN)->getStatusCode() == drogon::k401Unauthorized);
    CHECK(m_Transport->GetSends().empty());
}

TEST_CASE_METHOD(HttpApiFixture, "POST messages rejects another user id or an invalid body", "[http]")
{
    CHECK(Send(SEND_BODY, ALICE_TOKEN, "not-a-uuid")->getStatusCode() == drogon::k401Unauthorized);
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

} // namespace QuikPush::Tests

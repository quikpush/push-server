// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#include <pushserver/auth/permissions.hpp>
#include <pushserver/auth/usertoken.hpp>
#include <pushserver/data/ipushdevicestore.hpp>
#include <pushserver/data/itokenstore.hpp>
#include <pushserver/data/iusagestore.hpp>
#include <pushserver/data/token.hpp>
#include <pushserver/http/httpapi.hpp>
#include <pushserver/limits/planlimits.hpp>
#include <pushserver/push/pushserver.hpp>
#include <pushserver/utils/logger.hpp>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <drogon/HttpRequest.h>
#include <drogon/HttpResponse.h>
#include <drogon/HttpTypes.h>
#include <drogon/utils/coroutine.h>
#include <nlohmann/json.hpp>
#include <nlohmann/json_fwd.hpp>
#include <stduuid/uuid.h>
#include <tests/support/fakefcmtransport.hpp>
#include <tests/support/fakekratos.hpp>
#include <tests/support/fakepushdevicestore.hpp>
#include <tests/support/fakesessionvalidator.hpp>
#include <tests/support/faketokenstore.hpp>
#include <tests/support/fakeusagestore.hpp>
#include <tests/support/fakewebpushtransport.hpp>
#include <tests/support/signingkey.hpp>
#include <tests/support/webpushkeys.hpp>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <iostream>
#include <memory>
#include <sstream>
#include <streambuf>
#include <string>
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
constexpr const char* CAROL = "5b1f0c7e-2a4d-4c8e-9f3a-6d7e8f901a23";
constexpr const char* UNREACHABLE_URL = "http://127.0.0.1:1";
constexpr const char* LOGIN_BODY = R"({"username":"carol","password":"carol-password"})";
constexpr const char* REGISTER_BODY = R"({"username":"dave","password":"dave-password","email":"dave@example.com"})";

constexpr size_t MAX_PENDING_SENDS = 2;
constexpr size_t TOKEN_TOO_LONG = 8193;

/**
 * @brief Collects what is written to std::cerr, where the Logger puts errors, for as long as it lives.
 */
class CapturedErrors final
{
public:
    CapturedErrors()
        : m_Previous(std::cerr.rdbuf(m_Output.rdbuf()))
    {
    }

    ~CapturedErrors()
    {
        std::cerr.rdbuf(m_Previous);
    }

    CapturedErrors(const CapturedErrors&) = delete;
    CapturedErrors& operator=(const CapturedErrors&) = delete;
    CapturedErrors(CapturedErrors&&) = delete;
    CapturedErrors& operator=(CapturedErrors&&) = delete;

    [[nodiscard]] std::string Text() const
    {
        return m_Output.str();
    }

private:
    std::ostringstream m_Output;
    std::streambuf* m_Previous;
};

/**
 * @brief The auth handlers of HttpApi on fakes; requests are passed in without a network.
 */
class HttpAuthFixture
{
protected:
    HttpAuthFixture()
        : m_AliceId(uuids::uuid::from_string(ALICE).value())
        , m_BobId(uuids::uuid::from_string(BOB).value())
        , m_Transport(std::make_shared<FakeFcmTransport>())
        , m_Store(std::make_shared<FakePushDeviceStore>())
        , m_TokenStore(std::make_shared<FakeTokenStore>())
        , m_UsageStore(std::make_shared<FakeUsageStore>())
        , m_Logger(LogLevel::Fatal)
        , m_Options(CreateOptions(m_Kratos.Url()))
        , m_Api(CreatePushServer(), API_KEY, MAX_PENDING_SENDS, m_Store, m_TokenStore, m_UsageStore, m_Logger, m_Options)
    {
        m_Kratos.AddSession(ALICE_TOKEN, ALICE);
        m_Kratos.AddSession(BOB_TOKEN, BOB);
        m_Kratos.AddIdentity(CAROL, "carol", "carol-password");

        m_Options.Server.RegistrationAllowed = true;
    }

    [[nodiscard]] static drogon::HttpRequestPtr CreateRequest(const std::string& body, const std::string& authorization = std::string())
    {
        drogon::HttpRequestPtr request = drogon::HttpRequest::newHttpRequest();
        request->setBody(body);
        if (!authorization.empty())
        {
            request->addHeader("Authorization", authorization);
        }
        return request;
    }

    [[nodiscard]] static drogon::HttpRequestPtr CreateBearerRequest(const std::string& token, const std::string& body = std::string())
    {
        return CreateRequest(body, "Bearer " + token);
    }

    [[nodiscard]] static nlohmann::json ParseBody(const drogon::HttpResponsePtr& response)
    {
        return nlohmann::json::parse(std::string(response->getBody()));
    }

    [[nodiscard]] static bool HasErrorMessage(const drogon::HttpResponsePtr& response)
    {
        const nlohmann::json body = nlohmann::json::parse(std::string(response->getBody()), nullptr, false);
        if (!body.is_object())
        {
            return false;
        }

        const auto it = body.find("error");
        return it != body.end() && it->is_string() && !it->get_ref<const std::string&>().empty();
    }

    [[nodiscard]] static bool IsBearerChallenge(const drogon::HttpResponsePtr& response)
    {
        return response->statusCode() == drogon::k401Unauthorized && response->getHeader("www-authenticate") == "Bearer";
    }

    [[nodiscard]] drogon::HttpResponsePtr Login(const std::string& body)
    {
        return drogon::sync_wait(m_Api.Login(CreateRequest(body)));
    }

    [[nodiscard]] drogon::HttpResponsePtr Logout(drogon::HttpRequestPtr request)
    {
        return drogon::sync_wait(m_Api.Logout(std::move(request)));
    }

    [[nodiscard]] drogon::HttpResponsePtr RegisterUser(const std::string& body)
    {
        return drogon::sync_wait(m_Api.RegisterUser(CreateRequest(body)));
    }

    [[nodiscard]] drogon::HttpResponsePtr Validate(drogon::HttpRequestPtr request)
    {
        return drogon::sync_wait(m_Api.Validate(std::move(request)));
    }

    [[nodiscard]] drogon::HttpResponsePtr DeleteAccount(drogon::HttpRequestPtr request)
    {
        return drogon::sync_wait(m_Api.DeleteAccount(std::move(request)));
    }

    [[nodiscard]] drogon::HttpResponsePtr DeleteAccountAsAlice()
    {
        return DeleteAccount(CreateBearerRequest(ALICE_TOKEN));
    }

    /**
     * @brief An API whose Kratos URLs point at a closed port.
     */
    [[nodiscard]] std::unique_ptr<HttpApi> CreateUnreachableApi()
    {
        m_UnreachableOptions = CreateOptions(UNREACHABLE_URL);
        m_UnreachableOptions.Server.RegistrationAllowed = true;
        return std::make_unique<HttpApi>(CreatePushServer(), API_KEY, MAX_PENDING_SENDS, m_Store, std::make_shared<FakeTokenStore>(), std::make_shared<FakeUsageStore>(), m_Logger, m_UnreachableOptions);
    }

    void SeedDevices(const uuids::uuid& userId, const std::vector<std::string>& deviceTokens)
    {
        for (const std::string& deviceToken : deviceTokens)
        {
            m_Store->SeedDevice(userId, PushDevice{ .DeviceName = "unknown", .DeviceToken = deviceToken, .Platform = "android", .LastSeen = std::chrono::system_clock::now() });
        }
    }

    [[nodiscard]] bool HasRequest(const std::string& method, const std::string& pathPrefix) const
    {
        const std::vector<RecordedKratosRequest> requests = m_Kratos.GetRequests();
        return std::ranges::any_of(requests, [&](const RecordedKratosRequest& request) { return request.Method == method && request.Path.starts_with(pathPrefix); });
    }

    uuids::uuid m_AliceId;
    uuids::uuid m_BobId;
    std::shared_ptr<FakeFcmTransport> m_Transport;
    FakeKratos m_Kratos;
    std::shared_ptr<FakePushDeviceStore> m_Store;
    std::shared_ptr<FakeTokenStore> m_TokenStore;
    std::shared_ptr<FakeUsageStore> m_UsageStore;
    Logger m_Logger;
    Options m_Options;
    HttpApi m_Api;
    Options m_UnreachableOptions;

private:
    [[nodiscard]] static Options CreateOptions(const std::string& url)
    {
        Options options;
        options.Kratos.PublicUrl = url;
        options.Kratos.AdminUrl = url;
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

// ---------------------------------------------------------------- Login

TEST_CASE_METHOD(HttpAuthFixture, "Login returns the username, a session token and the identity id", "[http]")
{
    const drogon::HttpResponsePtr response = Login(LOGIN_BODY);

    REQUIRE(response->statusCode() == drogon::k200OK);
    const nlohmann::json body = ParseBody(response);
    CHECK(body["username"] == "carol");
    CHECK(body["identity_id"] == CAROL);
    CHECK(!body["session_token"].get<std::string>().empty());
    CHECK(m_Kratos.HasSession("carol-login"));
}

TEST_CASE_METHOD(HttpAuthFixture, "The token that Login returns works with Validate", "[http]")
{
    const nlohmann::json loginBody = ParseBody(Login(LOGIN_BODY));

    const drogon::HttpResponsePtr response = Validate(CreateBearerRequest(loginBody["session_token"].get<std::string>()));

    REQUIRE(response->statusCode() == drogon::k200OK);
    CHECK(ParseBody(response)["identity_id"] == CAROL);
}

TEST_CASE_METHOD(HttpAuthFixture, "Login with a wrong password is refused with 400 and creates no session", "[http]")
{
    const drogon::HttpResponsePtr response = Login(R"({"username":"carol","password":"wrong"})");

    CHECK(response->statusCode() == drogon::k400BadRequest);
    CHECK(HasErrorMessage(response));
    CHECK_FALSE(m_Kratos.HasSession("carol-login"));
}

TEST_CASE_METHOD(HttpAuthFixture, "Login with an unknown user is refused with 400 and creates no session", "[http]")
{
    const drogon::HttpResponsePtr response = Login(R"({"username":"ghost","password":"whatever"})");

    CHECK(response->statusCode() == drogon::k400BadRequest);
    CHECK(HasErrorMessage(response));
    CHECK_FALSE(m_Kratos.HasSession("ghost-login"));
}

TEST_CASE_METHOD(HttpAuthFixture, "Login errors do not reveal whether the user or the password was wrong", "[http]")
{
    const drogon::HttpResponsePtr wrongPassword = Login(R"({"username":"carol","password":"wrong"})");
    const drogon::HttpResponsePtr unknownUser = Login(R"({"username":"ghost","password":"wrong"})");

    CHECK(wrongPassword->statusCode() == unknownUser->statusCode());
    CHECK(std::string(wrongPassword->getBody()) == std::string(unknownUser->getBody()));
}

TEST_CASE_METHOD(HttpAuthFixture, "Login rejects an invalid body with 400 and makes no Kratos request", "[http]")
{
    const std::string body = GENERATE(
        std::string("not json"),
        std::string(""),
        std::string("[]"),
        std::string("\"text\""),
        std::string(R"({"password":"carol-password"})"),
        std::string(R"({"username":"carol"})"),
        std::string(R"({"username":1,"password":"carol-password"})"),
        std::string(R"({"username":"carol","password":true})"),
        std::string(R"({"username":null,"password":"carol-password"})"),
        std::string(R"({"username":"carol","password":["x"]})"));
    CAPTURE(body);

    const drogon::HttpResponsePtr response = Login(body);

    CHECK(response->statusCode() == drogon::k400BadRequest);
    CHECK(HasErrorMessage(response));
    CHECK(m_Kratos.GetRequests().empty());
}

TEST_CASE_METHOD(HttpAuthFixture, "Login gives 503 when Kratos fails to create the flow with 503", "[http]")
{
    m_Kratos.FailRequests("GET", "/self-service/login/api", 503, "flow unavailable");

    const drogon::HttpResponsePtr response = Login(LOGIN_BODY);

    CHECK(response->statusCode() == drogon::k503ServiceUnavailable);
    CHECK(HasErrorMessage(response));
}

TEST_CASE_METHOD(HttpAuthFixture, "Login gives 503 when Kratos fails the password submission with 503", "[http]")
{
    m_Kratos.FailRequests("POST", "/self-service/login", 503, "login unavailable");

    const drogon::HttpResponsePtr response = Login(LOGIN_BODY);

    CHECK(response->statusCode() == drogon::k503ServiceUnavailable);
    CHECK(HasErrorMessage(response));
}

TEST_CASE_METHOD(HttpAuthFixture, "Login gives 503 when Kratos is unavailable", "[http]")
{
    m_Kratos.SetUnavailable(true);

    CHECK(Login(LOGIN_BODY)->statusCode() == drogon::k503ServiceUnavailable);
}

TEST_CASE_METHOD(HttpAuthFixture, "Login gives 503 when Kratos is unreachable", "[http]")
{
    const std::unique_ptr<HttpApi> api = CreateUnreachableApi();

    const drogon::HttpResponsePtr response = drogon::sync_wait(api->Login(CreateRequest(LOGIN_BODY)));

    CHECK(response->statusCode() == drogon::k503ServiceUnavailable);
    CHECK(HasErrorMessage(response));
}

// ---------------------------------------------------------------- Logout

TEST_CASE_METHOD(HttpAuthFixture, "Logout returns the token and success", "[http]")
{
    const drogon::HttpResponsePtr response = Logout(CreateBearerRequest(ALICE_TOKEN));

    REQUIRE(response->statusCode() == drogon::k200OK);
    const nlohmann::json body = ParseBody(response);
    CHECK(body["session_token"] == ALICE_TOKEN);
    CHECK(body["success"] == true);
}

TEST_CASE_METHOD(HttpAuthFixture, "Logout revokes only the caller's session", "[http]")
{
    REQUIRE(Logout(CreateBearerRequest(ALICE_TOKEN))->statusCode() == drogon::k200OK);

    CHECK_FALSE(m_Kratos.HasSession(ALICE_TOKEN));
    CHECK(m_Kratos.HasSession(BOB_TOKEN));
    CHECK(Validate(CreateBearerRequest(BOB_TOKEN))->statusCode() == drogon::k200OK);
}

TEST_CASE_METHOD(HttpAuthFixture, "The token no longer validates after Logout", "[http]")
{
    REQUIRE(Logout(CreateBearerRequest(ALICE_TOKEN))->statusCode() == drogon::k200OK);

    CHECK(Validate(CreateBearerRequest(ALICE_TOKEN))->statusCode() == drogon::k401Unauthorized);
}

TEST_CASE_METHOD(HttpAuthFixture, "A second Logout with the same token gives 401", "[http]")
{
    REQUIRE(Logout(CreateBearerRequest(ALICE_TOKEN))->statusCode() == drogon::k200OK);

    CHECK(Logout(CreateBearerRequest(ALICE_TOKEN))->statusCode() == drogon::k401Unauthorized);
}

TEST_CASE_METHOD(HttpAuthFixture, "Logout without a usable token gives 401 with a Bearer challenge and no Kratos request", "[http]")
{
    drogon::HttpRequestPtr request;
    SECTION("missing")
    {
        request = CreateRequest("");
    }
    SECTION("control character")
    {
        request = CreateBearerRequest(std::string("bad\x01token"));
    }
    SECTION("too long")
    {
        request = CreateBearerRequest(std::string(TOKEN_TOO_LONG, 'a'));
    }

    const drogon::HttpResponsePtr response = Logout(std::move(request));

    CHECK(IsBearerChallenge(response));
    CHECK(HasErrorMessage(response));
    CHECK(m_Kratos.GetRequests().empty());
}

TEST_CASE_METHOD(HttpAuthFixture, "Logout with a token that Kratos rejects gives 401 with a Bearer challenge", "[http]")
{
    CHECK(IsBearerChallenge(Logout(CreateBearerRequest("unknown-token"))));
}

TEST_CASE_METHOD(HttpAuthFixture, "Logout with a token that Kratos rejects has a non-empty error", "[http]")
{
    const drogon::HttpResponsePtr response = Logout(CreateBearerRequest("unknown-token"));

    CHECK(response->statusCode() == drogon::k401Unauthorized);
    CHECK(HasErrorMessage(response));
}

TEST_CASE_METHOD(HttpAuthFixture, "Logout gives 503 when the session check fails with 503", "[http]")
{
    m_Kratos.SetUnavailable(true);

    CHECK(Logout(CreateBearerRequest(ALICE_TOKEN))->statusCode() == drogon::k503ServiceUnavailable);
}

TEST_CASE_METHOD(HttpAuthFixture, "Logout gives 503 when the revocation fails with 503", "[http]")
{
    m_Kratos.FailRequests("DELETE", "/admin/sessions", 503, "revoke unavailable");

    const drogon::HttpResponsePtr response = Logout(CreateBearerRequest(ALICE_TOKEN));

    CHECK(response->statusCode() == drogon::k503ServiceUnavailable);
    CHECK(m_Kratos.HasSession(ALICE_TOKEN));
}

TEST_CASE_METHOD(HttpAuthFixture, "Logout gives 503 when Kratos is unreachable", "[http]")
{
    const std::unique_ptr<HttpApi> api = CreateUnreachableApi();

    const drogon::HttpResponsePtr response = drogon::sync_wait(api->Logout(CreateBearerRequest(ALICE_TOKEN)));

    CHECK(response->statusCode() == drogon::k503ServiceUnavailable);
    CHECK(HasErrorMessage(response));
    CHECK_FALSE(response->getBody().contains("/v1/auth/register is not currently available"));
}

// ---------------------------------------------------------------- Register

TEST_CASE_METHOD(HttpAuthFixture, "Register returns the username and the identity id", "[http]")
{
    const drogon::HttpResponsePtr response = RegisterUser(REGISTER_BODY);

    REQUIRE(response->statusCode() == drogon::k200OK);
    const nlohmann::json body = ParseBody(response);
    CHECK(body["username"] == "dave");
    const std::string identityId = body["identity_id"].get<std::string>();
    CHECK(!identityId.empty());
    CHECK(m_Kratos.HasIdentity(identityId));
}

TEST_CASE_METHOD(HttpAuthFixture, "A registered user can log in", "[http]")
{
    REQUIRE(RegisterUser(REGISTER_BODY)->statusCode() == drogon::k200OK);

    const drogon::HttpResponsePtr response = Login(R"({"username":"dave","password":"dave-password"})");

    REQUIRE(response->statusCode() == drogon::k200OK);
    CHECK(ParseBody(response)["username"] == "dave");
}

TEST_CASE_METHOD(HttpAuthFixture, "Register passes the email to Kratos as the recovery email trait", "[http]")
{
    REQUIRE(RegisterUser(REGISTER_BODY)->statusCode() == drogon::k200OK);

    const std::vector<RecordedKratosRequest> requests = m_Kratos.GetRequests();
    const auto it = std::ranges::find_if(requests, [](const RecordedKratosRequest& request) { return request.Method == "POST" && request.Path == "/admin/identities"; });
    REQUIRE(it != requests.end());
    const nlohmann::json sent = nlohmann::json::parse(it->Body);
    CHECK(sent["traits"]["recovery_email"] == "dave@example.com");
}

TEST_CASE_METHOD(HttpAuthFixture, "Register rejects an invalid body with 400 and makes no Kratos request", "[http]")
{
    const std::string body = GENERATE(
        std::string("not json"),
        std::string(""),
        std::string("[]"),
        std::string(R"({"password":"p","email":"e@example.com"})"),
        std::string(R"({"username":"u","email":"e@example.com"})"),
        std::string(R"({"username":"u","password":"p"})"),
        std::string(R"({"username":5,"password":"p","email":"e@example.com"})"),
        std::string(R"({"username":"u","password":false,"email":"e@example.com"})"),
        std::string(R"({"username":"u","password":"p","email":["e@example.com"]})"));
    CAPTURE(body);

    const drogon::HttpResponsePtr response = RegisterUser(body);

    CHECK(response->statusCode() == drogon::k400BadRequest);
    CHECK(HasErrorMessage(response));
    CHECK(m_Kratos.GetRequests().empty());
}

TEST_CASE_METHOD(HttpAuthFixture, "Register refuses a duplicate username with a client error", "[http]")
{
    REQUIRE(RegisterUser(REGISTER_BODY)->statusCode() == drogon::k200OK);

    const drogon::HttpResponsePtr response = RegisterUser(REGISTER_BODY);

    CHECK(response->statusCode() >= 400);
    CHECK(response->statusCode() < 500);
    CHECK(HasErrorMessage(response));
}

TEST_CASE_METHOD(HttpAuthFixture, "Register gives 503 when Kratos fails with 503", "[http]")
{
    m_Kratos.FailRequests("POST", "/admin/identities", 503, "identities unavailable");

    const drogon::HttpResponsePtr response = RegisterUser(REGISTER_BODY);

    CHECK(response->statusCode() == drogon::k503ServiceUnavailable);
    CHECK(HasErrorMessage(response));
    CHECK_FALSE(response->getBody().contains("/v1/auth/register is not currently available"));
}

TEST_CASE_METHOD(HttpAuthFixture, "Register gives 503 when Kratos is unavailable", "[http]")
{
    m_Kratos.SetUnavailable(true);

    const drogon::HttpResponsePtr response = RegisterUser(REGISTER_BODY);

    CHECK(response->statusCode() == drogon::k503ServiceUnavailable);
    CHECK_FALSE(response->getBody().contains("/v1/auth/register is not currently available"));
}

TEST_CASE_METHOD(HttpAuthFixture, "Register gives 503 when Kratos is unreachable", "[http]")
{
    const std::unique_ptr<HttpApi> api = CreateUnreachableApi();

    const drogon::HttpResponsePtr response = drogon::sync_wait(api->RegisterUser(CreateRequest(REGISTER_BODY)));

    CHECK(response->statusCode() == drogon::k503ServiceUnavailable);
    CHECK(HasErrorMessage(response));
    CHECK_FALSE(response->getBody().contains("/v1/auth/register is not currently available"));
}

TEST_CASE_METHOD(HttpAuthFixture, "RegisterUser is refused with 503 when RegisterUser in options is false", "[http]")
{
    const bool previous = m_Options.Server.RegistrationAllowed;
    const std::function<void(bool*)> restore = [&previous](bool* ptr) { *ptr = previous; };
    const std::unique_ptr<bool, decltype(restore)> guard{ &m_Options.Server.RegistrationAllowed, restore };

    m_Options.Server.RegistrationAllowed = false;

    const drogon::HttpResponsePtr response = RegisterUser(REGISTER_BODY);

    CHECK(response->statusCode() == drogon::k503ServiceUnavailable);
    CHECK(response->getBody().contains("/v1/auth/register is not currently available"));
}

// ---------------------------------------------------------------- Validate

TEST_CASE_METHOD(HttpAuthFixture, "Validate returns the identity id of a valid session", "[http]")
{
    const drogon::HttpResponsePtr response = Validate(CreateBearerRequest(ALICE_TOKEN));

    REQUIRE(response->statusCode() == drogon::k200OK);
    CHECK(ParseBody(response)["identity_id"] == ALICE);
}

TEST_CASE_METHOD(HttpAuthFixture, "Validate accepts the scheme in any case", "[http]")
{
    const drogon::HttpResponsePtr response = Validate(CreateRequest("", std::string("bearer ") + ALICE_TOKEN));

    REQUIRE(response->statusCode() == drogon::k200OK);
    CHECK(ParseBody(response)["identity_id"] == ALICE);
}

TEST_CASE_METHOD(HttpAuthFixture, "Validate without a usable token gives 401 with a Bearer challenge and no Kratos request", "[http]")
{
    drogon::HttpRequestPtr request;
    SECTION("missing")
    {
        request = CreateRequest("");
    }
    SECTION("control character")
    {
        request = CreateBearerRequest(std::string("bad\x01token"));
    }
    SECTION("too long")
    {
        request = CreateBearerRequest(std::string(TOKEN_TOO_LONG, 'a'));
    }
    SECTION("wrong scheme")
    {
        request = CreateRequest("", "Basic abc");
    }

    const drogon::HttpResponsePtr response = Validate(std::move(request));

    CHECK(IsBearerChallenge(response));
    CHECK(HasErrorMessage(response));
    CHECK(m_Kratos.GetRequests().empty());
}

TEST_CASE_METHOD(HttpAuthFixture, "Validate gives 401 for an unknown token", "[http]")
{
    const drogon::HttpResponsePtr response = Validate(CreateBearerRequest("unknown-token"));

    CHECK(response->statusCode() == drogon::k401Unauthorized);
    CHECK(HasErrorMessage(response));
}

TEST_CASE_METHOD(HttpAuthFixture, "Every 401 for a token that Kratos rejects has a Bearer challenge", "[http]")
{
    SECTION("Validate")
    {
        CHECK(IsBearerChallenge(Validate(CreateBearerRequest("unknown-token"))));
    }
    SECTION("Logout")
    {
        CHECK(IsBearerChallenge(Logout(CreateBearerRequest("unknown-token"))));
    }
    SECTION("DeleteAccount")
    {
        CHECK(IsBearerChallenge(DeleteAccount(CreateBearerRequest("unknown-token"))));
    }
}

TEST_CASE_METHOD(HttpAuthFixture, "Validate gives 503 when Kratos is unavailable", "[http]")
{
    m_Kratos.SetUnavailable(true);

    const drogon::HttpResponsePtr response = Validate(CreateBearerRequest(ALICE_TOKEN));

    CHECK(response->statusCode() == drogon::k503ServiceUnavailable);
    CHECK(HasErrorMessage(response));
}

TEST_CASE_METHOD(HttpAuthFixture, "Validate gives 503 when Kratos is unreachable", "[http]")
{
    const std::unique_ptr<HttpApi> api = CreateUnreachableApi();

    const drogon::HttpResponsePtr response = drogon::sync_wait(api->Validate(CreateBearerRequest(ALICE_TOKEN)));

    CHECK(response->statusCode() == drogon::k503ServiceUnavailable);
    CHECK(HasErrorMessage(response));
}

// ---------------------------------------------------------------- DeleteAccount

TEST_CASE_METHOD(HttpAuthFixture, "DeleteAccount returns the identity id and success for a valid session", "[http]")
{
    const drogon::HttpResponsePtr response = DeleteAccountAsAlice();

    REQUIRE(response->statusCode() == drogon::k200OK);
    const nlohmann::json body = ParseBody(response);
    CHECK(body["identity_id"] == ALICE);
    CHECK(body["success"] == true);
}

TEST_CASE_METHOD(HttpAuthFixture, "DeleteAccount removes the identity", "[http]")
{
    REQUIRE(DeleteAccountAsAlice()->statusCode() == drogon::k200OK);

    CHECK_FALSE(m_Kratos.HasIdentity(ALICE));
}

TEST_CASE_METHOD(HttpAuthFixture, "DeleteAccount removes all devices of the user and leaves other users alone", "[http]")
{
    SeedDevices(m_AliceId, { "alice-phone", "alice-tablet", "alice-laptop" });
    SeedDevices(m_BobId, { "bob-phone" });

    REQUIRE(DeleteAccountAsAlice()->statusCode() == drogon::k200OK);

    CHECK_FALSE(m_Store->FindDevice(m_AliceId, "alice-phone").has_value());
    CHECK_FALSE(m_Store->FindDevice(m_AliceId, "alice-tablet").has_value());
    CHECK_FALSE(m_Store->FindDevice(m_AliceId, "alice-laptop").has_value());
    CHECK(m_Store->FindDevice(m_BobId, "bob-phone").has_value());
    CHECK_FALSE(m_Kratos.HasIdentity(ALICE));
    CHECK(m_Kratos.HasIdentity(BOB));
}

TEST_CASE_METHOD(HttpAuthFixture, "DeleteAccount works for a user without devices", "[http]")
{
    const drogon::HttpResponsePtr response = DeleteAccountAsAlice();

    CHECK(response->statusCode() == drogon::k200OK);
    CHECK_FALSE(m_Kratos.HasIdentity(ALICE));
}

TEST_CASE_METHOD(HttpAuthFixture, "DeleteAccount without a usable token gives 401 with a Bearer challenge and deletes nothing", "[http]")
{
    SeedDevices(m_AliceId, { "alice-phone" });

    SECTION("missing")
    {
        CHECK(IsBearerChallenge(DeleteAccount(CreateRequest(""))));
    }
    SECTION("control character")
    {
        CHECK(IsBearerChallenge(DeleteAccount(CreateBearerRequest(std::string("bad\x01token")))));
    }

    CHECK(m_Kratos.HasIdentity(ALICE));
    CHECK(m_Store->FindDevice(m_AliceId, "alice-phone").has_value());
}

TEST_CASE_METHOD(HttpAuthFixture, "DeleteAccount with an unknown token gives 401 and deletes nothing", "[http]")
{
    SeedDevices(m_AliceId, { "alice-phone" });

    const drogon::HttpResponsePtr response = DeleteAccount(CreateBearerRequest("unknown-token"));

    CHECK(response->statusCode() == drogon::k401Unauthorized);
    CHECK(HasErrorMessage(response));
    CHECK(m_Kratos.HasIdentity(ALICE));
    CHECK(m_Store->FindDevice(m_AliceId, "alice-phone").has_value());
}

TEST_CASE_METHOD(HttpAuthFixture, "DeleteAccount gives 500 and keeps the identity when finding devices fails", "[http]")
{
    SeedDevices(m_AliceId, { "alice-phone" });
    m_Store->SetFindFails(true);

    const drogon::HttpResponsePtr response = DeleteAccountAsAlice();

    CHECK(response->statusCode() == drogon::k500InternalServerError);
    CHECK(HasErrorMessage(response));
    CHECK(m_Kratos.HasIdentity(ALICE));
}

TEST_CASE_METHOD(HttpAuthFixture, "DeleteAccount gives 500 and keeps the identity when removing a device fails", "[http]")
{
    SeedDevices(m_AliceId, { "alice-phone", "alice-tablet" });
    m_Store->SetRemoveFails(true);

    const drogon::HttpResponsePtr response = DeleteAccountAsAlice();

    CHECK(response->statusCode() == drogon::k500InternalServerError);
    CHECK(HasErrorMessage(response));
    CHECK(m_Kratos.HasIdentity(ALICE));
}

TEST_CASE_METHOD(HttpAuthFixture, "DeleteAccount gives 503 and keeps the identity when Kratos fails the deletion with 503", "[http]")
{
    m_Kratos.FailRequests("DELETE", "/admin/identities", 503, "delete unavailable");

    const drogon::HttpResponsePtr response = DeleteAccountAsAlice();

    CHECK(response->statusCode() == drogon::k503ServiceUnavailable);
    CHECK(HasErrorMessage(response));
    CHECK(m_Kratos.HasIdentity(ALICE));
}

TEST_CASE_METHOD(HttpAuthFixture, "DeleteAccount gives 503 when Kratos is unavailable", "[http]")
{
    m_Kratos.SetUnavailable(true);

    CHECK(DeleteAccountAsAlice()->statusCode() == drogon::k503ServiceUnavailable);
}

TEST_CASE_METHOD(HttpAuthFixture, "DeleteAccount gives 503 when Kratos is unreachable", "[http]")
{
    const std::unique_ptr<HttpApi> api = CreateUnreachableApi();

    const drogon::HttpResponsePtr response = drogon::sync_wait(api->DeleteAccount(CreateBearerRequest(ALICE_TOKEN)));

    CHECK(response->statusCode() == drogon::k503ServiceUnavailable);
    CHECK(HasErrorMessage(response));
}

TEST_CASE_METHOD(HttpAuthFixture, "DeleteAccount is refused with 503 after Close and deletes nothing", "[http]")
{
    SeedDevices(m_AliceId, { "alice-phone" });
    m_Api.Close();

    const drogon::HttpResponsePtr response = DeleteAccountAsAlice();

    CHECK(response->statusCode() == drogon::k503ServiceUnavailable);
    CHECK(m_Kratos.HasIdentity(ALICE));
    CHECK(m_Store->FindDevice(m_AliceId, "alice-phone").has_value());
}

// ---------------------------------------------------------------- Tokens

namespace
{

// The JSON names that the tests of /v1/auth/tokens rely on
constexpr const char* TOKENS_FIELD = "tokens"; // GET: the array of tokens
constexpr const char* TOKEN_ID_FIELD = "id"; // GET and POST: the id that DELETE takes
constexpr const char* TOKEN_SECRET_FIELD = "token"; // POST only: the token itself
constexpr const char* CREATE_TOKEN_BODY = R"({"name":"ci", "permissions":0})";
constexpr const char* TOKEN_NAME = "ci"; // the name in CREATE_TOKEN_BODY
constexpr const char* OTHER_TOKEN_NAME = "deploy";
constexpr const char* UNKNOWN_TOKEN_ID = "9e8d7c6b-5a49-4382-9716-05f4e3d2c1b0";

enum class TokenEndpoint : uint8_t
{
    Get,
    Create,
    Delete
};

/**
 * @brief The auth fixture plus helpers that call /v1/auth/tokens.
 */
class HttpTokensFixture : public HttpAuthFixture
{
protected:
    [[nodiscard]] static drogon::HttpResponsePtr Call(HttpApi& api, TokenEndpoint endpoint, const drogon::HttpRequestPtr& request, const std::string& tokenId = UNKNOWN_TOKEN_ID)
    {
        drogon::HttpResponsePtr response;
        switch (endpoint)
        {
        case TokenEndpoint::Get:
            response = drogon::sync_wait(api.GetTokens(request));
            break;
        case TokenEndpoint::Create:
            response = drogon::sync_wait(api.CreateToken(request));
            break;
        case TokenEndpoint::Delete:
            response = drogon::sync_wait(api.DeleteToken(request, tokenId));
            break;
        }

        // Stops the test here instead of crashing the whole run
        REQUIRE(response != nullptr);
        return response;
    }

    [[nodiscard]] drogon::HttpResponsePtr GetTokens(const std::string& sessionToken)
    {
        return Call(m_Api, TokenEndpoint::Get, CreateBearerRequest(sessionToken));
    }

    [[nodiscard]] drogon::HttpResponsePtr CreateToken(const std::string& sessionToken, const std::string& name = TOKEN_NAME)
    {
        const nlohmann::json body = { { "name", name }, { "permissions", 0 } };
        return Call(m_Api, TokenEndpoint::Create, CreateBearerRequest(sessionToken, body.dump()));
    }

    [[nodiscard]] drogon::HttpResponsePtr DeleteToken(const std::string& sessionToken, const std::string& tokenId)
    {
        return Call(m_Api, TokenEndpoint::Delete, CreateBearerRequest(sessionToken), tokenId);
    }

    [[nodiscard]] static bool IsSuccess(const drogon::HttpResponsePtr& response)
    {
        return response->statusCode() >= 200 && response->statusCode() < 300;
    }

    /**
     * @brief Creates a token, which must succeed, and returns the answer.
     */
    [[nodiscard]] nlohmann::json RequireCreatedToken(const std::string& sessionToken, const std::string& name = TOKEN_NAME)
    {
        const drogon::HttpResponsePtr response = CreateToken(sessionToken, name);
        CAPTURE(response->statusCode(), std::string(response->getBody()));
        REQUIRE(IsSuccess(response));

        const nlohmann::json body = ParseBody(response);
        REQUIRE(body.is_object());
        REQUIRE(IsNonEmptyString(body, TOKEN_ID_FIELD));
        REQUIRE(IsNonEmptyString(body, TOKEN_SECRET_FIELD));
        return body;
    }

    [[nodiscard]] std::string RequireCreatedTokenId(const std::string& sessionToken, const std::string& name = TOKEN_NAME)
    {
        return RequireCreatedToken(sessionToken, name).at(TOKEN_ID_FIELD).get<std::string>();
    }

    /**
     * @brief The sorted ids of the user's tokens; listing them must succeed.
     */
    [[nodiscard]] std::vector<std::string> RequireTokenIds(const std::string& sessionToken)
    {
        const drogon::HttpResponsePtr response = GetTokens(sessionToken);
        CAPTURE(response->statusCode(), std::string(response->getBody()));
        REQUIRE(response->statusCode() == drogon::k200OK);

        const nlohmann::json body = ParseBody(response);
        REQUIRE(body.is_object());
        REQUIRE(body.contains(TOKENS_FIELD));
        REQUIRE(body.at(TOKENS_FIELD).is_array());

        std::vector<std::string> ids;
        for (const nlohmann::json& token : body.at(TOKENS_FIELD))
        {
            REQUIRE(token.is_object());
            REQUIRE(IsNonEmptyString(token, TOKEN_ID_FIELD));
            ids.push_back(token.at(TOKEN_ID_FIELD).get<std::string>());
        }
        std::ranges::sort(ids);
        return ids;
    }

    [[nodiscard]] static std::vector<std::string> Sorted(std::vector<std::string> values)
    {
        std::ranges::sort(values);
        return values;
    }

private:
    [[nodiscard]] static bool IsNonEmptyString(const nlohmann::json& object, const std::string& key)
    {
        const nlohmann::json::const_iterator value = object.find(key);
        return value != object.end() && value->is_string() && !value->get_ref<const std::string&>().empty();
    }
};

} // namespace

TEST_CASE_METHOD(HttpTokensFixture, "The token endpoints without a usable session token give 401 with a Bearer challenge and no Kratos request", "[http]")
{
    const TokenEndpoint endpoint = GENERATE(TokenEndpoint::Get, TokenEndpoint::Create, TokenEndpoint::Delete);
    CAPTURE(static_cast<int>(endpoint));

    drogon::HttpRequestPtr request;
    SECTION("missing")
    {
        request = CreateRequest(CREATE_TOKEN_BODY);
    }
    SECTION("control character")
    {
        request = CreateBearerRequest(std::string("bad\x01token"), CREATE_TOKEN_BODY);
    }
    SECTION("too long")
    {
        request = CreateBearerRequest(std::string(TOKEN_TOO_LONG, 'a'), CREATE_TOKEN_BODY);
    }
    SECTION("wrong scheme")
    {
        request = CreateRequest(CREATE_TOKEN_BODY, "Basic abc");
    }

    const drogon::HttpResponsePtr response = Call(m_Api, endpoint, request);

    CHECK(IsBearerChallenge(response));
    CHECK(HasErrorMessage(response));
    CHECK(m_Kratos.GetRequests().empty());
}

TEST_CASE_METHOD(HttpTokensFixture, "The token endpoints give 401 with a Bearer challenge for a session token that Kratos rejects", "[http]")
{
    const TokenEndpoint endpoint = GENERATE(TokenEndpoint::Get, TokenEndpoint::Create, TokenEndpoint::Delete);
    CAPTURE(static_cast<int>(endpoint));

    const drogon::HttpResponsePtr response = Call(m_Api, endpoint, CreateBearerRequest("unknown-token", CREATE_TOKEN_BODY));

    CHECK(IsBearerChallenge(response));
    CHECK(HasErrorMessage(response));
}

TEST_CASE_METHOD(HttpTokensFixture, "The token endpoints give 503 when Kratos is unavailable", "[http]")
{
    const TokenEndpoint endpoint = GENERATE(TokenEndpoint::Get, TokenEndpoint::Create, TokenEndpoint::Delete);
    CAPTURE(static_cast<int>(endpoint));
    m_Kratos.SetUnavailable(true);

    const drogon::HttpResponsePtr response = Call(m_Api, endpoint, CreateBearerRequest(ALICE_TOKEN, CREATE_TOKEN_BODY));

    CHECK(response->statusCode() == drogon::k503ServiceUnavailable);
    CHECK(HasErrorMessage(response));
}

TEST_CASE_METHOD(HttpTokensFixture, "The token endpoints give 503 when Kratos is unreachable", "[http]")
{
    const TokenEndpoint endpoint = GENERATE(TokenEndpoint::Get, TokenEndpoint::Create, TokenEndpoint::Delete);
    CAPTURE(static_cast<int>(endpoint));
    const std::unique_ptr<HttpApi> api = CreateUnreachableApi();

    const drogon::HttpResponsePtr response = Call(*api, endpoint, CreateBearerRequest(ALICE_TOKEN, CREATE_TOKEN_BODY));

    CHECK(response->statusCode() == drogon::k503ServiceUnavailable);
    CHECK(HasErrorMessage(response));
}

TEST_CASE_METHOD(HttpTokensFixture, "The token endpoints are refused with 503 after Close", "[http]")
{
    const TokenEndpoint endpoint = GENERATE(TokenEndpoint::Get, TokenEndpoint::Create, TokenEndpoint::Delete);
    CAPTURE(static_cast<int>(endpoint));
    m_Api.Close();

    const drogon::HttpResponsePtr response = Call(m_Api, endpoint, CreateBearerRequest(ALICE_TOKEN, CREATE_TOKEN_BODY));

    CHECK(response->statusCode() == drogon::k503ServiceUnavailable);
    CHECK(HasErrorMessage(response));
    CHECK(m_Api.ActiveCount() == 0);
}

TEST_CASE_METHOD(HttpTokensFixture, "The token endpoints work while the limit of pending sends is reached", "[http]")
{
    SeedDevices(m_AliceId, { "alice-phone" });
    m_Transport->SendGate().Close();
    for (size_t i = 0; i < MAX_PENDING_SENDS; ++i)
    {
        REQUIRE(drogon::sync_wait(m_Api.Send(CreateBearerRequest(ALICE_TOKEN, R"({"data":{"a":"b"}})")))->statusCode() == drogon::k202Accepted);
    }

    const drogon::HttpResponsePtr created = CreateToken(ALICE_TOKEN);
    const drogon::HttpResponsePtr listed = GetTokens(ALICE_TOKEN);
    const drogon::HttpResponsePtr deleted = DeleteToken(ALICE_TOKEN, std::string(64, 'a'));
    m_Transport->SendGate().Open();

    CHECK(IsSuccess(created));
    CHECK(IsSuccess(listed));
    CHECK(deleted->statusCode() == drogon::k404NotFound);
}

TEST_CASE_METHOD(HttpTokensFixture, "The token endpoints check the session with Kratos once", "[http]")
{
    const TokenEndpoint endpoint = GENERATE(TokenEndpoint::Get, TokenEndpoint::Create, TokenEndpoint::Delete);
    CAPTURE(static_cast<int>(endpoint));

    static_cast<void>(Call(m_Api, endpoint, CreateBearerRequest(ALICE_TOKEN, CREATE_TOKEN_BODY)));

    REQUIRE(m_Kratos.GetRequests().size() == 1);
    CHECK(HasRequest("GET", "/sessions/whoami"));
}

TEST_CASE_METHOD(HttpTokensFixture, "GetTokens gives an empty list for a user without tokens", "[http]")
{
    CHECK(RequireTokenIds(ALICE_TOKEN).empty());
}

TEST_CASE_METHOD(HttpTokensFixture, "GetTokens lists every token that the user created", "[http]")
{
    const std::string first = RequireCreatedTokenId(ALICE_TOKEN);
    const std::string second = RequireCreatedTokenId(ALICE_TOKEN, OTHER_TOKEN_NAME);

    CHECK(RequireTokenIds(ALICE_TOKEN) == Sorted({ first, second }));
}

TEST_CASE_METHOD(HttpTokensFixture, "GetTokens lists only the caller's tokens", "[http]")
{
    const std::string aliceTokenId = RequireCreatedTokenId(ALICE_TOKEN);
    const std::string bobTokenId = RequireCreatedTokenId(BOB_TOKEN);

    CHECK(RequireTokenIds(ALICE_TOKEN) == std::vector<std::string>{ aliceTokenId });
    CHECK(RequireTokenIds(BOB_TOKEN) == std::vector<std::string>{ bobTokenId });
}

TEST_CASE_METHOD(HttpTokensFixture, "GetTokens does not reveal the token itself", "[http]")
{
    const std::string secret = RequireCreatedToken(ALICE_TOKEN).at(TOKEN_SECRET_FIELD).get<std::string>();

    const drogon::HttpResponsePtr response = GetTokens(ALICE_TOKEN);

    REQUIRE(response->statusCode() == drogon::k200OK);
    CHECK_FALSE(response->getBody().contains(secret));
}

TEST_CASE_METHOD(HttpTokensFixture, "CreateToken gives 201 and forbids caching the secret", "[http]")
{
    const drogon::HttpResponsePtr response = CreateToken(ALICE_TOKEN);

    CHECK(response->statusCode() == drogon::k201Created);
    CHECK(response->getHeader("cache-control") == "no-store");
}

TEST_CASE_METHOD(HttpTokensFixture, "CreateToken gives a new id and a new token each time", "[http]")
{
    const nlohmann::json first = RequireCreatedToken(ALICE_TOKEN);
    const nlohmann::json second = RequireCreatedToken(ALICE_TOKEN, OTHER_TOKEN_NAME);

    CHECK(first.at(TOKEN_ID_FIELD) != second.at(TOKEN_ID_FIELD));
    CHECK(first.at(TOKEN_SECRET_FIELD) != second.at(TOKEN_SECRET_FIELD));
}

TEST_CASE_METHOD(HttpTokensFixture, "CreateToken does not return the caller's session token", "[http]")
{
    CHECK(RequireCreatedToken(ALICE_TOKEN).at(TOKEN_SECRET_FIELD) != ALICE_TOKEN);
}

TEST_CASE_METHOD(HttpTokensFixture, "CreateToken creates nothing when Kratos is unavailable", "[http]")
{
    m_Kratos.SetUnavailable(true);
    CHECK(CreateToken(ALICE_TOKEN)->statusCode() == drogon::k503ServiceUnavailable);
    m_Kratos.SetUnavailable(false);

    CHECK(RequireTokenIds(ALICE_TOKEN).empty());
}

TEST_CASE_METHOD(HttpTokensFixture, "CreateToken gives 409 for a name that the user already has and creates nothing", "[http]")
{
    const std::string first = RequireCreatedTokenId(ALICE_TOKEN);
    const std::string second = RequireCreatedTokenId(ALICE_TOKEN, OTHER_TOKEN_NAME);

    // Both names, so that the check has to look at every token of the user
    for (const char* const name : { TOKEN_NAME, OTHER_TOKEN_NAME })
    {
        CAPTURE(name);
        const drogon::HttpResponsePtr response = CreateToken(ALICE_TOKEN, name);

        CHECK(response->statusCode() == drogon::k409Conflict);
        CHECK(HasErrorMessage(response));
    }

    CHECK(RequireTokenIds(ALICE_TOKEN) == Sorted({ first, second }));
}

TEST_CASE_METHOD(HttpTokensFixture, "GetTokens gives the times of a token in seconds", "[http]")
{
    const int64_t before = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    const int64_t expiresAt = before + 3600;
    const nlohmann::json body = { { "name", TOKEN_NAME }, { "permissions", 0 }, { "expires_at", expiresAt } };
    const drogon::HttpResponsePtr created = Call(m_Api, TokenEndpoint::Create, CreateBearerRequest(ALICE_TOKEN, body.dump()));
    REQUIRE(IsSuccess(created));
    REQUIRE(drogon::sync_wait(m_TokenStore->ValidateToken(ParseBody(created).at(TOKEN_SECRET_FIELD).get<std::string>())).has_value());

    const nlohmann::json token = ParseBody(GetTokens(ALICE_TOKEN)).at(TOKENS_FIELD).at(0);

    CHECK(token.at("expires_at") == expiresAt);
    CHECK(token.at("created_at").get<int64_t>() >= before);
    CHECK(token.at("created_at").get<int64_t>() <= token.at("last_used").get<int64_t>());
    CHECK(token.at("last_used").get<int64_t>() >= before);
    CHECK(token.at("last_used").get<int64_t>() < expiresAt);
}

TEST_CASE_METHOD(HttpTokensFixture, "CreateToken gives 400 for an invalid name, description or expiry and creates nothing", "[http]")
{
    for (const char* const body : { R"({"name":"","permissions":0})", R"({"name":"a\u0000b","permissions":0})", R"({"name":"ci","permissions":0,"description":"a\nb"})", R"({"name":"ci","permissions":0,"expires_at":-1})", R"({"name":"ci","permissions":0,"expires_at":9999999999999999})" })
    {
        CAPTURE(body);
        const drogon::HttpResponsePtr response = Call(m_Api, TokenEndpoint::Create, CreateBearerRequest(ALICE_TOKEN, body));

        CHECK(response->statusCode() == drogon::k400BadRequest);
        CHECK(HasErrorMessage(response));
    }

    CHECK(RequireTokenIds(ALICE_TOKEN).empty());
}

TEST_CASE_METHOD(HttpTokensFixture, "CreateToken gives 400 for a name that is too long and creates nothing", "[http]")
{
    CHECK(CreateToken(ALICE_TOKEN, std::string(2049, 'a'))->statusCode() == drogon::k400BadRequest);
    CHECK(RequireTokenIds(ALICE_TOKEN).empty());

    CHECK(IsSuccess(CreateToken(ALICE_TOKEN, std::string(2048, 'a'))));
}

TEST_CASE_METHOD(HttpTokensFixture, "CreateToken stores every combination of the defined permission bits", "[http]")
{
    const uint16_t permissions = GENERATE(uint16_t{ 0 }, uint16_t{ 1 }, uint16_t{ 2 }, uint16_t{ 4 }, uint16_t{ 7 });
    CAPTURE(permissions);
    const nlohmann::json body = { { "name", TOKEN_NAME }, { "permissions", permissions } };

    CHECK(Call(m_Api, TokenEndpoint::Create, CreateBearerRequest(ALICE_TOKEN, body.dump()))->statusCode() == drogon::k201Created);

    CHECK(ParseBody(GetTokens(ALICE_TOKEN)).at(TOKENS_FIELD).at(0).at("permissions") == permissions);
}

TEST_CASE_METHOD(HttpTokensFixture, "CreateToken gives 400 for undefined or out of range permissions and creates nothing", "[http]")
{
    for (const char* const value : { "8", "9", "65535", "65536", "-1" })
    {
        CAPTURE(value);
        const std::string body = std::string(R"({"name":"ci","permissions":)") + value + "}";
        const drogon::HttpResponsePtr response = Call(m_Api, TokenEndpoint::Create, CreateBearerRequest(ALICE_TOKEN, body));

        CHECK(response->statusCode() == drogon::k400BadRequest);
        CHECK(HasErrorMessage(response));
    }

    CHECK(RequireTokenIds(ALICE_TOKEN).empty());
}

TEST_CASE_METHOD(HttpTokensFixture, "GetTokens lists a stored token that has undefined permission bits", "[http]")
{
    // Such tokens could be created before the API refused these bits
    REQUIRE(drogon::sync_wait(m_TokenStore->CreateToken(m_AliceId, NewUserToken{ .Name = TOKEN_NAME, .Permissions = 65535 })).has_value());

    CHECK(ParseBody(GetTokens(ALICE_TOKEN)).at(TOKENS_FIELD).at(0).at("permissions") == 65535);
}

TEST_CASE_METHOD(HttpTokensFixture, "DeleteAccount removes all tokens of the user and leaves other users alone", "[http]")
{
    const std::string aliceSecret = RequireCreatedToken(ALICE_TOKEN).at(TOKEN_SECRET_FIELD).get<std::string>();
    static_cast<void>(RequireCreatedToken(ALICE_TOKEN, OTHER_TOKEN_NAME));
    const std::string bobSecret = RequireCreatedToken(BOB_TOKEN).at(TOKEN_SECRET_FIELD).get<std::string>();

    REQUIRE(DeleteAccountAsAlice()->statusCode() == drogon::k200OK);

    CHECK(drogon::sync_wait(m_TokenStore->FindTokens(m_AliceId))->empty());
    CHECK_FALSE(drogon::sync_wait(m_TokenStore->ValidateToken(aliceSecret)).has_value());
    CHECK(drogon::sync_wait(m_TokenStore->ValidateToken(bobSecret)).has_value());
}

TEST_CASE_METHOD(HttpTokensFixture, "DeleteAccount gives 500 and keeps the identity when removing the tokens fails", "[http]")
{
    m_TokenStore->SetRemoveAllFails(true);

    const drogon::HttpResponsePtr response = DeleteAccountAsAlice();

    CHECK(response->statusCode() == drogon::k500InternalServerError);
    CHECK(HasErrorMessage(response));
    CHECK(m_Kratos.HasIdentity(ALICE));
}

TEST_CASE_METHOD(HttpTokensFixture, "CreateToken gives 409 while the account is being deleted and creates nothing", "[http]")
{
    REQUIRE(drogon::sync_wait(m_TokenStore->RemoveTokens(m_AliceId)));

    const drogon::HttpResponsePtr response = CreateToken(ALICE_TOKEN);

    CHECK(response->statusCode() == drogon::k409Conflict);
    CHECK(ParseBody(response)["error"] == "The account is being deleted, so no token can be created.");
    CHECK(RequireTokenIds(ALICE_TOKEN).empty());
    CHECK(IsSuccess(CreateToken(BOB_TOKEN)));
}

TEST_CASE_METHOD(HttpTokensFixture, "DeleteAccount lets the user create tokens again when Kratos keeps the account", "[http]")
{
    m_Kratos.FailRequests("DELETE", "/admin/identities", 503, "deletion unavailable");

    REQUIRE(DeleteAccountAsAlice()->statusCode() == drogon::k503ServiceUnavailable);

    CHECK(m_Kratos.HasIdentity(ALICE));
    CHECK_FALSE(m_TokenStore->IsOwnerDeleted(m_AliceId));
    CHECK(IsSuccess(CreateToken(ALICE_TOKEN)));
}

TEST_CASE_METHOD(HttpTokensFixture, "DeleteAccount records the completion when Kratos no longer has the identity", "[http]")
{
    m_Kratos.FailRequests("DELETE", "/admin/identities", 404, "identity not found");

    const drogon::HttpResponsePtr response = DeleteAccountAsAlice();

    CHECK(response->statusCode() == drogon::k404NotFound);
    CHECK(ParseBody(response)["error"] == "identity not found");
    CHECK(m_TokenStore->IsDeletionCompleted(m_AliceId));
    CHECK(CreateToken(ALICE_TOKEN)->statusCode() == drogon::k409Conflict);
}

TEST_CASE_METHOD(HttpTokensFixture, "DeleteAccount keeps the account when Kratos gives no usable response", "[http]")
{
    // KratosClient reports this as a false result without an error
    m_Kratos.FailRequests("DELETE", "/admin/identities", 0, "");

    const drogon::HttpResponsePtr response = DeleteAccountAsAlice();

    CHECK(response->statusCode() == drogon::k400BadRequest);
    CHECK(ParseBody(response)["success"] == false);
    CHECK_FALSE(m_TokenStore->IsOwnerDeleted(m_AliceId));
    CHECK(IsSuccess(CreateToken(ALICE_TOKEN)));
}

TEST_CASE_METHOD(HttpTokensFixture, "DeleteAccount records that the deletion completed", "[http]")
{
    REQUIRE(DeleteAccountAsAlice()->statusCode() == drogon::k200OK);

    CHECK(m_TokenStore->IsDeletionCompleted(m_AliceId));
}

TEST_CASE_METHOD(HttpTokensFixture, "DeleteAccount counts as in progress until the deletion is recorded", "[http]")
{
    int expectedStatus = drogon::k200OK;
    SECTION("the account is deleted")
    {
    }
    SECTION("the account is kept")
    {
        m_Kratos.FailRequests("DELETE", "/admin/identities", 503, "deletion unavailable");
        expectedStatus = drogon::k503ServiceUnavailable;
    }
    size_t activeDuringWrite = 0;
    m_TokenStore->SetOnDeletionWrite([&] { activeDuringWrite = m_Api.ActiveCount(); });

    CHECK(DeleteAccountAsAlice()->statusCode() == expectedStatus);

    CHECK(activeDuringWrite == 1);
    CHECK(m_Api.ActiveCount() == 0);
}

TEST_CASE_METHOD(HttpTokensFixture, "DeleteAccount logs a failed record of the deletion and still answers with success", "[http]")
{
    m_TokenStore->SetCompleteDeletionFails(true);
    m_Logger.SetLevel(LogLevel::Error);
    const CapturedErrors errors;

    const drogon::HttpResponsePtr response = DeleteAccountAsAlice();

    CHECK(response->statusCode() == drogon::k200OK);
    CHECK(ParseBody(response)["success"] == true);
    CHECK(errors.Text().contains("[ERROR]"));
    CHECK(errors.Text().contains(ALICE));
    CHECK_FALSE(errors.Text().contains(ALICE_TOKEN));
}

TEST_CASE_METHOD(HttpTokensFixture, "DeleteAccount logs a failed cancellation and keeps the answer of Kratos", "[http]")
{
    m_Kratos.FailRequests("DELETE", "/admin/identities", 503, "deletion unavailable");
    m_TokenStore->SetCancelDeletionFails(true);
    m_Logger.SetLevel(LogLevel::Error);
    const CapturedErrors errors;

    const drogon::HttpResponsePtr response = DeleteAccountAsAlice();

    CHECK(response->statusCode() == drogon::k503ServiceUnavailable);
    CHECK(ParseBody(response)["error"] == "deletion unavailable");
    CHECK(errors.Text().contains("[ERROR]"));
    CHECK(errors.Text().contains(ALICE));
    CHECK_FALSE(errors.Text().contains(ALICE_TOKEN));
}

namespace
{

constexpr const char* DELETE_ACCOUNT_TEMPLATE = "DELETE /v1/users/me";

/**
 * @brief Gives Alice and Bob a plan and usage, and deletes Alice's account with her session or a key of hers.
 */
class HttpAccountUsageFixture : public HttpAuthFixture
{
protected:
    HttpAccountUsageFixture()
    {
        for (const uuids::uuid& userId : { m_AliceId, m_BobId })
        {
            m_UsageStore->SetPlan(userId, Plan::Plus);
            m_UsageStore->SetCounters(userId, FakeUsageCounters{ .MonthCalls = 5, .MonthMessages = 3 });
        }
    }

    [[nodiscard]] std::string CreateCredential(bool isKey)
    {
        if (!isKey)
        {
            return ALICE_TOKEN;
        }

        const std::expected<std::string, TokenCreateError> key = drogon::sync_wait(m_TokenStore->CreateToken(m_AliceId, NewUserToken{ .Name = "deleter", .Permissions = std::to_underlying(TokenPermission::WriteAccount) }));
        REQUIRE(key.has_value());
        return *key;
    }

    [[nodiscard]] UsageReport Usage(const uuids::uuid& userId)
    {
        return drogon::sync_wait(m_UsageStore->FindUsage(userId, UsageGranularity::Hour)).value();
    }

    [[nodiscard]] static bool IsUntouched(const UsageReport& report, int64_t monthCalls)
    {
        return report.UserPlan == Plan::Plus && report.Current.CallsThisMonth == monthCalls && report.Current.MessagesThisMonth == 3;
    }

    [[nodiscard]] static bool IsGone(const UsageReport& report)
    {
        return report.UserPlan == Plan::Free && report.Current.CallsThisMonth == 0 && report.Current.MessagesThisMonth == 0;
    }
};

} // namespace

TEST_CASE_METHOD(HttpAccountUsageFixture, "The API counts a cleanup as an operation and Close stops it", "[http]")
{
    size_t activeDuringCleanup = 0;
    m_UsageStore->SetExpiredBatches(100);
    m_UsageStore->SetOnDeleteExpiredUsage([&] {
        activeDuringCleanup = m_Api.ActiveCount();
        m_Api.Close();
    });

    drogon::sync_wait(m_Api.CleanUp());

    CHECK(activeDuringCleanup == 1);
    CHECK(m_Api.ActiveCount() == 0);
    CHECK(m_UsageStore->DeleteExpiredCallCount() == 1);
    drogon::sync_wait(m_Api.CleanUp());
    CHECK(m_UsageStore->DeleteExpiredCallCount() == 1);
}

TEST_CASE_METHOD(HttpAccountUsageFixture, "DeleteAccount deletes the usage and plan of a user whose identity is gone", "[http]")
{
    const bool isKey = GENERATE(false, true);
    const bool identityWasGone = GENERATE(false, true);
    CAPTURE(isKey, identityWasGone);
    if (identityWasGone)
    {
        m_Kratos.FailRequests("DELETE", "/admin/identities", 404, "identity not found");
    }
    const std::string bearerToken = CreateCredential(isKey);
    bool deletedBeforeTheMark = false;
    m_TokenStore->SetOnDeletionWrite([&] { deletedBeforeTheMark = m_UsageStore->WasDeleted(m_AliceId); });

    const drogon::HttpResponsePtr response = DeleteAccount(CreateBearerRequest(bearerToken));

    CHECK(response->statusCode() == (identityWasGone ? drogon::k404NotFound : drogon::k200OK));
    CHECK(response->getHeader("X-RateLimit-Limit") == "300");
    CHECK(response->getHeader("X-RateLimit-Remaining") == "299");
    CHECK_FALSE(response->getHeader("X-RateLimit-Reset").empty());
    CHECK_FALSE(deletedBeforeTheMark);
    CHECK(IsGone(Usage(m_AliceId)));
    CHECK(IsUntouched(Usage(m_BobId), 5));
}

TEST_CASE_METHOD(HttpAccountUsageFixture, "DeleteAccount keeps the usage and plan of an account that is kept", "[http]")
{
    const bool isKey = GENERATE(false, true);
    CAPTURE(isKey);
    const std::string bearerToken = CreateCredential(isKey);
    const std::string credential = isKey ? HashUserToken(bearerToken).value() : std::string("session");
    drogon::HttpStatusCode status = drogon::k500InternalServerError;
    SECTION("the devices cannot be read")
    {
        m_Store->SetFindFails(true);
    }
    SECTION("a device cannot be removed")
    {
        SeedDevices(m_AliceId, { "alice-phone" });
        m_Store->SetRemoveFails(true);
    }
    SECTION("the tokens cannot be removed")
    {
        m_TokenStore->SetRemoveAllFails(true);
    }
    SECTION("Kratos fails the deletion")
    {
        m_Kratos.FailRequests("DELETE", "/admin/identities", 503, "deletion unavailable");
        status = drogon::k503ServiceUnavailable;
    }
    SECTION("Kratos gives no usable response")
    {
        m_Kratos.FailRequests("DELETE", "/admin/identities", 0, "");
        status = drogon::k400BadRequest;
    }

    CHECK(DeleteAccount(CreateBearerRequest(bearerToken))->statusCode() == status);

    CHECK_FALSE(m_UsageStore->WasDeleted(m_AliceId));
    CHECK(IsUntouched(Usage(m_AliceId), 6));
    CHECK(m_UsageStore->Recorded(m_AliceId, credential, DELETE_ACCOUNT_TEMPLATE).Calls == 1);
}

TEST_CASE_METHOD(HttpAccountUsageFixture, "DeleteAccount logs a failed deletion of the usage and keeps its answer", "[http]")
{
    const bool identityWasGone = GENERATE(false, true);
    CAPTURE(identityWasGone);
    if (identityWasGone)
    {
        m_Kratos.FailRequests("DELETE", "/admin/identities", 404, "identity not found");
    }
    m_UsageStore->SetDeleteUsageFails(true);
    m_Logger.SetLevel(LogLevel::Error);
    const CapturedErrors errors;

    const drogon::HttpResponsePtr response = DeleteAccountAsAlice();

    CHECK(response->statusCode() == (identityWasGone ? drogon::k404NotFound : drogon::k200OK));
    CHECK(m_TokenStore->IsDeletionCompleted(m_AliceId));
    CHECK(errors.Text().contains("[ERROR]"));
    CHECK(errors.Text().contains(ALICE));
    CHECK_FALSE(errors.Text().contains(ALICE_TOKEN));
}

TEST_CASE_METHOD(HttpAccountUsageFixture, "DeleteAccount deletes the usage even when the completion cannot be recorded", "[http]")
{
    m_TokenStore->SetCompleteDeletionFails(true);

    const drogon::HttpResponsePtr response = DeleteAccountAsAlice();

    CHECK(response->statusCode() == drogon::k200OK);
    CHECK(ParseBody(response)["success"] == true);
    CHECK(m_UsageStore->WasDeleted(m_AliceId));
}

TEST_CASE_METHOD(HttpTokensFixture, "CreateToken gives 409 over the limit of tokens until one is deleted", "[http]")
{
    for (size_t i = 0; i < MAX_TOKENS_PER_USER; ++i)
    {
        REQUIRE(drogon::sync_wait(m_TokenStore->CreateToken(m_AliceId, NewUserToken{ .Name = std::to_string(i) })).has_value());
    }

    const drogon::HttpResponsePtr response = CreateToken(ALICE_TOKEN);

    CHECK(response->statusCode() == drogon::k409Conflict);
    CHECK(ParseBody(response).at("error").get<std::string>().contains("at most 100 tokens"));
    CHECK(RequireTokenIds(ALICE_TOKEN).size() == MAX_TOKENS_PER_USER);
    CHECK(IsSuccess(CreateToken(BOB_TOKEN)));

    REQUIRE(IsSuccess(DeleteToken(ALICE_TOKEN, RequireTokenIds(ALICE_TOKEN).front())));
    CHECK(IsSuccess(CreateToken(ALICE_TOKEN)));
}

TEST_CASE_METHOD(HttpTokensFixture, "CreateToken accepts a name that only another user has", "[http]")
{
    const std::string aliceTokenId = RequireCreatedTokenId(ALICE_TOKEN);
    const std::string bobTokenId = RequireCreatedTokenId(BOB_TOKEN);

    CHECK(aliceTokenId != bobTokenId);
    CHECK(CreateToken(BOB_TOKEN)->statusCode() == drogon::k409Conflict);
}

TEST_CASE_METHOD(HttpTokensFixture, "CreateToken accepts the name of a deleted token", "[http]")
{
    const std::string deleted = RequireCreatedTokenId(ALICE_TOKEN);
    REQUIRE(CreateToken(ALICE_TOKEN)->statusCode() == drogon::k409Conflict);
    REQUIRE(IsSuccess(DeleteToken(ALICE_TOKEN, deleted)));

    const std::string created = RequireCreatedTokenId(ALICE_TOKEN);

    CHECK(created != deleted);
    CHECK(RequireTokenIds(ALICE_TOKEN) == std::vector<std::string>{ created });
}

TEST_CASE_METHOD(HttpTokensFixture, "DeleteToken removes only the named token", "[http]")
{
    const std::string deleted = RequireCreatedTokenId(ALICE_TOKEN);
    const std::string kept = RequireCreatedTokenId(ALICE_TOKEN, OTHER_TOKEN_NAME);

    CHECK(IsSuccess(DeleteToken(ALICE_TOKEN, deleted)));

    CHECK(RequireTokenIds(ALICE_TOKEN) == std::vector<std::string>{ kept });
}

TEST_CASE_METHOD(HttpTokensFixture, "DeleteToken gives 204 without a body", "[http]")
{
    const std::string tokenId = RequireCreatedTokenId(ALICE_TOKEN);

    const drogon::HttpResponsePtr response = DeleteToken(ALICE_TOKEN, tokenId);

    CHECK(response->statusCode() == drogon::k204NoContent);
    CHECK(response->getBody().empty());
}

TEST_CASE_METHOD(HttpTokensFixture, "DeleteToken gives 500 and keeps the token when the store fails", "[http]")
{
    const std::string tokenId = RequireCreatedTokenId(ALICE_TOKEN);
    m_TokenStore->SetRemoveFails(true);

    const drogon::HttpResponsePtr response = DeleteToken(ALICE_TOKEN, tokenId);

    CHECK(response->statusCode() == drogon::k500InternalServerError);
    REQUIRE(HasErrorMessage(response));
    CHECK(ParseBody(response).at("error").get<std::string>().find("Unhandled") == std::string::npos);
    CHECK(RequireTokenIds(ALICE_TOKEN) == std::vector<std::string>{ tokenId });
}

TEST_CASE_METHOD(HttpTokensFixture, "DeleteToken gives 404 for an unknown token id", "[http]")
{
    const drogon::HttpResponsePtr response = DeleteToken(ALICE_TOKEN, UNKNOWN_TOKEN_ID);

    CHECK(response->statusCode() == drogon::k404NotFound);
    CHECK(HasErrorMessage(response));
}

TEST_CASE_METHOD(HttpTokensFixture, "DeleteToken gives 404 for an id that is not a hash without asking the store", "[http]")
{
    for (const std::string& tokenId : { std::string(), std::string(63, 'a'), std::string(65, 'a'), std::string(64, 'A'), std::string(64, 'g'), std::string(64, '\0'), std::string(64, '\xff') })
    {
        CAPTURE(tokenId);
        const drogon::HttpResponsePtr response = DeleteToken(ALICE_TOKEN, tokenId);

        CHECK(response->statusCode() == drogon::k404NotFound);
        CHECK(HasErrorMessage(response));
    }
    CHECK(m_TokenStore->RemoveCallCount() == 0);

    CHECK(DeleteToken(ALICE_TOKEN, std::string(64, 'a'))->statusCode() == drogon::k404NotFound);
    CHECK(m_TokenStore->RemoveCallCount() == 1);
}

TEST_CASE_METHOD(HttpTokensFixture, "A second DeleteToken with the same id gives 404", "[http]")
{
    const std::string tokenId = RequireCreatedTokenId(ALICE_TOKEN);
    REQUIRE(IsSuccess(DeleteToken(ALICE_TOKEN, tokenId)));

    CHECK(DeleteToken(ALICE_TOKEN, tokenId)->statusCode() == drogon::k404NotFound);
}

TEST_CASE_METHOD(HttpTokensFixture, "DeleteToken gives 404 for another user's token and keeps it", "[http]")
{
    const std::string aliceTokenId = RequireCreatedTokenId(ALICE_TOKEN);

    const drogon::HttpResponsePtr response = DeleteToken(BOB_TOKEN, aliceTokenId);

    CHECK(response->statusCode() == drogon::k404NotFound);
    CHECK(HasErrorMessage(response));
    CHECK(RequireTokenIds(ALICE_TOKEN) == std::vector<std::string>{ aliceTokenId });
}

TEST_CASE_METHOD(HttpTokensFixture, "DeleteToken keeps the token when the session is refused or Kratos is unavailable", "[http]")
{
    const std::string tokenId = RequireCreatedTokenId(ALICE_TOKEN);

    CHECK(DeleteToken("unknown-token", tokenId)->statusCode() == drogon::k401Unauthorized);
    m_Kratos.SetUnavailable(true);
    CHECK(DeleteToken(ALICE_TOKEN, tokenId)->statusCode() == drogon::k503ServiceUnavailable);
    m_Kratos.SetUnavailable(false);

    CHECK(RequireTokenIds(ALICE_TOKEN) == std::vector<std::string>{ tokenId });
}

} // namespace QuikPush::Tests

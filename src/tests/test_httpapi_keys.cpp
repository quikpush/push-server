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
#include <pushserver/http/routes.hpp>
#include <pushserver/limits/planlimits.hpp>
#include <pushserver/net/httpclientpool.hpp>
#include <pushserver/options.hpp>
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
#include <tests/support/signingkey.hpp>
#include <trantor/net/EventLoop.h>
#include <trantor/net/EventLoopThreadPool.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <future>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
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
constexpr const char* LEGACY_TOKEN = "legacy-session";
constexpr const char* PHONE = "fcm-token-phone";
constexpr const char* TARGET_TOKEN_NAME = "target"; // the token that DELETE /v1/auth/tokens/{token-id} removes
constexpr const char* SUBSCRIBE_BODY = R"({"device_token":"fcm-token-new","platform":"android"})";
constexpr const char* UNSUBSCRIBE_BODY = R"({"device_token":"fcm-token-phone"})";
constexpr const char* SEND_BODY = R"({"data":{"type":"ping"},"wait":true})";
constexpr const char* BACKGROUND_SEND_BODY = R"({"data":{"type":"ping"},"wait":false})";
constexpr const char* TABLET = "fcm-token-tablet";
constexpr const char* SEND_TEMPLATE = "POST /v1/users/{user-id}/messages";
constexpr const char* CREATE_TOKEN_BODY = R"({"name":"created","permissions":0})";

constexpr size_t MAX_PENDING_SENDS = 2;

enum class Credential : uint8_t
{
    None,
    Session,
    ReadKey,
    WriteKey,
    SendKey,
    KeyWithoutBits,
    ExpiredKey,
    UnknownKey
};

/**
 * @brief What an endpoint should do, written out here so that a wrong route table is noticed.
 */
struct Endpoint
{
    Route Id = Route::ListDevices;
    std::string_view Name;
    std::optional<TokenPermission> Permission = std::nullopt; // empty when it takes sessions only
    drogon::HttpStatusCode Success = drogon::k200OK;
};

constexpr Endpoint LIST_DEVICES{ .Id = Route::ListDevices, .Name = "GET devices", .Permission = TokenPermission::ReadAccount };
constexpr Endpoint SUBSCRIBE{ .Id = Route::Subscribe, .Name = "PUT devices", .Permission = TokenPermission::WriteAccount, .Success = drogon::k204NoContent };
constexpr Endpoint UNSUBSCRIBE{ .Id = Route::Unsubscribe, .Name = "DELETE devices", .Permission = TokenPermission::WriteAccount, .Success = drogon::k204NoContent };
constexpr Endpoint SEND{ .Id = Route::Send, .Name = "POST messages", .Permission = TokenPermission::SendMessages };
constexpr Endpoint GET_TOKENS{ .Id = Route::GetTokens, .Name = "GET tokens", .Permission = TokenPermission::ReadAccount };
constexpr Endpoint CREATE_TOKEN{ .Id = Route::CreateToken, .Name = "POST tokens", .Permission = TokenPermission::WriteAccount, .Success = drogon::k201Created };
constexpr Endpoint DELETE_TOKEN{ .Id = Route::DeleteToken, .Name = "DELETE token", .Permission = TokenPermission::WriteAccount, .Success = drogon::k204NoContent };
constexpr Endpoint GET_USAGE{ .Id = Route::GetUsage, .Name = "GET usage", .Permission = TokenPermission::ReadAccount };
constexpr Endpoint DELETE_ACCOUNT{ .Id = Route::DeleteAccount, .Name = "DELETE account", .Permission = TokenPermission::WriteAccount };
constexpr Endpoint LOGOUT{ .Id = Route::Logout, .Name = "POST logout" };
constexpr Endpoint VALIDATE{ .Id = Route::Validate, .Name = "POST validate" };

/**
 * @brief Everything that a request can change.
 */
struct State
{
    std::vector<std::string> Devices{};
    std::vector<std::string> Tokens{};
    bool HasIdentity = false;
    bool HasSession = false;
    size_t Sends = 0;

    bool operator==(const State&) const = default;
};

/**
 * @brief The handlers on fakes, with a device and a token of Alice's to act on.
 */
class HttpKeysFixture
{
protected:
    HttpKeysFixture()
        : m_AliceId(uuids::uuid::from_string(ALICE).value())
        , m_BobId(uuids::uuid::from_string(BOB).value())
        , m_Transport(std::make_shared<FakeFcmTransport>())
        , m_Store(std::make_shared<FakePushDeviceStore>())
        , m_TokenStore(std::make_shared<FakeTokenStore>())
        , m_UsageStore(std::make_shared<FakeUsageStore>())
        , m_Logger(LogLevel::Fatal)
        , m_Options(CreateOptions())
        , m_Api(CreatePushServer(), API_KEY, MAX_PENDING_SENDS, m_Store, m_TokenStore, m_UsageStore, m_Logger, m_Options)
    {
        m_Kratos.AddSession(ALICE_TOKEN, ALICE);
        m_Store->SeedDevice(m_AliceId, PushDevice{ .DeviceName = "unknown", .DeviceToken = PHONE, .Platform = "android", .LastSeen = std::chrono::system_clock::now() });
        static_cast<void>(CreateKey(m_AliceId, TARGET_TOKEN_NAME, 0));
    }

    [[nodiscard]] std::string CreateKey(const uuids::uuid& owner, const std::string& name, uint16_t permissions, std::optional<std::chrono::system_clock::time_point> expiresAt = std::nullopt)
    {
        const std::expected<std::string, TokenCreateError> key = drogon::sync_wait(m_TokenStore->CreateToken(owner, NewUserToken{ .Name = name, .ExpiresAt = expiresAt, .Permissions = permissions }));
        REQUIRE(key.has_value());
        return *key;
    }

    [[nodiscard]] std::string CreateKey(TokenPermission permission)
    {
        return CreateKey(m_AliceId, "caller", std::to_underlying(permission));
    }

    /**
     * @brief The bearer token of a credential; empty for none.
     */
    [[nodiscard]] std::string CreateCredential(Credential credential)
    {
        switch (credential)
        {
        case Credential::None:
            break;
        case Credential::Session:
            return ALICE_TOKEN;
        case Credential::ReadKey:
            return CreateKey(TokenPermission::ReadAccount);
        case Credential::WriteKey:
            return CreateKey(TokenPermission::WriteAccount);
        case Credential::SendKey:
            return CreateKey(TokenPermission::SendMessages);
        case Credential::KeyWithoutBits:
            return CreateKey(m_AliceId, "caller", 0);
        case Credential::ExpiredKey:
            return CreateKey(m_AliceId, "caller", DEFINED_TOKEN_PERMISSIONS, std::chrono::system_clock::now() - std::chrono::hours(1));
        case Credential::UnknownKey:
            return GenerateUserToken().value();
        }

        return {};
    }

    [[nodiscard]] static drogon::HttpRequestPtr CreateRequest(const std::string& body, const std::string& bearerToken)
    {
        drogon::HttpRequestPtr request = drogon::HttpRequest::newHttpRequest();
        request->setBody(body);
        if (!bearerToken.empty())
        {
            request->addHeader("Authorization", "Bearer " + bearerToken);
        }
        return request;
    }

    [[nodiscard]] drogon::HttpResponsePtr Call(Route route, const std::string& bearerToken, const std::optional<std::string>& body = std::nullopt, const std::string& userId = ALICE)
    {
        switch (route)
        {
        case Route::ListDevices:
            return drogon::sync_wait(m_Api.ListDevices(CreateRequest(body.value_or(""), bearerToken)));
        case Route::Subscribe:
            return drogon::sync_wait(m_Api.Subscribe(CreateRequest(body.value_or(SUBSCRIBE_BODY), bearerToken)));
        case Route::Unsubscribe:
            return drogon::sync_wait(m_Api.Unsubscribe(CreateRequest(body.value_or(UNSUBSCRIBE_BODY), bearerToken)));
        case Route::Send:
            return drogon::sync_wait(m_Api.Send(CreateRequest(body.value_or(SEND_BODY), bearerToken), userId));
        case Route::GetTokens:
            return drogon::sync_wait(m_Api.GetTokens(CreateRequest(body.value_or(""), bearerToken)));
        case Route::CreateToken:
            return drogon::sync_wait(m_Api.CreateToken(CreateRequest(body.value_or(CREATE_TOKEN_BODY), bearerToken)));
        case Route::DeleteToken:
            return drogon::sync_wait(m_Api.DeleteToken(CreateRequest(body.value_or(""), bearerToken), TargetTokenId()));
        case Route::GetUsage:
            return CallUsage(bearerToken, "hour");
        case Route::DeleteAccount:
            return drogon::sync_wait(m_Api.DeleteAccount(CreateRequest(body.value_or(""), bearerToken)));
        case Route::Logout:
            return drogon::sync_wait(m_Api.Logout(CreateRequest(body.value_or(""), bearerToken)));
        case Route::Validate:
            return drogon::sync_wait(m_Api.Validate(CreateRequest(body.value_or(""), bearerToken)));
        }

        return nullptr;
    }

    [[nodiscard]] drogon::HttpResponsePtr CallUsage(const std::string& bearerToken, const std::optional<std::string>& granularity)
    {
        const drogon::HttpRequestPtr request = CreateRequest("", bearerToken);
        if (granularity.has_value())
        {
            request->setParameter("granularity", *granularity);
        }
        return drogon::sync_wait(m_Api.GetUsage(request));
    }

    [[nodiscard]] static std::string Header(const drogon::HttpResponsePtr& response, const std::string& name)
    {
        return response->getHeader(name);
    }

    [[nodiscard]] static bool HasCallHeaders(const drogon::HttpResponsePtr& response)
    {
        return !Header(response, "X-RateLimit-Limit").empty() && !Header(response, "X-RateLimit-Remaining").empty() && !Header(response, "X-RateLimit-Reset").empty();
    }

    [[nodiscard]] static bool HasNoLimitHeaders(const drogon::HttpResponsePtr& response)
    {
        return Header(response, "X-RateLimit-Limit").empty() && Header(response, "X-RateLimit-Remaining").empty() && Header(response, "X-RateLimit-Reset").empty() && Header(response, "Retry-After").empty();
    }

    /**
     * @brief How many calls of Alice's were counted, with all credentials and routes together.
     */
    [[nodiscard]] int64_t CountedCalls()
    {
        return drogon::sync_wait(m_UsageStore->FindUsage(m_AliceId, UsageGranularity::Hour)).value().Current.CallsThisMonth;
    }

    /**
     * @brief How many messages of Alice's were counted, with all credentials together.
     */
    [[nodiscard]] int64_t CountedMessages()
    {
        return drogon::sync_wait(m_UsageStore->FindUsage(m_AliceId, UsageGranularity::Hour)).value().Current.MessagesThisMonth;
    }

    [[nodiscard]] drogon::HttpResponsePtr SendPush(const std::string& bearerToken, bool wait)
    {
        return Call(Route::Send, bearerToken, wait ? SEND_BODY : BACKGROUND_SEND_BODY);
    }

    [[nodiscard]] std::vector<UserToken> Tokens()
    {
        return drogon::sync_wait(m_TokenStore->FindTokens(m_AliceId)).value();
    }

    /**
     * @brief The id of the seeded token; empty once it is gone.
     */
    [[nodiscard]] std::string TargetTokenId()
    {
        for (const UserToken& token : Tokens())
        {
            if (token.Name == TARGET_TOKEN_NAME)
            {
                return token.TokenHash;
            }
        }

        return {};
    }

    [[nodiscard]] State ReadState()
    {
        State state{ .HasIdentity = m_Kratos.HasIdentity(ALICE), .HasSession = m_Kratos.HasSession(ALICE_TOKEN), .Sends = m_Transport->GetSends().size() };
        const std::vector<PushDevice> devices = drogon::sync_wait(m_Store->FindDevices(m_AliceId)).value();
        for (const PushDevice& device : devices)
        {
            state.Devices.push_back(device.DeviceToken);
        }

        for (const UserToken& token : Tokens())
        {
            state.Tokens.push_back(token.TokenHash);
        }

        return state;
    }

    [[nodiscard]] bool IsAnyKeyUsed()
    {
        return std::ranges::any_of(Tokens(), [](const UserToken& token) { return token.LastUsed.has_value(); });
    }

    [[nodiscard]] bool HasSessionCheck() const
    {
        const std::vector<RecordedKratosRequest> requests = m_Kratos.GetRequests();
        return std::ranges::any_of(requests, [](const RecordedKratosRequest& request) { return request.Path.starts_with("/sessions/whoami"); });
    }

    [[nodiscard]] static std::string ErrorText(const drogon::HttpResponsePtr& response)
    {
        const nlohmann::json body = nlohmann::json::parse(response->getBody(), nullptr, false);
        return body.is_object() ? body.value("error", "") : std::string();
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

private:
    [[nodiscard]] Options CreateOptions() const
    {
        Options options;
        options.Kratos.PublicUrl = m_Kratos.Url();
        options.Kratos.AdminUrl = m_Kratos.Url();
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

drogon::HttpStatusCode ExpectedStatus(const Endpoint& endpoint, Credential credential)
{
    switch (credential)
    {
    case Credential::Session:
        return endpoint.Success;
    case Credential::None:
    case Credential::ExpiredKey:
    case Credential::UnknownKey:
        return drogon::k401Unauthorized;
    case Credential::ReadKey:
    case Credential::WriteKey:
    case Credential::SendKey:
    case Credential::KeyWithoutBits:
        break;
    }

    if (!endpoint.Permission.has_value())
    {
        return drogon::k401Unauthorized;
    }

    const bool hasBit = (credential == Credential::ReadKey && endpoint.Permission == TokenPermission::ReadAccount) || (credential == Credential::WriteKey && endpoint.Permission == TokenPermission::WriteAccount) || (credential == Credential::SendKey && endpoint.Permission == TokenPermission::SendMessages);
    return hasBit ? endpoint.Success : drogon::k403Forbidden;
}

/**
 * @brief The 401 text of an endpoint, as the OpenAPI files quote it.
 */
std::string_view ExpectedUnauthorizedText(const Endpoint& endpoint, Credential credential)
{
    if (credential == Credential::None)
    {
        if (!endpoint.Permission.has_value())
        {
            return "a valid session token is required";
        }

        const bool isDeviceRoute = endpoint.Id == Route::ListDevices || endpoint.Id == Route::Subscribe || endpoint.Id == Route::Unsubscribe;
        return isDeviceRoute ? "a session token or an API key is required" : "a valid session token or API key is required";
    }

    return endpoint.Permission.has_value() ? "the API key is not valid" : "an API key cannot be used here; a session token is required";
}

} // namespace

TEST_CASE_METHOD(HttpKeysFixture, "Every authenticated endpoint takes exactly the credentials that may use it", "[http]")
{
    const Endpoint endpoint = GENERATE(LIST_DEVICES, SUBSCRIBE, UNSUBSCRIBE, SEND, GET_TOKENS, CREATE_TOKEN, DELETE_TOKEN, GET_USAGE, DELETE_ACCOUNT, LOGOUT, VALIDATE);
    const Credential credential = GENERATE(Credential::None, Credential::Session, Credential::ReadKey, Credential::WriteKey, Credential::SendKey, Credential::KeyWithoutBits, Credential::ExpiredKey, Credential::UnknownKey);
    CAPTURE(endpoint.Name, static_cast<int>(credential));
    const std::string bearerToken = CreateCredential(credential);
    const State before = ReadState();

    const drogon::HttpResponsePtr response = Call(endpoint.Id, bearerToken);

    REQUIRE(response->getStatusCode() == ExpectedStatus(endpoint, credential));
    if (response->getStatusCode() == drogon::k401Unauthorized)
    {
        CHECK(response->getHeader("WWW-Authenticate") == "Bearer");
        CHECK(ErrorText(response) == ExpectedUnauthorizedText(endpoint, credential));
        CHECK(ReadState() == before);
    }
    else if (response->getStatusCode() == drogon::k403Forbidden)
    {
        CHECK(ErrorText(response) == "the API key lacks the " + std::string(PermissionName(endpoint.Permission.value())) + " permission");
        CHECK(ReadState() == before);
    }

    if (IsUserToken(bearerToken))
    {
        CHECK_FALSE(HasSessionCheck());
    }

    if (!endpoint.Permission.has_value())
    {
        CHECK_FALSE(IsAnyKeyUsed());
    }
}

TEST_CASE_METHOD(HttpKeysFixture, "A key gets 503 and nothing changes when the token store fails", "[http]")
{
    const Endpoint endpoint = GENERATE(LIST_DEVICES, SUBSCRIBE, UNSUBSCRIBE, SEND, GET_TOKENS, CREATE_TOKEN, DELETE_TOKEN, GET_USAGE, DELETE_ACCOUNT);
    CAPTURE(endpoint.Name);
    const std::string key = CreateKey(m_AliceId, "caller", DEFINED_TOKEN_PERMISSIONS);
    const State before = ReadState();
    m_TokenStore->SetValidateFails(true);

    const drogon::HttpResponsePtr response = Call(endpoint.Id, key);

    CHECK(response->getStatusCode() == drogon::k503ServiceUnavailable);
    CHECK(ErrorText(response) == "the API key could not be checked; try again later");
    CHECK(ReadState() == before);
    CHECK_FALSE(HasSessionCheck());
}

TEST_CASE_METHOD(HttpKeysFixture, "A key cannot send to another user", "[http]")
{
    const std::string key = CreateKey(m_BobId, "caller", DEFINED_TOKEN_PERMISSIONS);
    const std::string userId = GENERATE(as<std::string>{}, ALICE, "", "not-a-uuid");
    CAPTURE(userId);

    const drogon::HttpResponsePtr response = Call(Route::Send, key, std::nullopt, userId);

    CHECK(response->getStatusCode() == drogon::k401Unauthorized);
    CHECK(ErrorText(response) == "the API key does not belong to userId");
    CHECK(m_Transport->GetSends().empty());
}

TEST_CASE_METHOD(HttpKeysFixture, "A session cannot send with an empty user id in the path", "[http]")
{
    CHECK(Call(Route::Send, ALICE_TOKEN, std::nullopt, "")->getStatusCode() == drogon::k401Unauthorized);
    CHECK(m_Transport->GetSends().empty());
}

TEST_CASE_METHOD(HttpKeysFixture, "A key sends when the user id in the path is in uppercase", "[http]")
{
    const std::string key = CreateKey(TokenPermission::SendMessages);

    CHECK(Call(Route::Send, key, std::nullopt, "3D10043A-7658-4EAC-AED6-F72FD0067F4B")->getStatusCode() == drogon::k200OK);
    CHECK(m_Transport->GetSends().size() == 1);
}

TEST_CASE_METHOD(HttpKeysFixture, "A key in the body's session_token is refused without being looked up or forwarded", "[http]")
{
    const Endpoint endpoint = GENERATE(SUBSCRIBE, UNSUBSCRIBE);
    CAPTURE(endpoint.Name);
    const std::string key = CreateKey(m_AliceId, "caller", DEFINED_TOKEN_PERMISSIONS);
    const nlohmann::json body = { { "device_token", PHONE }, { "platform", "android" }, { "session_token", key } };
    const State before = ReadState();

    const drogon::HttpResponsePtr response = Call(endpoint.Id, "", body.dump());

    CHECK(response->getStatusCode() == drogon::k401Unauthorized);
    CHECK(response->getHeader("WWW-Authenticate") == "Bearer");
    CHECK(ErrorText(response) == "an API key must be sent in the Authorization header, not as session_token");
    CHECK(ReadState() == before);
    CHECK(m_Kratos.GetRequests().empty());
    CHECK_FALSE(IsAnyKeyUsed());
}

TEST_CASE_METHOD(HttpKeysFixture, "A key in the header wins over the body's session_token", "[http]")
{
    const std::string key = CreateKey(TokenPermission::WriteAccount);

    CHECK(Call(Route::Unsubscribe, key, R"({"device_token":"fcm-token-phone","session_token":"unknown-session"})")->getStatusCode() == drogon::k204NoContent);
    CHECK_FALSE(HasSessionCheck());
}

TEST_CASE_METHOD(HttpKeysFixture, "The permission is checked before the body", "[http]")
{
    const Endpoint endpoint = GENERATE(SUBSCRIBE, UNSUBSCRIBE, SEND, CREATE_TOKEN);
    CAPTURE(endpoint.Name);
    const std::string lacking = CreateKey(m_AliceId, "lacking", 0);
    const std::string permitted = CreateKey(m_AliceId, "permitted", DEFINED_TOKEN_PERMISSIONS);

    CHECK(Call(endpoint.Id, lacking, "not json")->getStatusCode() == drogon::k403Forbidden);
    CHECK(Call(endpoint.Id, permitted, "not json")->getStatusCode() == drogon::k400BadRequest);
}

TEST_CASE_METHOD(HttpKeysFixture, "A send checks the permission, then the owner, then the body", "[http]")
{
    const std::string lacking = CreateKey(m_BobId, "lacking", 0);
    const std::string permitted = CreateKey(m_BobId, "permitted", DEFINED_TOKEN_PERMISSIONS);

    CHECK(Call(Route::Send, lacking, "not json", ALICE)->getStatusCode() == drogon::k403Forbidden);
    CHECK(Call(Route::Send, permitted, "not json", ALICE)->getStatusCode() == drogon::k401Unauthorized);
    CHECK(Call(Route::Send, permitted, "not json", BOB)->getStatusCode() == drogon::k400BadRequest);
}

TEST_CASE_METHOD(HttpKeysFixture, "A key reads and changes only its own user's devices and tokens", "[http]")
{
    const std::string key = CreateKey(m_BobId, "caller", DEFINED_TOKEN_PERMISSIONS);
    const State before = ReadState();

    REQUIRE(Call(Route::Subscribe, key)->getStatusCode() == drogon::k204NoContent);
    REQUIRE(Call(Route::CreateToken, key)->getStatusCode() == drogon::k201Created);
    const drogon::HttpResponsePtr devices = Call(Route::ListDevices, key);
    const drogon::HttpResponsePtr tokens = Call(Route::GetTokens, key);

    REQUIRE(devices->getStatusCode() == drogon::k200OK);
    const nlohmann::json deviceList = nlohmann::json::parse(devices->getBody()).at("devices");
    REQUIRE(deviceList.size() == 1);
    CHECK(deviceList.at(0).at("token") == "fcm-token-new");

    REQUIRE(tokens->getStatusCode() == drogon::k200OK);
    const nlohmann::json tokenList = nlohmann::json::parse(tokens->getBody()).at("tokens");
    REQUIRE(tokenList.size() == 2);
    CHECK(tokenList.at(0).at("name") == "caller");
    CHECK(tokenList.at(1).at("name") == "created");

    CHECK(m_Store->FindDevice(m_BobId, "fcm-token-new").has_value());
    CHECK(ReadState() == before);
}

TEST_CASE_METHOD(HttpKeysFixture, "A device request with a header token is authenticated before the body is read", "[http]")
{
    const Endpoint endpoint = GENERATE(SUBSCRIBE, UNSUBSCRIBE);
    CAPTURE(endpoint.Name);

    CHECK(Call(endpoint.Id, "unknown-session", "not json")->getStatusCode() == drogon::k401Unauthorized);
    CHECK(Call(endpoint.Id, GenerateUserToken().value(), "not json")->getStatusCode() == drogon::k401Unauthorized);
}

TEST_CASE_METHOD(HttpKeysFixture, "A WriteAccount key creates a key with permissions that it lacks", "[http]")
{
    const std::string key = CreateKey(TokenPermission::WriteAccount);
    const nlohmann::json body = { { "name", "all" }, { "permissions", DEFINED_TOKEN_PERMISSIONS } };

    const drogon::HttpResponsePtr response = Call(Route::CreateToken, key, body.dump());

    REQUIRE(response->getStatusCode() == drogon::k201Created);
    const std::string created = nlohmann::json::parse(response->getBody()).at("token").get<std::string>();
    CHECK(Call(Route::Send, created)->getStatusCode() == drogon::k200OK);
}

TEST_CASE_METHOD(HttpKeysFixture, "A WriteAccount key deletes its user's account", "[http]")
{
    const std::string key = CreateKey(TokenPermission::WriteAccount);

    const drogon::HttpResponsePtr response = Call(Route::DeleteAccount, key);

    REQUIRE(response->getStatusCode() == drogon::k200OK);
    CHECK(nlohmann::json::parse(response->getBody()).at("identity_id") == ALICE);
    CHECK_FALSE(m_Kratos.HasIdentity(ALICE));
    CHECK(Tokens().empty());
    CHECK_FALSE(m_Store->FindDevice(m_AliceId, PHONE).has_value());
    CHECK(m_TokenStore->IsDeletionCompleted(m_AliceId));
}

TEST_CASE_METHOD(HttpKeysFixture, "A session whose identity id is not a UUID gets 500 where no 400 is documented", "[http]")
{
    const Endpoint endpoint = GENERATE(SEND, GET_USAGE, LOGOUT, VALIDATE);
    CAPTURE(endpoint.Name);
    m_Kratos.AddSession(LEGACY_TOKEN, "not-a-uuid");

    const drogon::HttpResponsePtr response = Call(endpoint.Id, LEGACY_TOKEN, std::nullopt, "not-a-uuid");

    CHECK(response->getStatusCode() == drogon::k500InternalServerError);
    CHECK(m_Kratos.HasSession(LEGACY_TOKEN));
}

TEST_CASE_METHOD(HttpKeysFixture, "DeleteAccount after Close answers 503 before it authenticates", "[http]")
{
    m_Api.Close();

    CHECK(Call(Route::DeleteAccount, "")->getStatusCode() == drogon::k503ServiceUnavailable);
    CHECK(m_Kratos.GetRequests().empty());
}

namespace
{

/**
 * @brief The route template that a call is counted under, written out so that a wrong route table is noticed.
 */
std::string ExpectedTemplate(Route route)
{
    switch (route)
    {
    case Route::ListDevices:
        return "GET /v1/devices";
    case Route::Subscribe:
        return "PUT /v1/devices";
    case Route::Unsubscribe:
        return "DELETE /v1/devices";
    case Route::Send:
        return "POST /v1/users/{user-id}/messages";
    case Route::GetTokens:
        return "GET /v1/auth/tokens";
    case Route::CreateToken:
        return "POST /v1/auth/tokens";
    case Route::DeleteToken:
        return "DELETE /v1/auth/tokens/{token-id}";
    case Route::GetUsage:
        return "GET /v1/users/me/usage";
    case Route::DeleteAccount:
        return "DELETE /v1/users/me";
    case Route::Logout:
        return "POST /v1/auth/logout";
    case Route::Validate:
        return "POST /v1/auth/validate";
    }

    return {};
}

/**
 * @brief The routes that a credential can use: every route for a session, those that take keys for a key.
 */
bool TakesCredential(const Endpoint& endpoint, bool isKey)
{
    return !isKey || endpoint.Permission.has_value();
}

} // namespace

TEST_CASE_METHOD(HttpKeysFixture, "Every authenticated endpoint answers 429 at the per-minute limit and does nothing", "[http]")
{
    const Endpoint endpoint = GENERATE(LIST_DEVICES, SUBSCRIBE, UNSUBSCRIBE, SEND, GET_TOKENS, CREATE_TOKEN, DELETE_TOKEN, GET_USAGE, DELETE_ACCOUNT, LOGOUT, VALIDATE);
    const bool isKey = GENERATE(false, true);
    if (!TakesCredential(endpoint, isKey))
    {
        return;
    }
    CAPTURE(endpoint.Name, isKey);
    const std::string bearerToken = isKey ? CreateKey(m_AliceId, "caller", DEFINED_TOKEN_PERMISSIONS) : std::string(ALICE_TOKEN);
    m_UsageStore->SetCounters(m_AliceId, FakeUsageCounters{ .MinuteCalls = FREE_LIMITS.CallsPerMinute });
    const State before = ReadState();

    const drogon::HttpResponsePtr response = Call(endpoint.Id, bearerToken);

    REQUIRE(response->getStatusCode() == drogon::k429TooManyRequests);
    CHECK(nlohmann::json::parse(response->getBody()) == nlohmann::json{ { "error", "too many API calls this minute" }, { "limit", "calls_per_minute" } });
    CHECK(Header(response, "X-RateLimit-Limit") == "60");
    CHECK(Header(response, "X-RateLimit-Remaining") == "0");
    CHECK(Header(response, "X-RateLimit-Reset") == std::to_string(FAKE_RESETS_IN.count()));
    CHECK(Header(response, "Retry-After") == std::to_string(FAKE_RESETS_IN.count()));
    CHECK(ReadState() == before);
    CHECK(CountedCalls() == 0);
}

TEST_CASE_METHOD(HttpKeysFixture, "The monthly call quota refuses nothing by default, and the calls are still counted", "[http]")
{
    const Endpoint endpoint = GENERATE(LIST_DEVICES, SUBSCRIBE, UNSUBSCRIBE, SEND, GET_TOKENS, CREATE_TOKEN, DELETE_TOKEN, GET_USAGE, DELETE_ACCOUNT, LOGOUT, VALIDATE);
    CAPTURE(endpoint.Name);
    // Deleting the account would otherwise take the count with it
    m_UsageStore->SetDeleteUsageFails(true);
    m_UsageStore->SetCounters(m_AliceId, FakeUsageCounters{ .MonthCalls = FREE_LIMITS.CallsPerMonth });

    const drogon::HttpResponsePtr response = Call(endpoint.Id, ALICE_TOKEN);

    CHECK(response->getStatusCode() == endpoint.Success);
    CHECK(HasCallHeaders(response));
    CHECK(Header(response, "Retry-After").empty());
    CHECK(CountedCalls() == FREE_LIMITS.CallsPerMonth + 1);
}

TEST_CASE_METHOD(HttpKeysFixture, "The message limits refuse a send when the monthly call quota is not enforced", "[http]")
{
    m_UsageStore->SetCounters(m_AliceId, FakeUsageCounters{ .MonthCalls = FREE_LIMITS.CallsPerMonth, .MonthMessages = FREE_LIMITS.MessagesPerMonth });

    const drogon::HttpResponsePtr response = Call(Route::Send, ALICE_TOKEN);

    REQUIRE(response->getStatusCode() == drogon::k429TooManyRequests);
    CHECK(nlohmann::json::parse(response->getBody()).at("limit") == "messages_per_month");
    CHECK(m_Transport->GetSends().empty());
}

TEST_CASE_METHOD(HttpKeysFixture, "The monthly call quota refuses only the send when it is enforced, and the other calls are still counted", "[http]")
{
    m_Options.Server.EnforceMonthlyCalls = true;
    const Endpoint endpoint = GENERATE(LIST_DEVICES, SUBSCRIBE, UNSUBSCRIBE, SEND, GET_TOKENS, CREATE_TOKEN, DELETE_TOKEN, GET_USAGE, DELETE_ACCOUNT, LOGOUT, VALIDATE);
    CAPTURE(endpoint.Name);
    // Deleting the account would otherwise take the count with it
    m_UsageStore->SetDeleteUsageFails(true);
    m_UsageStore->SetCounters(m_AliceId, FakeUsageCounters{ .MonthCalls = FREE_LIMITS.CallsPerMonth });
    const State before = ReadState();

    const drogon::HttpResponsePtr response = Call(endpoint.Id, ALICE_TOKEN);

    CHECK(HasCallHeaders(response));
    if (endpoint.Id == Route::Send)
    {
        REQUIRE(response->getStatusCode() == drogon::k429TooManyRequests);
        CHECK(nlohmann::json::parse(response->getBody()) == nlohmann::json{ { "error", "the monthly quota of API calls is used up" }, { "limit", "calls_per_month" } });
        CHECK(Header(response, "Retry-After") == std::to_string(FAKE_RETRY_AFTER.count()));
        CHECK(ReadState() == before);
        CHECK(CountedCalls() == FREE_LIMITS.CallsPerMonth);
    }
    else
    {
        CHECK(response->getStatusCode() == endpoint.Success);
        CHECK(Header(response, "Retry-After").empty());
        CHECK(CountedCalls() == FREE_LIMITS.CallsPerMonth + 1);
    }
}

TEST_CASE_METHOD(HttpKeysFixture, "A call is counted under its route template and its credential", "[http]")
{
    const Endpoint endpoint = GENERATE(LIST_DEVICES, SUBSCRIBE, UNSUBSCRIBE, SEND, GET_TOKENS, CREATE_TOKEN, DELETE_TOKEN, GET_USAGE, DELETE_ACCOUNT, LOGOUT, VALIDATE);
    const bool isKey = GENERATE(false, true);
    if (!TakesCredential(endpoint, isKey))
    {
        return;
    }
    CAPTURE(endpoint.Name, isKey);
    const std::string bearerToken = isKey ? CreateKey(m_AliceId, "caller", DEFINED_TOKEN_PERMISSIONS) : std::string(ALICE_TOKEN);
    const std::string credential = isKey ? HashUserToken(bearerToken).value() : std::string("session");
    // Deleting the account would otherwise take the record with it
    m_UsageStore->SetDeleteUsageFails(true);

    const drogon::HttpResponsePtr response = Call(endpoint.Id, bearerToken);

    CHECK(response->getStatusCode() == endpoint.Success);
    CHECK(Header(response, "X-RateLimit-Remaining") == "59");
    CHECK(m_UsageStore->Recorded(m_AliceId, credential, ExpectedTemplate(endpoint.Id)).Calls == 1);
    CHECK(CountedCalls() == 1);
}

TEST_CASE_METHOD(HttpKeysFixture, "A call that is refused after authentication is counted and has the headers", "[http]")
{
    drogon::HttpResponsePtr response;
    drogon::HttpStatusCode status = drogon::k200OK;
    Route route = Route::Send;
    std::string credential = "session";
    SECTION("an invalid body")
    {
        status = drogon::k400BadRequest;
        response = Call(route, ALICE_TOKEN, "not json");
    }
    SECTION("an invalid body of a device request")
    {
        status = drogon::k400BadRequest;
        route = Route::Subscribe;
        response = Call(route, ALICE_TOKEN, "not json");
    }
    SECTION("a missing permission")
    {
        status = drogon::k403Forbidden;
        route = Route::ListDevices;
        const std::string key = CreateKey(m_AliceId, "caller", 0);
        credential = HashUserToken(key).value();
        response = Call(route, key);
    }
    SECTION("another user id in the path")
    {
        status = drogon::k401Unauthorized;
        response = Call(route, ALICE_TOKEN, std::nullopt, BOB);
    }
    SECTION("an unknown token id")
    {
        status = drogon::k404NotFound;
        route = Route::DeleteToken;
        response = drogon::sync_wait(m_Api.DeleteToken(CreateRequest("", ALICE_TOKEN), "unknown"));
    }
    SECTION("a taken token name")
    {
        status = drogon::k409Conflict;
        route = Route::CreateToken;
        response = Call(route, ALICE_TOKEN, R"({"name":"target","permissions":0})");
    }
    SECTION("a failed store lookup")
    {
        status = drogon::k500InternalServerError;
        route = Route::ListDevices;
        m_Store->SetFindFails(true);
        response = Call(route, ALICE_TOKEN);
    }
    SECTION("an unknown granularity")
    {
        status = drogon::k400BadRequest;
        route = Route::GetUsage;
        response = CallUsage(ALICE_TOKEN, "week");
    }
    SECTION("a failed usage read")
    {
        status = drogon::k500InternalServerError;
        route = Route::GetUsage;
        m_UsageStore->SetFindUsageFails(true);
        response = Call(route, ALICE_TOKEN);
    }

    CHECK(response->getStatusCode() == status);
    CHECK(Header(response, "X-RateLimit-Limit") == "60");
    CHECK(Header(response, "X-RateLimit-Remaining") == "59");
    CHECK(Header(response, "X-RateLimit-Reset") == std::to_string(FAKE_RESETS_IN.count()));
    CHECK(Header(response, "Retry-After").empty());
    CHECK(m_UsageStore->Recorded(m_AliceId, credential, ExpectedTemplate(route)).Calls == 1);
}

TEST_CASE_METHOD(HttpKeysFixture, "A send in the background has the headers", "[http]")
{
    const drogon::HttpResponsePtr response = Call(Route::Send, ALICE_TOKEN, R"({"data":{"type":"ping"}})");

    CHECK(response->getStatusCode() == drogon::k202Accepted);
    CHECK(Header(response, "X-RateLimit-Remaining") == "59");
}

TEST_CASE_METHOD(HttpKeysFixture, "A request that fails authentication is not counted and has no headers", "[http]")
{
    const Endpoint endpoint = GENERATE(LIST_DEVICES, SUBSCRIBE, UNSUBSCRIBE, SEND, GET_TOKENS, CREATE_TOKEN, DELETE_TOKEN, GET_USAGE, DELETE_ACCOUNT, LOGOUT, VALIDATE);
    const Credential credential = GENERATE(Credential::None, Credential::ExpiredKey, Credential::UnknownKey);
    CAPTURE(endpoint.Name, static_cast<int>(credential));

    const drogon::HttpResponsePtr response = Call(endpoint.Id, CreateCredential(credential));

    CHECK(response->getStatusCode() == drogon::k401Unauthorized);
    CHECK(HasNoLimitHeaders(response));
    CHECK(CountedCalls() == 0);
}

TEST_CASE_METHOD(HttpKeysFixture, "A request that cannot be authenticated has no headers", "[http]")
{
    const Endpoint endpoint = GENERATE(LIST_DEVICES, SUBSCRIBE, UNSUBSCRIBE, SEND, GET_TOKENS, CREATE_TOKEN, DELETE_TOKEN, GET_USAGE, DELETE_ACCOUNT, LOGOUT, VALIDATE);
    CAPTURE(endpoint.Name);
    m_Kratos.SetUnavailable(true);

    const drogon::HttpResponsePtr response = Call(endpoint.Id, ALICE_TOKEN);

    CHECK(response->getStatusCode() == drogon::k503ServiceUnavailable);
    CHECK(HasNoLimitHeaders(response));
    CHECK(CountedCalls() == 0);
}

TEST_CASE_METHOD(HttpKeysFixture, "Every authenticated endpoint answers 503 and does nothing when the call cannot be counted", "[http]")
{
    const Endpoint endpoint = GENERATE(LIST_DEVICES, SUBSCRIBE, UNSUBSCRIBE, SEND, GET_TOKENS, CREATE_TOKEN, DELETE_TOKEN, GET_USAGE, DELETE_ACCOUNT, LOGOUT, VALIDATE);
    const bool isKey = GENERATE(false, true);
    if (!TakesCredential(endpoint, isKey))
    {
        return;
    }
    CAPTURE(endpoint.Name, isKey);
    const std::string bearerToken = isKey ? CreateKey(m_AliceId, "caller", DEFINED_TOKEN_PERMISSIONS) : std::string(ALICE_TOKEN);
    m_UsageStore->SetCountCallFails(true);
    const State before = ReadState();

    const drogon::HttpResponsePtr response = Call(endpoint.Id, bearerToken);

    CHECK(response->getStatusCode() == drogon::k503ServiceUnavailable);
    CHECK(ErrorText(response) == "the limits could not be checked; try again later");
    CHECK(HasNoLimitHeaders(response));
    CHECK(ReadState() == before);
    CHECK(m_Api.ActiveCount() == 0);
}

TEST_CASE_METHOD(HttpKeysFixture, "A request goes on in its own event loop after the usage store answered", "[http]")
{
    // Otherwise a slow call to Kratos, or writing out a long history, would block the thread that counts everyone's
    // requests. Neither route does anything after its last call to the store that could change the thread again.
    const bool isUsage = GENERATE(false, true);
    CAPTURE(isUsage);
    trantor::EventLoopThreadPool loops(2, "TestLoops");
    loops.start();
    trantor::EventLoop* const requestLoop = loops.getNextLoop();
    trantor::EventLoop* const storeLoop = loops.getNextLoop();
    REQUIRE(requestLoop != storeLoop);
    m_UsageStore->SetResumeLoop(storeLoop);
    drogon::HttpResponsePtr response;
    std::promise<trantor::EventLoop*> resumed;

    requestLoop->queueInLoop([&] {
        drogon::async_run([&]() -> drogon::Task<void> {
            const drogon::HttpRequestPtr request = CreateRequest("", ALICE_TOKEN);
            request->setParameter("granularity", "hour");
            response = co_await (isUsage ? m_Api.GetUsage(request) : m_Api.Validate(request));
            resumed.set_value(trantor::EventLoop::getEventLoopOfCurrentThread());
        });
    });

    CHECK(resumed.get_future().get() == requestLoop);
    CHECK(response->getStatusCode() == drogon::k200OK);
}

TEST_CASE_METHOD(HttpKeysFixture, "The session and the keys of a user share the per-minute limit", "[http]")
{
    const std::string first = CreateKey(m_AliceId, "first", DEFINED_TOKEN_PERMISSIONS);
    const std::string second = CreateKey(m_AliceId, "second", DEFINED_TOKEN_PERMISSIONS);
    const std::string other = CreateKey(m_BobId, "other", DEFINED_TOKEN_PERMISSIONS);
    m_UsageStore->SetCounters(m_AliceId, FakeUsageCounters{ .MinuteCalls = FREE_LIMITS.CallsPerMinute - 3 });

    CHECK(Header(Call(Route::ListDevices, ALICE_TOKEN), "X-RateLimit-Remaining") == "2");
    CHECK(Header(Call(Route::ListDevices, first), "X-RateLimit-Remaining") == "1");
    CHECK(Header(Call(Route::ListDevices, second), "X-RateLimit-Remaining") == "0");

    for (const std::string& bearerToken : { std::string(ALICE_TOKEN), first, second })
    {
        CHECK(Call(Route::ListDevices, bearerToken)->getStatusCode() == drogon::k429TooManyRequests);
    }
    CHECK(Call(Route::ListDevices, other)->getStatusCode() == drogon::k200OK);
}

TEST_CASE_METHOD(HttpKeysFixture, "The headers follow the user's plan and Remaining is never negative", "[http]")
{
    m_UsageStore->SetCounters(m_AliceId, FakeUsageCounters{ .MinuteCalls = FREE_LIMITS.CallsPerMinute + 5 });
    const drogon::HttpResponsePtr refused = Call(Route::ListDevices, ALICE_TOKEN);
    CHECK(refused->getStatusCode() == drogon::k429TooManyRequests);
    CHECK(Header(refused, "X-RateLimit-Remaining") == "0");

    m_UsageStore->SetPlan(m_AliceId, Plan::Plus);
    const drogon::HttpResponsePtr accepted = Call(Route::ListDevices, ALICE_TOKEN);
    CHECK(accepted->getStatusCode() == drogon::k200OK);
    CHECK(Header(accepted, "X-RateLimit-Limit") == "300");
}

TEST_CASE_METHOD(HttpKeysFixture, "Logout and Validate are refused after Close without being counted", "[http]")
{
    const Endpoint endpoint = GENERATE(LOGOUT, VALIDATE);
    CAPTURE(endpoint.Name);
    m_Api.Close();

    const drogon::HttpResponsePtr response = Call(endpoint.Id, ALICE_TOKEN);

    CHECK(response->getStatusCode() == drogon::k503ServiceUnavailable);
    CHECK(HasNoLimitHeaders(response));
    CHECK(CountedCalls() == 0);
    CHECK(m_Kratos.GetRequests().empty());
}

TEST_CASE_METHOD(HttpKeysFixture, "A send at a message limit answers 429 and sends nothing", "[http]")
{
    const bool wait = GENERATE(false, true);
    const bool isKey = GENERATE(false, true);
    const bool isDaily = GENERATE(false, true);
    CAPTURE(wait, isKey, isDaily);
    const std::string bearerToken = isKey ? CreateKey(TokenPermission::SendMessages) : std::string(ALICE_TOKEN);
    m_UsageStore->SetCounters(m_AliceId, isDaily ? FakeUsageCounters{ .DayMessages = FREE_LIMITS.MessagesPerDay.value() } : FakeUsageCounters{ .MonthMessages = FREE_LIMITS.MessagesPerMonth });
    const int64_t messagesBefore = CountedMessages();

    const drogon::HttpResponsePtr response = SendPush(bearerToken, wait);

    REQUIRE(response->getStatusCode() == drogon::k429TooManyRequests);
    const nlohmann::json expected = isDaily ? nlohmann::json{ { "error", "the daily message cap is reached" }, { "limit", "messages_per_day" } }
                                            : nlohmann::json{ { "error", "the monthly message quota is used up" }, { "limit", "messages_per_month" } };
    CHECK(nlohmann::json::parse(response->getBody()) == expected);
    CHECK(Header(response, "X-RateLimit-Limit") == "60");
    CHECK(Header(response, "X-RateLimit-Remaining") == "59");
    CHECK(Header(response, "X-RateLimit-Reset") == std::to_string(FAKE_RESETS_IN.count()));
    CHECK(Header(response, "Retry-After") == std::to_string(FAKE_RETRY_AFTER.count()));
    // A send holds its slot until it is done, so with none held the push is missing and not merely late
    CHECK(m_Api.ActiveCount() == 0);
    CHECK(m_Transport->GetSends().empty());
    CHECK(CountedMessages() == messagesBefore);
    CHECK(CountedCalls() == 1);
}

TEST_CASE_METHOD(HttpKeysFixture, "Plus and Pro have no daily message cap", "[http]")
{
    const bool wait = GENERATE(false, true);
    const Plan plan = GENERATE(Plan::Plus, Plan::Pro);
    CAPTURE(wait, static_cast<int>(plan));
    m_UsageStore->SetPlan(m_AliceId, plan);
    m_UsageStore->SetCounters(m_AliceId, FakeUsageCounters{ .DayMessages = FREE_LIMITS.MessagesPerDay.value() });

    CHECK(SendPush(ALICE_TOKEN, wait)->getStatusCode() == (wait ? drogon::k200OK : drogon::k202Accepted));
    CHECK(m_Api.ActiveCount() == 0);
    CHECK(m_Transport->GetSends().size() == 1);
}

TEST_CASE_METHOD(HttpKeysFixture, "The message limits do not block the other endpoints", "[http]")
{
    const Endpoint endpoint = GENERATE(LIST_DEVICES, SUBSCRIBE, UNSUBSCRIBE, GET_TOKENS, CREATE_TOKEN, DELETE_TOKEN, GET_USAGE, DELETE_ACCOUNT, LOGOUT, VALIDATE);
    CAPTURE(endpoint.Name);
    m_UsageStore->SetCounters(m_AliceId, FakeUsageCounters{ .DayMessages = FREE_LIMITS.MessagesPerDay.value(), .MonthMessages = FREE_LIMITS.MessagesPerMonth });

    CHECK(Call(endpoint.Id, ALICE_TOKEN)->getStatusCode() == endpoint.Success);
}

TEST_CASE_METHOD(HttpKeysFixture, "A send answers 503 and sends nothing when the message cannot be counted", "[http]")
{
    const bool wait = GENERATE(false, true);
    CAPTURE(wait);
    m_UsageStore->SetCountMessageFails(true);

    const drogon::HttpResponsePtr response = SendPush(ALICE_TOKEN, wait);

    CHECK(response->getStatusCode() == drogon::k503ServiceUnavailable);
    CHECK(ErrorText(response) == "the limits could not be checked; try again later");
    // The call was counted, so the answer says where the limit stands
    CHECK(HasCallHeaders(response));
    CHECK(Header(response, "Retry-After").empty());
    CHECK(m_Api.ActiveCount() == 0);
    CHECK(m_Transport->GetSends().empty());
    CHECK(CountedCalls() == 1);
}

TEST_CASE_METHOD(HttpKeysFixture, "An accepted send counts one call and one message under its credential and route", "[http]")
{
    const bool wait = GENERATE(false, true);
    const bool isKey = GENERATE(false, true);
    CAPTURE(wait, isKey);
    const std::string bearerToken = isKey ? CreateKey(TokenPermission::SendMessages) : std::string(ALICE_TOKEN);
    const std::string credential = isKey ? HashUserToken(bearerToken).value() : std::string("session");

    CHECK(SendPush(bearerToken, wait)->getStatusCode() == (wait ? drogon::k200OK : drogon::k202Accepted));

    const FakeUsageRecord record = m_UsageStore->Recorded(m_AliceId, credential, SEND_TEMPLATE);
    CHECK(record.Calls == 1);
    CHECK(record.Messages == 1);
    CHECK(CountedCalls() == 1);
    CHECK(CountedMessages() == 1);
}

TEST_CASE_METHOD(HttpKeysFixture, "A message counts once, however many devices it reaches and whether or not FCM delivers it", "[http]")
{
    const bool wait = GENERATE(false, true);
    CAPTURE(wait);
    size_t sends = 1;
    SECTION("several devices")
    {
        sends = 2;
        m_Store->SeedDevice(m_AliceId, PushDevice{ .DeviceName = "unknown", .DeviceToken = TABLET, .Platform = "android", .LastSeen = std::chrono::system_clock::now() });
    }
    SECTION("no devices")
    {
        sends = 0;
        REQUIRE(drogon::sync_wait(m_Store->RemoveDevice(m_AliceId, PHONE)) == PushDeviceRemoveResult::Removed);
    }
    SECTION("FCM fails")
    {
        m_Transport->QueueSendResponse(PHONE, HttpResult{ .Status = 400, .Body = R"({"error":{"code":400,"status":"INVALID_ARGUMENT"}})" });
    }

    CHECK(SendPush(ALICE_TOKEN, wait)->getStatusCode() == (wait ? drogon::k200OK : drogon::k202Accepted));

    CHECK(m_Api.ActiveCount() == 0);
    CHECK(m_Transport->GetSends().size() == sends);
    CHECK(CountedMessages() == 1);
}

TEST_CASE_METHOD(HttpKeysFixture, "A message stays counted when its waited send cannot be done", "[http]")
{
    m_Store->SetFindFails(true);

    const drogon::HttpResponsePtr response = SendPush(ALICE_TOKEN, true);

    CHECK(response->getStatusCode() == drogon::k503ServiceUnavailable);
    CHECK(ErrorText(response) == "the push could not be sent; try again later");
    CHECK(HasCallHeaders(response));
    CHECK(m_Transport->GetSends().empty());
    CHECK(CountedMessages() == 1);
}

TEST_CASE_METHOD(HttpKeysFixture, "A device request with the session token in its body is counted and limited too", "[http]")
{
    const Route route = GENERATE(Route::Subscribe, Route::Unsubscribe);
    CAPTURE(ExpectedTemplate(route));
    nlohmann::json body = { { "device_token", PHONE }, { "session_token", ALICE_TOKEN } };
    if (route == Route::Subscribe)
    {
        body["platform"] = "android";
    }

    SECTION("below the limit")
    {
        const drogon::HttpResponsePtr response = Call(route, "", body.dump());

        CHECK(response->getStatusCode() == drogon::k204NoContent);
        CHECK(Header(response, "X-RateLimit-Remaining") == "59");
        CHECK(m_UsageStore->Recorded(m_AliceId, "session", ExpectedTemplate(route)).Calls == 1);
    }
    SECTION("at the limit")
    {
        m_UsageStore->SetCounters(m_AliceId, FakeUsageCounters{ .MinuteCalls = FREE_LIMITS.CallsPerMinute });
        const State before = ReadState();

        const drogon::HttpResponsePtr response = Call(route, "", body.dump());

        CHECK(response->getStatusCode() == drogon::k429TooManyRequests);
        CHECK(HasCallHeaders(response));
        CHECK(Header(response, "Retry-After") == std::to_string(FAKE_RESETS_IN.count()));
        CHECK(ReadState() == before);
    }
    SECTION("when the call cannot be counted")
    {
        m_UsageStore->SetCountCallFails(true);
        const State before = ReadState();

        const drogon::HttpResponsePtr response = Call(route, "", body.dump());

        CHECK(response->getStatusCode() == drogon::k503ServiceUnavailable);
        CHECK(HasNoLimitHeaders(response));
        CHECK(ReadState() == before);
    }
}

TEST_CASE_METHOD(HttpKeysFixture, "A send that is refused before the message is counted counts no message", "[http]")
{
    const bool wait = GENERATE(false, true);
    CAPTURE(wait);
    const std::string body = wait ? SEND_BODY : BACKGROUND_SEND_BODY;
    drogon::HttpResponsePtr response;
    drogon::HttpStatusCode status = drogon::k429TooManyRequests;
    SECTION("no credential")
    {
        status = drogon::k401Unauthorized;
        response = Call(Route::Send, "", body);
    }
    SECTION("another user id in the path")
    {
        status = drogon::k401Unauthorized;
        response = Call(Route::Send, ALICE_TOKEN, body, BOB);
    }
    SECTION("a missing permission")
    {
        status = drogon::k403Forbidden;
        response = Call(Route::Send, CreateKey(m_AliceId, "caller", 0), body);
    }
    SECTION("an invalid body")
    {
        status = drogon::k400BadRequest;
        response = Call(Route::Send, ALICE_TOKEN, wait ? R"({"wait":true})" : R"({"wait":false})");
    }
    SECTION("the per-minute call limit")
    {
        m_UsageStore->SetCounters(m_AliceId, FakeUsageCounters{ .MinuteCalls = FREE_LIMITS.CallsPerMinute });
        response = Call(Route::Send, ALICE_TOKEN, body);
    }
    SECTION("the monthly call quota")
    {
        m_Options.Server.EnforceMonthlyCalls = true;
        m_UsageStore->SetCounters(m_AliceId, FakeUsageCounters{ .MonthCalls = FREE_LIMITS.CallsPerMonth });
        response = Call(Route::Send, ALICE_TOKEN, body);
    }

    CHECK(response->getStatusCode() == status);
    CHECK(m_Api.ActiveCount() == 0);
    CHECK(m_Transport->GetSends().empty());
    CHECK(CountedMessages() == 0);
}

TEST_CASE_METHOD(HttpKeysFixture, "The session and the keys of a user share the daily message cap", "[http]")
{
    const bool wait = GENERATE(false, true);
    CAPTURE(wait);
    const std::string first = CreateKey(m_AliceId, "first", DEFINED_TOKEN_PERMISSIONS);
    const std::string second = CreateKey(m_AliceId, "second", DEFINED_TOKEN_PERMISSIONS);
    const drogon::HttpStatusCode accepted = wait ? drogon::k200OK : drogon::k202Accepted;
    m_UsageStore->SetCounters(m_AliceId, FakeUsageCounters{ .DayMessages = FREE_LIMITS.MessagesPerDay.value() - 3 });

    CHECK(SendPush(ALICE_TOKEN, wait)->getStatusCode() == accepted);
    CHECK(SendPush(first, wait)->getStatusCode() == accepted);
    CHECK(SendPush(second, wait)->getStatusCode() == accepted);

    for (const std::string& bearerToken : { std::string(ALICE_TOKEN), first, second })
    {
        CHECK(SendPush(bearerToken, wait)->getStatusCode() == drogon::k429TooManyRequests);
    }
    CHECK(m_Api.ActiveCount() == 0);
    CHECK(m_Transport->GetSends().size() == 3);
}

TEST_CASE_METHOD(HttpKeysFixture, "A send goes on in its own event loop after its message was counted", "[http]")
{
    // Otherwise the push would be sent from the thread that counts everyone's requests
    const bool wait = GENERATE(false, true);
    CAPTURE(wait);
    trantor::EventLoopThreadPool loops(2, "TestLoops");
    loops.start();
    trantor::EventLoop* const requestLoop = loops.getNextLoop();
    trantor::EventLoop* const storeLoop = loops.getNextLoop();
    REQUIRE(requestLoop != storeLoop);
    m_UsageStore->SetResumeLoop(storeLoop);
    drogon::HttpResponsePtr response;
    std::promise<trantor::EventLoop*> resumed;

    requestLoop->queueInLoop([&] {
        drogon::async_run([&]() -> drogon::Task<void> {
            response = co_await m_Api.Send(CreateRequest(wait ? SEND_BODY : BACKGROUND_SEND_BODY, ALICE_TOKEN), ALICE);
            resumed.set_value(trantor::EventLoop::getEventLoopOfCurrentThread());
        });
    });

    CHECK(resumed.get_future().get() == requestLoop);
    CHECK(response->getStatusCode() == (wait ? drogon::k200OK : drogon::k202Accepted));
}

namespace
{

// 2026-12-27 00:00:00 UTC
constexpr int64_t USAGE_START = 1798329600;

UsageRow Row(int64_t start, const std::string& credential, const std::string& route, int64_t calls, int64_t messages)
{
    return UsageRow{ .Start = std::chrono::system_clock::time_point(std::chrono::seconds(start)), .Credential = credential, .Route = route, .Calls = calls, .Messages = messages };
}

} // namespace

TEST_CASE_METHOD(HttpKeysFixture, "The usage shows the plan, its limits, the current counts and the history", "[http]")
{
    const std::string granularity = GENERATE(as<std::string>{}, "hour", "day", "month");
    const Plan plan = GENERATE(Plan::Free, Plan::Plus, Plan::Pro);
    CAPTURE(granularity, static_cast<int>(plan));
    const std::string keyHash(64, 'a');
    // Not in the order of start, credential or route, so that sorting again would show
    const std::vector<UsageRow> rows{ Row(USAGE_START + 3600, "session", "GET /v1/devices", 3, 0),
                                      Row(USAGE_START, keyHash, SEND_TEMPLATE, 2, 1),
                                      Row(USAGE_START, "session", "PUT /v1/devices", 1, 0) };
    m_UsageStore->SetPlan(m_AliceId, plan);
    m_UsageStore->SetCounters(m_AliceId, FakeUsageCounters{ .DayMessages = 40, .MonthCalls = 1200, .MonthMessages = 310 });
    m_UsageStore->SetHistory(m_AliceId, ParseGranularity(granularity).value(), rows);

    const drogon::HttpResponsePtr response = CallUsage(ALICE_TOKEN, granularity);

    nlohmann::json limits;
    std::string planName;
    switch (plan)
    {
    case Plan::Free:
        planName = "free";
        limits = { { "calls_per_minute", 60 }, { "calls_per_month", 100000 }, { "messages_per_day", 5000 }, { "messages_per_month", 25000 } };
        break;
    case Plan::Plus:
        planName = "plus";
        limits = { { "calls_per_minute", 300 }, { "calls_per_month", 1000000 }, { "messages_per_day", nullptr }, { "messages_per_month", 250000 } };
        break;
    case Plan::Pro:
        planName = "pro";
        limits = { { "calls_per_minute", 1200 }, { "calls_per_month", 10000000 }, { "messages_per_day", nullptr }, { "messages_per_month", 2000000 } };
        break;
    }
    // This call is counted before the usage is read
    const nlohmann::json expected = {
        { "plan", planName },
        { "limits", limits },
        { "current", { { "calls_this_month", 1201 }, { "messages_today", 40 }, { "messages_this_month", 310 } } },
        { "granularity", granularity },
        { "usage", { { { "start", USAGE_START + 3600 }, { "credential", "session" }, { "route", "GET /v1/devices" }, { "calls", 3 }, { "messages", 0 } }, { { "start", USAGE_START }, { "credential", keyHash }, { "route", SEND_TEMPLATE }, { "calls", 2 }, { "messages", 1 } }, { { "start", USAGE_START }, { "credential", "session" }, { "route", "PUT /v1/devices" }, { "calls", 1 }, { "messages", 0 } } } }
    };
    REQUIRE(response->getStatusCode() == drogon::k200OK);
    CHECK(nlohmann::json::parse(response->getBody()) == expected);
    CHECK(Header(response, "Cache-Control").empty());
}

TEST_CASE_METHOD(HttpKeysFixture, "A user without usage gets an empty history", "[http]")
{
    const drogon::HttpResponsePtr response = CallUsage(ALICE_TOKEN, "day");

    REQUIRE(response->getStatusCode() == drogon::k200OK);
    CHECK(nlohmann::json::parse(response->getBody()).at("usage") == nlohmann::json::array());
}

TEST_CASE_METHOD(HttpKeysFixture, "A missing or unknown granularity is refused", "[http]")
{
    const std::optional<std::string> granularity = GENERATE(as<std::optional<std::string>>{}, std::nullopt, "", "week", "HOUR", "Day", "months", " hour", "hour ", "hour,day");
    CAPTURE(granularity.value_or("(missing)"));

    const drogon::HttpResponsePtr response = CallUsage(ALICE_TOKEN, granularity);

    CHECK(response->getStatusCode() == drogon::k400BadRequest);
    CHECK(ErrorText(response) == "granularity must be hour, day or month");
}

TEST_CASE_METHOD(HttpKeysFixture, "The granularity is checked after authentication, counting and permission", "[http]")
{
    CHECK(CallUsage("", std::nullopt)->getStatusCode() == drogon::k401Unauthorized);
    CHECK(CallUsage(CreateKey(m_AliceId, "lacking", 0), std::nullopt)->getStatusCode() == drogon::k403Forbidden);
    m_UsageStore->SetCounters(m_AliceId, FakeUsageCounters{ .MinuteCalls = FREE_LIMITS.CallsPerMinute });
    CHECK(CallUsage(ALICE_TOKEN, std::nullopt)->getStatusCode() == drogon::k429TooManyRequests);
}

TEST_CASE_METHOD(HttpKeysFixture, "A failed usage read answers 500", "[http]")
{
    m_UsageStore->SetFindUsageFails(true);

    const drogon::HttpResponsePtr response = CallUsage(ALICE_TOKEN, "hour");

    CHECK(response->getStatusCode() == drogon::k500InternalServerError);
    CHECK(ErrorText(response) == std::string("Error fetching usage for '") + ALICE + "'.");
}

TEST_CASE_METHOD(HttpKeysFixture, "The usage is only that of the caller's user", "[http]")
{
    m_UsageStore->SetHistory(m_AliceId, UsageGranularity::Hour, { Row(USAGE_START, "session", "GET /v1/devices", 3, 0) });
    m_UsageStore->SetHistory(m_BobId, UsageGranularity::Hour, { Row(USAGE_START, "session", "PUT /v1/devices", 7, 0) });
    m_UsageStore->SetCounters(m_AliceId, FakeUsageCounters{ .MonthCalls = 100 });
    const std::string key = CreateKey(m_BobId, "caller", std::to_underlying(TokenPermission::ReadAccount));
    const drogon::HttpRequestPtr request = CreateRequest("", key);
    request->setParameter("granularity", "hour");
    request->setParameter("user_id", ALICE);

    const drogon::HttpResponsePtr response = drogon::sync_wait(m_Api.GetUsage(request));

    REQUIRE(response->getStatusCode() == drogon::k200OK);
    const nlohmann::json body = nlohmann::json::parse(response->getBody());
    REQUIRE(body.at("usage").size() == 1);
    CHECK(body.at("usage").at(0).at("route") == "PUT /v1/devices");
    CHECK(body.at("current").at("calls_this_month") == 1);
}

} // namespace QuikPush::Tests

// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

// Runs the real HTTP server and clients against each other on a local port. The same server also plays the auth
// service, Google's OAuth server and FCM.

#include <pushserver/auth/httpsessionvalidator.hpp>
#include <pushserver/auth/isessionvalidator.hpp>
#include <pushserver/data/ipushdevicestore.hpp>
#include <pushserver/http/httpapi.hpp>
#include <pushserver/http/openapidocuments.hpp>
#include <pushserver/http/openapirenderer.hpp>
#include <pushserver/limits/planlimits.hpp>
#include <pushserver/net/httpclientpool.hpp>
#include <pushserver/net/url.hpp>
#include <pushserver/push/httpfcmtransport.hpp>
#include <pushserver/push/httpwebpushtransport.hpp>
#include <pushserver/push/iwebpushtransport.hpp>
#include <pushserver/push/pushserver.hpp>
#include <pushserver/utils/error.hpp>
#include <pushserver/utils/logger.hpp>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <drogon/HttpAppFramework.h>
#include <drogon/HttpClient.h>
#include <drogon/HttpRequest.h>
#include <drogon/HttpResponse.h>
#include <drogon/HttpTypes.h>
#include <drogon/utils/coroutine.h>
#include <nlohmann/json.hpp>
#include <nlohmann/json_fwd.hpp>
#include <stduuid/uuid.h>
#include <tests/support/fakekratos.hpp>
#include <tests/support/fakepushdevicestore.hpp>
#include <tests/support/fakesessionvalidator.hpp>
#include <tests/support/faketokenstore.hpp>
#include <tests/support/fakeusagestore.hpp>
#include <tests/support/signingkey.hpp>
#include <tests/support/webpushkeys.hpp>
#include <trantor/net/EventLoop.h>
#include <trantor/net/EventLoopThreadPool.h>
#include <trantor/net/TcpServer.h>
#include <trantor/utils/Logger.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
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
constexpr const char* OLD_MESSAGES_PATH = "/v1/users/3d10043a-7658-4eac-aed6-f72fd0067f4b/messages"; // removed; Alice's id
constexpr const char* ALICE_TOKEN = "alice-session";
constexpr const char* LIMITED_USER = "7c2e9a4b-3d5f-4e6a-8b7c-9d0e1f2a3b02"; // has used up the calls of this minute
constexpr const char* LIMITED_TOKEN = "limited-session";
constexpr const char* EXPOSED_HEADERS = "X-RateLimit-Limit, X-RateLimit-Remaining, X-RateLimit-Reset, Retry-After";
constexpr const char* WEBSITE = "https://website.example.com";
constexpr const char* ACCESS_TOKEN = "mock-access-token";
constexpr const char* VAPID_PUBLIC_KEY = "vapid-public-key";
constexpr const char* VAPID_PRIVATE_KEY = "vapid-private-key";

using ResponseCallback = std::function<void(const drogon::HttpResponsePtr&)>;

drogon::HttpResponsePtr CreateMockResponse(drogon::HttpStatusCode status, const std::string& body)
{
    drogon::HttpResponsePtr response = drogon::HttpResponse::newHttpResponse(status, drogon::CT_APPLICATION_JSON);
    response->setBody(body);
    return response;
}

void AnswerSession(const drogon::HttpRequestPtr& request, ResponseCallback&& callback)
{
    const std::string& authorization = request->getHeader("authorization");
    if (authorization == "Bearer alice-session")
    {
        callback(CreateMockResponse(drogon::k200OK, R"({"identity_id":"3d10043a-7658-4eac-aed6-f72fd0067f4b"})"));
    }
    else if (authorization == "Bearer broken-session")
    {
        callback(CreateMockResponse(drogon::k500InternalServerError, "{}"));
    }
    else if (authorization == "Bearer odd-session")
    {
        callback(CreateMockResponse(drogon::k200OK, "{}"));
    }
    else
    {
        callback(CreateMockResponse(drogon::k403Forbidden, "{}"));
    }
}

void AnswerTokenRequest(const drogon::HttpRequestPtr& request, ResponseCallback&& callback)
{
    const bool isValid = request->getParameter("grant_type") == "urn:ietf:params:oauth:grant-type:jwt-bearer" && !request->getParameter("assertion").empty();
    callback(isValid ? CreateMockResponse(drogon::k200OK, R"({"access_token":"mock-access-token"})") : CreateMockResponse(drogon::k400BadRequest, "{}"));
}

void AnswerFcmSend(const drogon::HttpRequestPtr& request, ResponseCallback&& callback, const std::string& projectId)
{
    if (request->getHeader("authorization") != std::string("Bearer ") + ACCESS_TOKEN)
    {
        callback(CreateMockResponse(drogon::k401Unauthorized, "{}"));
        return;
    }

    const bool isValid = projectId == "quikpush-test" && nlohmann::json::parse(request->getBody()).at("message").contains("token");
    callback(CreateMockResponse(isValid ? drogon::k200OK : drogon::k400BadRequest, "{}"));
}

/**
 * @brief One request to the mock push service, as it arrived.
 */
struct ReceivedPush
{
    drogon::HttpMethod Method = drogon::Invalid;
    std::string Path;
    std::string Query;
    std::string Authorization;
    std::string Ttl;
    std::string Urgency;
    std::string ContentEncoding;
    std::string ContentType;
    std::string Body;
};

/**
 * @brief Plays the push service of a browser. It answers 201, but holds the answer to a path ending in "/held" until a
 *        test gives it. Thread-safe.
 */
class MockPushService final
{
public:
    void Receive(const drogon::HttpRequestPtr& request, ResponseCallback&& callback)
    {
        const std::string path = request->getOriginalPath();
        {
            const std::scoped_lock lock(m_Lock);
            m_Requests.push_back(ReceivedPush{ .Method = request->method(), .Path = path, .Query = request->query(), .Authorization = request->getHeader("authorization"), .Ttl = request->getHeader("ttl"), .Urgency = request->getHeader("urgency"), .ContentEncoding = request->getHeader("content-encoding"), .ContentType = request->getHeader("content-type"), .Body = std::string(request->body()) });
            if (path.ends_with("/held"))
            {
                m_Held.push_back(std::move(callback));
                return;
            }
        }
        callback(CreateMockResponse(drogon::k201Created, ""));
    }

    [[nodiscard]] std::vector<ReceivedPush> TakeRequests()
    {
        const std::scoped_lock lock(m_Lock);
        return std::exchange(m_Requests, std::vector<ReceivedPush>());
    }

    [[nodiscard]] size_t HeldCount() const
    {
        const std::scoped_lock lock(m_Lock);
        return m_Held.size();
    }

    void AnswerHeld()
    {
        std::vector<ResponseCallback> held;
        {
            const std::scoped_lock lock(m_Lock);
            held.swap(m_Held);
        }
        for (const ResponseCallback& callback : held)
        {
            callback(CreateMockResponse(drogon::k201Created, ""));
        }
    }

private:
    mutable std::mutex m_Lock; // guards everything below
    std::vector<ReceivedPush> m_Requests;
    std::vector<ResponseCallback> m_Held;
};

/**
 * @brief Sends what is meant for a push service to the test server instead, through the real transport. PushServer only
 *        sends to the hosts of known push services, so this is how its requests are seen.
 */
class RedirectingWebPushTransport final : public IWebPushTransport
{
public:
    RedirectingWebPushTransport(std::string origin, trantor::EventLoopThreadPool& loops)
        : m_Origin(std::move(origin))
        , m_Transport(loops)
    {
    }

    [[nodiscard]] drogon::Task<HttpResult> Send(Url endpoint, std::string authorization, std::vector<uint8_t> body) override
    {
        endpoint.Origin = m_Origin;
        co_return co_await m_Transport.Send(std::move(endpoint), std::move(authorization), std::move(body));
    }

private:
    std::string m_Origin;
    HttpWebPushTransport m_Transport;
};

/**
 * @brief Finds a port nothing listens on.
 */
uint16_t FindFreePort()
{
    // A socket may be used only on its own loop's thread, and Drogon may already have a loop on this one
    uint16_t port = 0;
    std::jthread([&port]() {
        trantor::EventLoop loop;
        const trantor::TcpServer probe(&loop, trantor::InetAddress("127.0.0.1", 0), "PortProbe");
        port = probe.address().toPort();
    }).join();
    return port;
}

/**
 * @brief The server, started once for the whole test run because Drogon cannot run twice in a process.
 */
class TestServer final
{
public:
    static TestServer& Instance()
    {
        static TestServer server;
        return server;
    }

    TestServer(const TestServer&) = delete;
    TestServer& operator=(const TestServer&) = delete;
    TestServer(TestServer&&) = delete;
    TestServer& operator=(TestServer&&) = delete;

    ~TestServer()
    {
        drogon::app().quit();
        m_Thread.join();
    }

    [[nodiscard]] const std::string& Origin() const { return m_Origin; }
    [[nodiscard]] trantor::EventLoopThreadPool& Loops() { return m_Loops; }
    [[nodiscard]] Logger& TestLogger() { return m_Logger; }
    [[nodiscard]] FakePushDeviceStore& Store() { return *m_Store; }
    [[nodiscard]] FakeUsageStore& UsageStore() { return *m_UsageStore; }
    [[nodiscard]] MockPushService& PushService() { return m_PushService; }

private:
    TestServer()
        : m_Loops(2, "TestOutbound")
        , m_Logger(LogLevel::Fatal)
        , m_Store(std::make_shared<FakePushDeviceStore>())
        , m_UsageStore(std::make_shared<FakeUsageStore>())
    {
        trantor::Logger::setLogLevel(trantor::Logger::kFatal);
        m_Loops.start();
        const uint16_t port = FindFreePort();
        m_Origin = "http://127.0.0.1:" + std::to_string(port);

        m_Kratos.AddSession(ALICE_TOKEN, ALICE);
        m_Kratos.AddSession(LIMITED_TOKEN, LIMITED_USER);
        m_Options.Kratos.PublicUrl = m_Kratos.Url();
        m_Options.Server.AllowedOrigins = { WEBSITE };
        m_Options.Server.RegistrationAllowed = true;
        m_Options.Vapid.PublicKey = VAPID_PUBLIC_KEY;
        m_Options.Vapid.PrivateKey = VAPID_PRIVATE_KEY;

        Options::PushConfig options;
        options.ProjectId = "quikpush-test";
        options.ClientEmail = "push@example.com";
        options.FcmPrivateKeyPath = SharedSigningKey().Path();
        const std::shared_ptr<HttpFcmTransport> transport = std::make_shared<HttpFcmTransport>(m_Origin, m_Origin, m_Loops);
        const std::shared_ptr<HttpSessionValidator> sessions = std::make_shared<HttpSessionValidator>(Url{ .Origin = m_Origin, .Path = "/mock/session" }, m_Loops, m_Logger);
        m_Api = std::make_unique<HttpApi>(std::make_shared<PushServer>(options, transport, std::make_shared<HttpWebPushTransport>(m_Loops), CreateTestVapidSigner(), sessions, m_Store, m_Logger), API_KEY, 100, m_Store, std::make_shared<FakeTokenStore>(), m_UsageStore, m_Logger, m_Options);

        drogon::HttpAppFramework& app = drogon::app();
        m_Api->Register(app);
        app.registerHandler("/mock/session", &AnswerSession, { drogon::Post });
        app.registerHandler("/mock/silent", [this](const drogon::HttpRequestPtr& /*request*/, ResponseCallback&& callback) { m_UnansweredRequests.push_back(std::move(callback)); }, { drogon::Post });
        app.registerHandler("/token", &AnswerTokenRequest, { drogon::Post });
        app.registerHandler("/v1/projects/{project-id}/messages:send", &AnswerFcmSend, { drogon::Post });
        app.registerHandler("/mock/push/{name}", [this](const drogon::HttpRequestPtr& request, ResponseCallback&& callback, const std::string& /*name*/) { m_PushService.Receive(request, std::move(callback)); }, { drogon::Post });
        app.addListener("127.0.0.1", port);
        app.setThreadNum(1);
        app.setUploadPath((std::filesystem::temp_directory_path() / "quikpush-tests").string());

        m_Thread = std::thread([&app]() { app.run(); });
        WaitUntilListening();
    }

    void WaitUntilListening()
    {
        HttpClientPool clients(m_Origin, 1, m_Loops);
        for (int attempt = 0; attempt < 100; ++attempt)
        {
            const drogon::HttpRequestPtr request = drogon::HttpRequest::newHttpRequest();
            request->setPath("/health");
            if (drogon::sync_wait(clients.Send(request, 5.0)).Status == 200)
            {
                return;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        throw std::runtime_error("the test server did not start");
    }

    trantor::EventLoopThreadPool m_Loops; // first, so it outlives the clients that run on it
    Logger m_Logger;
    FakeKratos m_Kratos;
    Options m_Options;
    std::string m_Origin;
    std::shared_ptr<FakePushDeviceStore> m_Store;
    std::shared_ptr<FakeUsageStore> m_UsageStore;
    std::unique_ptr<HttpApi> m_Api;
    std::vector<ResponseCallback> m_UnansweredRequests; // used only on the server's one I/O thread
    MockPushService m_PushService;
    std::thread m_Thread;
};

HttpResult SendRequestTo(const std::string& path, drogon::HttpMethod method, const std::string& body, const std::string& bearerToken)
{
    HttpClientPool clients(TestServer::Instance().Origin(), 1, TestServer::Instance().Loops());
    const drogon::HttpRequestPtr request = drogon::HttpRequest::newHttpRequest();
    request->setMethod(method);
    request->setPath(path);
    request->setBody(body);
    if (!bearerToken.empty())
    {
        request->addHeader("Authorization", "Bearer " + bearerToken);
    }
    return drogon::sync_wait(clients.Send(request, 10.0));
}

/**
 * @brief Sends a request the way a browser does for a page of the given origin, and returns the whole response.
 */
drogon::HttpResponsePtr SendFromWebsite(const std::string& path, drogon::HttpMethod method, const std::string& origin, const std::string& bearerToken = std::string(), const std::string& body = std::string())
{
    const drogon::HttpClientPtr client = drogon::HttpClient::newHttpClient(TestServer::Instance().Origin(), TestServer::Instance().Loops().getNextLoop());
    const drogon::HttpRequestPtr request = drogon::HttpRequest::newHttpRequest();
    request->setMethod(method);
    // A path may carry a query, which must go out as it is
    request->setPathEncode(false);
    request->setPath(path);
    if (!body.empty())
    {
        request->setContentTypeCode(drogon::CT_APPLICATION_JSON);
        request->setBody(body);
    }
    if (!origin.empty())
    {
        request->addHeader("Origin", origin);
    }
    if (!bearerToken.empty())
    {
        request->addHeader("Authorization", "Bearer " + bearerToken);
    }
    if (method == drogon::Options)
    {
        request->addHeader("Access-Control-Request-Method", "POST");
        request->addHeader("Access-Control-Request-Headers", "authorization,content-type");
    }
    const std::pair<drogon::ReqResult, drogon::HttpResponsePtr> result = client->sendRequest(request, 10.0);
    REQUIRE(result.first == drogon::ReqResult::Ok);
    return result.second;
}

/**
 * @brief Starts a request to the mock push service and returns at once; the future gives the status.
 */
std::future<int32_t> StartPush(HttpWebPushTransport& transport, const std::string& origin, const std::string& path)
{
    const std::shared_ptr<std::promise<int32_t>> status = std::make_shared<std::promise<int32_t>>();
    std::future<int32_t> result = status->get_future();
    drogon::async_run([&transport, endpoint = Url{ .Origin = origin, .Path = path }, status]() -> drogon::Task<void> {
        const HttpResult response = co_await transport.Send(endpoint, "vapid t=token, k=key", std::vector<uint8_t>{ 1, 2, 3 });
        status->set_value(response.Status);
    });
    return result;
}

/**
 * @brief Waits until the mock push service holds a request.
 */
void WaitUntilHeld()
{
    for (int attempt = 0; attempt < 500 && TestServer::Instance().PushService().HeldCount() == 0; ++attempt)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    REQUIRE(TestServer::Instance().PushService().HeldCount() == 1);
}

bool IsErrorJson(const std::string& body)
{
    const nlohmann::json json = nlohmann::json::parse(body, nullptr, false);
    return json.is_object() && json.contains("error");
}

} // namespace

TEST_CASE("A device registers, gets a push and unregisters over HTTP", "[server]")
{
    const uuids::uuid alice = uuids::uuid::from_string(ALICE).value();
    const std::string sendBody = R"({"data":{"type":"ping"},"wait":true})";

    CHECK(SendRequestTo("/v1/devices", drogon::Put, R"({"device_token":"phone","platform":"android"})", ALICE_TOKEN).Status == 204);
    CHECK(TestServer::Instance().Store().FindDevice(alice, "phone").has_value());

    // The first send has no access token yet, so this covers the OAuth exchange too
    const HttpResult sent = SendRequestTo("/v1/messages", drogon::Post, sendBody, ALICE_TOKEN);
    CHECK(sent.Status == 200);
    CHECK(nlohmann::json::parse(sent.Body).at("sent") == 1);

    CHECK(SendRequestTo("/v1/devices", drogon::Delete, R"({"device_token":"phone","session_token":"alice-session"})", "").Status == 204);
    CHECK_FALSE(TestServer::Instance().Store().FindDevice(alice, "phone").has_value());
    CHECK(SendRequestTo("/v1/devices", drogon::Delete, R"({"device_token":"phone"})", ALICE_TOKEN).Status == 404);
}

TEST_CASE("A backend sends a push with an API key over HTTP", "[server]")
{
    const HttpResult created = SendRequestTo("/v1/auth/tokens", drogon::Post, R"({"name":"send-over-http","permissions":4})", ALICE_TOKEN);
    REQUIRE(created.Status == 201);
    const std::string key = nlohmann::json::parse(created.Body).at("token").get<std::string>();
    REQUIRE(SendRequestTo("/v1/devices", drogon::Put, R"({"device_token":"key-phone","platform":"android"})", ALICE_TOKEN).Status == 204);

    const HttpResult sent = SendRequestTo("/v1/messages", drogon::Post, R"({"data":{"type":"ping"},"wait":true})", key);
    CHECK(sent.Status == 200);
    CHECK(nlohmann::json::parse(sent.Body).at("sent") == 1);

    // The key may only send
    CHECK(SendRequestTo("/v1/devices", drogon::Get, "", key).Status == 403);

    CHECK(SendRequestTo("/v1/devices", drogon::Delete, R"({"device_token":"key-phone"})", ALICE_TOKEN).Status == 204);
}

TEST_CASE("The old path of the send endpoint answers 404 like an unknown path", "[server]")
{
    const std::string sendBody = R"({"data":{"type":"ping"},"wait":true})";
    const HttpResult unknown = SendRequestTo("/nope", drogon::Post, sendBody, ALICE_TOKEN);
    REQUIRE(unknown.Status == 404);

    for (const std::string& path : { std::string(OLD_MESSAGES_PATH), std::string("/v1/users/me/messages") })
    {
        INFO(path);
        const HttpResult result = SendRequestTo(path, drogon::Post, sendBody, ALICE_TOKEN);
        CHECK(result.Status == 404);
        CHECK(result.Body == unknown.Body);
    }
}

TEST_CASE("Errors raised before a handler runs are JSON too", "[server]")
{
    const HttpResult notFound = SendRequestTo("/nope", drogon::Get, "", "");
    CHECK(notFound.Status == 404);
    CHECK(IsErrorJson(notFound.Body));

    const HttpResult wrongMethod = SendRequestTo("/v1/devices", drogon::Post, "{}", "");
    CHECK(wrongMethod.Status == 405);
    CHECK(IsErrorJson(wrongMethod.Body));
}

TEST_CASE("A body over 64 KB is refused", "[server]")
{
    CHECK(SendRequestTo("/v1/devices", drogon::Put, std::string(70000, 'a'), ALICE_TOKEN).Status == 413);
}

TEST_CASE("HttpSessionValidator maps the auth service's answers", "[server]")
{
    TestServer& server = TestServer::Instance();
    HttpSessionValidator validator(Url{ .Origin = server.Origin(), .Path = "/mock/session" }, server.Loops(), server.TestLogger());

    const std::expected<uuids::uuid, SessionError> alice = drogon::sync_wait(validator.ResolveUserId(ALICE_TOKEN));
    REQUIRE(alice.has_value());
    CHECK(uuids::to_string(*alice) == ALICE);

    CHECK(drogon::sync_wait(validator.ResolveUserId("expired-session")) == std::unexpected(SessionError::Invalid));
    CHECK(drogon::sync_wait(validator.ResolveUserId("broken-session")) == std::unexpected(SessionError::Unavailable));
    CHECK(drogon::sync_wait(validator.ResolveUserId("odd-session")) == std::unexpected(SessionError::Unavailable));
}

TEST_CASE("HttpSessionValidator reports an auth service that is down as unavailable", "[server]")
{
    TestServer& server = TestServer::Instance();
    const uint16_t closedPort = FindFreePort();
    HttpSessionValidator validator(Url{ .Origin = "http://127.0.0.1:" + std::to_string(closedPort), .Path = "/" }, server.Loops(), server.TestLogger());

    CHECK(drogon::sync_wait(validator.ResolveUserId(ALICE_TOKEN)) == std::unexpected(SessionError::Unavailable));
}

TEST_CASE("HttpClientPool replaces a client whose request timed out", "[server]")
{
    TestServer& server = TestServer::Instance();
    HttpClientPool clients(server.Origin(), 1, server.Loops());

    const drogon::HttpRequestPtr silent = drogon::HttpRequest::newHttpRequest();
    silent->setMethod(drogon::Post);
    silent->setPath("/mock/silent");
    CHECK(drogon::sync_wait(clients.Send(silent, 0.3)).Status == 0);

    const drogon::HttpRequestPtr health = drogon::HttpRequest::newHttpRequest();
    health->setPath("/health");
    CHECK(drogon::sync_wait(clients.Send(health, 5.0)).Status == 200);
}

TEST_CASE("GET /health answers 200 with status ok", "[server]")
{
    const HttpResult health = SendRequestTo("/health", drogon::Get, "", "");

    CHECK(health.Status == 200);
    CHECK(nlohmann::json::parse(health.Body, nullptr, false) == nlohmann::json::parse(R"({"status":"ok"})"));
}

TEST_CASE("GET /v1/vapid/public-key answers 200 with the public key and needs no token", "[server]")
{
    const HttpResult result = SendRequestTo("/v1/vapid/public-key", drogon::Get, "", "");

    CHECK(result.Status == 200);
    CHECK(nlohmann::json::parse(result.Body, nullptr, false) == nlohmann::json{ { "public_key", VAPID_PUBLIC_KEY } });
}

TEST_CASE("The auth and account routes reach their handlers", "[server]")
{
    const HttpResult login = SendRequestTo("/v1/auth/login", drogon::Post, "", "");
    CHECK(login.Status == 400);
    CHECK(IsErrorJson(login.Body));

    const HttpResult logout = SendRequestTo("/v1/auth/logout", drogon::Post, "", "");
    CHECK(logout.Status == 401);
    CHECK(IsErrorJson(logout.Body));

    const HttpResult registration = SendRequestTo("/v1/auth/register", drogon::Post, "", "");
    CHECK(registration.Status == 400);
    CHECK(IsErrorJson(registration.Body));

    const HttpResult validate = SendRequestTo("/v1/auth/validate", drogon::Post, "", "");
    CHECK(validate.Status == 401);
    CHECK(IsErrorJson(validate.Body));

    const HttpResult deleteAccount = SendRequestTo("/v1/users/me", drogon::Delete, "", "");
    CHECK(deleteAccount.Status == 401);
    CHECK(IsErrorJson(deleteAccount.Body));

    const HttpResult getUsage = SendRequestTo("/v1/users/me/usage", drogon::Get, "", "");
    CHECK(getUsage.Status == 401);
    CHECK(IsErrorJson(getUsage.Body));

    const HttpResult getTokens = SendRequestTo("/v1/auth/tokens", drogon::Get, "", "");
    CHECK(getTokens.Status == 401);
    CHECK(IsErrorJson(getTokens.Body));

    const HttpResult createToken = SendRequestTo("/v1/auth/tokens", drogon::Post, "", "");
    CHECK(createToken.Status == 401);
    CHECK(IsErrorJson(createToken.Body));

    const HttpResult deleteToken = SendRequestTo("/v1/auth/tokens/some-id", drogon::Delete, "", "");
    CHECK(deleteToken.Status == 401);
    CHECK(IsErrorJson(deleteToken.Body));
}

TEST_CASE("The path of DELETE /v1/auth/tokens/{token-id} names the token to delete", "[server]")
{
    const HttpResult created = SendRequestTo("/v1/auth/tokens", drogon::Post, R"({"name":"delete-by-path","permissions":0})", ALICE_TOKEN);
    REQUIRE(created.Status == 201);
    const nlohmann::json json = nlohmann::json::parse(created.Body, nullptr, false);
    REQUIRE(json.is_object());
    const std::string path = "/v1/auth/tokens/" + json.value("id", "");

    CHECK(SendRequestTo(path, drogon::Delete, "", ALICE_TOKEN).Status == 204);
    CHECK(SendRequestTo(path, drogon::Delete, "", ALICE_TOKEN).Status == 404);
}

TEST_CASE("The token delete route is registered with a token id placeholder", "[server]")
{
    TestServer::Instance(); // registers the routes
    const std::vector<drogon::HttpHandlerInfo> handlers = drogon::app().getHandlersInfo();

    const bool isRegistered = std::ranges::any_of(handlers, [](const drogon::HttpHandlerInfo& handler) { return std::get<0>(handler) == "/v1/auth/tokens/{token-id}" && std::get<1>(handler) == drogon::Delete; });
    CHECK(isRegistered);
}

TEST_CASE("POST /v1/auth/validate answers 200 with the identity id of a valid session", "[server]")
{
    const HttpResult validated = SendRequestTo("/v1/auth/validate", drogon::Post, "", ALICE_TOKEN);

    CHECK(validated.Status == 200);
    const nlohmann::json json = nlohmann::json::parse(validated.Body, nullptr, false);
    REQUIRE(json.is_object());
    CHECK(json.value("identity_id", "") == ALICE);
}

TEST_CASE("The auth, account, VAPID and health routes answer other methods with 405", "[server]")
{
    const std::vector<std::pair<std::string, drogon::HttpMethod>> wrongMethods{
        { "/health", drogon::Post },
        { "/v1/auth/login", drogon::Get },
        { "/v1/auth/logout", drogon::Put },
        { "/v1/auth/register", drogon::Get },
        { "/v1/auth/validate", drogon::Get },
        { "/v1/messages", drogon::Get },
        { "/v1/users/me", drogon::Post },
        { "/v1/users/me", drogon::Get },
        { "/v1/users/me/usage", drogon::Post },
        { "/v1/users/me/usage", drogon::Delete },
        { "/v1/vapid/public-key", drogon::Post },
    };

    for (const auto& [path, method] : wrongMethods)
    {
        INFO(path);
        const HttpResult result = SendRequestTo(path, method, "{}", "");
        CHECK(result.Status == 405);
        CHECK(IsErrorJson(result.Body));
    }
}

TEST_CASE("The OpenAPI descriptions can be read from any website", "[server]")
{
    const drogon::HttpResponsePtr english = SendFromWebsite("/openapi.yaml", drogon::Get, "https://other.example.com");
    CHECK(english->statusCode() == drogon::k200OK);
    CHECK(english->getHeader("access-control-allow-origin") == "*");
    CHECK(english->getHeader("content-type") == "application/yaml; charset=utf-8");
    CHECK(english->getBody() == RenderOpenApi(OpenApiEnglish(), false));

    const drogon::HttpResponsePtr french = SendFromWebsite("/openapi.fr.yaml", drogon::Get, "https://other.example.com");
    CHECK(french->statusCode() == drogon::k200OK);
    CHECK(french->getHeader("access-control-allow-origin") == "*");
    CHECK(french->getBody() == RenderOpenApi(OpenApiFrench(), false));
}

TEST_CASE("An allowed website can call the account, device, messages and VAPID endpoints", "[server]")
{
    const std::vector<std::pair<std::string, std::string>> routes{
        { "/v1/auth/login", "POST" },
        { "/v1/auth/logout", "POST" },
        { "/v1/auth/register", "POST" },
        { "/v1/auth/validate", "POST" },
        { "/v1/users/me", "DELETE" },
        { "/v1/users/me/usage", "GET" },
        { "/v1/devices", "GET, PUT, DELETE" },
        { "/v1/auth/tokens", "GET, POST" },
        { "/v1/auth/tokens/some-id", "DELETE" },
        { "/v1/messages", "POST" },
        { "/v1/vapid/public-key", "GET" },
    };

    for (const auto& [path, method] : routes)
    {
        INFO(path);
        const drogon::HttpResponsePtr preflight = SendFromWebsite(path, drogon::Options, WEBSITE);
        CHECK(preflight->statusCode() == drogon::k204NoContent);
        CHECK(preflight->getHeader("access-control-allow-origin") == WEBSITE);
        CHECK(preflight->getHeader("access-control-allow-methods") == method);
        CHECK(preflight->getHeader("access-control-allow-headers") == "Authorization, Content-Type");
        CHECK(preflight->getHeader("access-control-allow-credentials").empty());
        CHECK(preflight->getHeader("access-control-expose-headers").empty());
    }

    // The website must be able to read errors too
    const drogon::HttpResponsePtr refused = SendFromWebsite("/v1/auth/validate", drogon::Post, WEBSITE);
    CHECK(refused->statusCode() == drogon::k401Unauthorized);
    CHECK(refused->getHeader("access-control-allow-origin") == WEBSITE);
    CHECK(refused->getHeader("vary") == "Origin");

    const drogon::HttpResponsePtr refusedSend = SendFromWebsite("/v1/messages", drogon::Post, WEBSITE);
    CHECK(refusedSend->statusCode() == drogon::k401Unauthorized);
    CHECK(refusedSend->getHeader("access-control-allow-origin") == WEBSITE);

    const drogon::HttpResponsePtr vapidKey = SendFromWebsite("/v1/vapid/public-key", drogon::Get, WEBSITE);
    CHECK(vapidKey->statusCode() == drogon::k200OK);
    CHECK(vapidKey->getHeader("access-control-allow-origin") == WEBSITE);
}

TEST_CASE("Other websites and other endpoints get no CORS headers", "[server]")
{
    const std::vector<std::pair<std::string, std::string>> refused{
        { "/v1/auth/login", "https://other.example.com" },
        { "/v1/auth/login", "null" },
        { "/v1/devices", "https://other.example.com" },
        { "/v1/messages", "https://other.example.com" },
        { "/v1/vapid/public-key", "https://other.example.com" },
        { "/v1/messages/", WEBSITE },
        { OLD_MESSAGES_PATH, WEBSITE },
    };

    for (const auto& [path, origin] : refused)
    {
        INFO(path << " from " << origin);
        const drogon::HttpResponsePtr preflight = SendFromWebsite(path, drogon::Options, origin);
        CHECK(preflight->statusCode() >= drogon::k400BadRequest);
        CHECK(preflight->getHeader("access-control-allow-origin").empty());
    }

    CHECK(SendFromWebsite("/v1/auth/validate", drogon::Post, "https://other.example.com")->getHeader("access-control-allow-origin").empty());
}

TEST_CASE("An allowed website can register and remove a browser", "[server]")
{
    const uuids::uuid alice = uuids::uuid::from_string(ALICE).value();
    // The receiver's key and secret of the example in RFC 8291 section 5
    const std::string subscribeBody = R"({"device_token":"web-browser","platform":"Firefox","extra":{"endpoint":"https://updates.push.services.mozilla.com/wpush/v2/abc","expirationTime":null,"keys":{"p256dh":"BCVxsr7N_eNgVRqvHtD0zTZsEc6-VV-JvLexhqUzORcxaOzi6-AYWXvTBHm4bjyPjs7Vd8pZGH6SRpkNtoIAiw4","auth":"BTBZMqHH6r4Tts7J_aSIgg"}}})";

    const drogon::HttpResponsePtr registered = SendFromWebsite("/v1/devices", drogon::Put, WEBSITE, ALICE_TOKEN, subscribeBody);
    CHECK(registered->statusCode() == drogon::k204NoContent);
    CHECK(registered->getHeader("access-control-allow-origin") == WEBSITE);
    CHECK(TestServer::Instance().Store().FindDevice(alice, "web-browser").has_value());

    const drogon::HttpResponsePtr removed = SendFromWebsite("/v1/devices", drogon::Delete, WEBSITE, ALICE_TOKEN, R"({"device_token":"web-browser"})");
    CHECK(removed->statusCode() == drogon::k204NoContent);
    CHECK(removed->getHeader("access-control-allow-origin") == WEBSITE);
    CHECK_FALSE(TestServer::Instance().Store().FindDevice(alice, "web-browser").has_value());

    // The website must be able to read why a request was refused
    for (const drogon::HttpMethod method : { drogon::Put, drogon::Delete })
    {
        CAPTURE(method);
        const drogon::HttpResponsePtr invalid = SendFromWebsite("/v1/devices", method, WEBSITE, ALICE_TOKEN, "{}");
        CHECK(invalid->statusCode() == drogon::k400BadRequest);
        CHECK(invalid->getHeader("access-control-allow-origin") == WEBSITE);

        const drogon::HttpResponsePtr unauthorized = SendFromWebsite("/v1/devices", method, WEBSITE, "expired-session", R"({"device_token":"web-browser","platform":"android"})");
        CHECK(unauthorized->statusCode() == drogon::k401Unauthorized);
        CHECK(unauthorized->getHeader("access-control-allow-origin") == WEBSITE);
    }
}

TEST_CASE("Only an allowed website is told that it may read the rate limit headers", "[server]")
{
    const drogon::HttpResponsePtr allowed = SendFromWebsite("/v1/auth/validate", drogon::Post, WEBSITE, ALICE_TOKEN);
    CHECK(allowed->statusCode() == drogon::k200OK);
    CHECK(allowed->getHeader("access-control-expose-headers") == EXPOSED_HEADERS);
    CHECK_FALSE(allowed->getHeader("x-ratelimit-limit").empty());

    for (const std::string& origin : { std::string("https://other.example.com"), std::string() })
    {
        INFO("from " << origin);
        const drogon::HttpResponsePtr refused = SendFromWebsite("/v1/auth/validate", drogon::Post, origin, ALICE_TOKEN);
        CHECK(refused->statusCode() == drogon::k200OK);
        CHECK(refused->getHeader("access-control-expose-headers").empty());
        CHECK_FALSE(refused->getHeader("x-ratelimit-limit").empty());
    }
}

TEST_CASE("A website can read its user's usage", "[server]")
{
    const drogon::HttpResponsePtr response = SendFromWebsite("/v1/users/me/usage?granularity=day", drogon::Get, WEBSITE, ALICE_TOKEN);

    CHECK(response->statusCode() == drogon::k200OK);
    CHECK(response->getHeader("access-control-allow-origin") == WEBSITE);
    CHECK(response->getHeader("access-control-expose-headers") == EXPOSED_HEADERS);
    CHECK(response->getHeader("vary") == "Origin");
    CHECK(nlohmann::json::parse(response->getBody()).at("granularity") == "day");
}

TEST_CASE("The usage granularity is read from the query, and the last of a repeated one counts", "[server]")
{
    const drogon::HttpResponsePtr repeated = SendFromWebsite("/v1/users/me/usage?granularity=hour&granularity=month", drogon::Get, WEBSITE, ALICE_TOKEN);
    CHECK(repeated->statusCode() == drogon::k200OK);
    CHECK(nlohmann::json::parse(repeated->getBody()).at("granularity") == "month");

    for (const std::string& query : { std::string(), std::string("?granularity=hour&granularity="), std::string("?granularity"), std::string("?Granularity=hour") })
    {
        INFO(query);
        CHECK(SendFromWebsite("/v1/users/me/usage" + query, drogon::Get, WEBSITE, ALICE_TOKEN)->statusCode() == drogon::k400BadRequest);
    }
}

TEST_CASE("A website can read the headers of a 429", "[server]")
{
    TestServer::Instance().UsageStore().SetCounters(uuids::uuid::from_string(LIMITED_USER).value(), FakeUsageCounters{ .MinuteCalls = FREE_LIMITS.CallsPerMinute });

    const drogon::HttpResponsePtr response = SendFromWebsite("/v1/auth/validate", drogon::Post, WEBSITE, LIMITED_TOKEN);

    CHECK(response->statusCode() == drogon::k429TooManyRequests);
    CHECK(response->getHeader("access-control-allow-origin") == WEBSITE);
    CHECK(response->getHeader("access-control-expose-headers") == EXPOSED_HEADERS);
    CHECK(response->getHeader("x-ratelimit-limit") == "60");
    CHECK(response->getHeader("x-ratelimit-remaining") == "0");
    CHECK_FALSE(response->getHeader("x-ratelimit-reset").empty());
    CHECK_FALSE(response->getHeader("retry-after").empty());
}

TEST_CASE("A body of exactly 64 KB is not refused as too large", "[server]")
{
    CHECK(SendRequestTo("/v1/devices", drogon::Put, std::string(65536, 'a'), ALICE_TOKEN).Status == 400);
}

TEST_CASE("A push reaches a browser over HTTP, encrypted and signed", "[server][webpush]")
{
    TestServer& server = TestServer::Instance();
    const std::shared_ptr<FakePushDeviceStore> store = std::make_shared<FakePushDeviceStore>();
    PushServer pushServer(Options::PushConfig{}, std::make_shared<HttpFcmTransport>(server.Origin(), server.Origin(), server.Loops()), std::make_shared<RedirectingWebPushTransport>(server.Origin(), server.Loops()), CreateTestVapidSigner(), std::make_shared<FakeSessionValidator>(), store, server.TestLogger());
    const uuids::uuid alice = uuids::uuid::from_string(ALICE).value();
    store->SeedDevice(alice, PushDevice{ .DeviceName = "unknown", .DeviceToken = "browser", .Platform = "web", .LastSeen = std::chrono::system_clock::now(), .Subscription = TestSubscription("https://fcm.googleapis.com/mock/push/a%41b:c?x=%2F&y=1+2") });
    static_cast<void>(server.PushService().TakeRequests());

    const std::expected<SendSummary, Error> summary = drogon::sync_wait(pushServer.SendToUser(alice, PushData{ { "type", "new_mail" }, { "from_name", "Bob \"B\"" } }, std::string()));

    REQUIRE(summary.has_value());
    CHECK(summary->Sent == 1);
    const std::vector<ReceivedPush> requests = server.PushService().TakeRequests();
    REQUIRE(requests.size() == 1);
    const ReceivedPush& request = requests.front();
    CHECK(request.Method == drogon::Post);
    CHECK(request.Path == "/mock/push/a%41b:c"); // still escaped, as the browser gave it
    CHECK(request.Query == "x=%2F&y=1+2");
    CHECK(request.Authorization.starts_with("vapid t="));
    CHECK(request.Authorization.ends_with(std::string(", k=") + TEST_VAPID_PUBLIC_KEY));
    CHECK(request.Ttl == "2419200");
    CHECK(request.Urgency == "high");
    CHECK(request.ContentEncoding == "aes128gcm");
    CHECK(request.ContentType.starts_with("application/octet-stream"));
    const std::optional<std::string> plaintext = DecryptWebPushBody(std::vector<uint8_t>(request.Body.begin(), request.Body.end()));
    REQUIRE(plaintext.has_value());
    CHECK(nlohmann::json::parse(*plaintext) == nlohmann::json{ { "type", "new_mail" }, { "from_name", "Bob \"B\"" } });
}

TEST_CASE("HttpWebPushTransport finishes a request whose origin was dropped while it waited", "[server][webpush]")
{
    TestServer& server = TestServer::Instance();
    // The same server under a second name, so that it is another origin
    const std::string otherOrigin = "http://localhost" + server.Origin().substr(server.Origin().rfind(':'));
    HttpWebPushTransport transport(server.Loops(), 1);

    std::future<int32_t> held = StartPush(transport, server.Origin(), "/mock/push/held");
    WaitUntilHeld();
    CHECK(StartPush(transport, otherOrigin, "/mock/push/ok").get() == 201);
    server.PushService().AnswerHeld();

    CHECK(held.get() == 201);
}

TEST_CASE("HttpWebPushTransport finishes a request that fails after its origin was dropped", "[server][webpush]")
{
    TestServer& server = TestServer::Instance();
    const std::string otherOrigin = "http://localhost" + server.Origin().substr(server.Origin().rfind(':'));
    HttpWebPushTransport transport(server.Loops(), 1, 1.0);

    // A request that times out makes the clients of its origin replace one of them, after they were dropped
    std::future<int32_t> held = StartPush(transport, server.Origin(), "/mock/push/held");
    WaitUntilHeld();
    CHECK(StartPush(transport, otherOrigin, "/mock/push/ok").get() == 201);

    CHECK(held.get() == 0);
    server.PushService().AnswerHeld(); // too late for the request, but the server is not left waiting
}

TEST_CASE("HttpWebPushTransport copes with origins that push each other out", "[server][webpush][threading]")
{
    TestServer& server = TestServer::Instance();
    const std::string otherOrigin = "http://localhost" + server.Origin().substr(server.Origin().rfind(':'));
    HttpWebPushTransport transport(server.Loops(), 1);

    std::vector<std::future<int32_t>> statuses;
    statuses.reserve(100);
    for (int i = 0; i < 100; ++i)
    {
        statuses.push_back(StartPush(transport, i % 2 == 0 ? server.Origin() : otherOrigin, "/mock/push/ok"));
    }

    for (std::future<int32_t>& status : statuses)
    {
        CHECK(status.get() == 201);
    }
    static_cast<void>(server.PushService().TakeRequests());
}

} // namespace QuikPush::Tests

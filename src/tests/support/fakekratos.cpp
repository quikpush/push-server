// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

// NOLINTBEGIN
#include <tests/support/fakekratos.hpp>

#include <asio.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <iterator>
#include <map>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace QuikPush::Tests
{

class FakeKratos::Impl final
{
public:
    Impl()
        : m_Acceptor(m_IoContext, asio::ip::tcp::endpoint(asio::ip::address_v4::loopback(), 0))
        , m_Url("http://127.0.0.1:" + std::to_string(m_Acceptor.local_endpoint().port()))
    {
        Accept();
        m_Thread = std::thread([this]() { m_IoContext.run(); });
    }

    ~Impl()
    {
        m_IoContext.stop();
        m_Thread.join();
    }

    Impl(const Impl&) = delete;
    Impl& operator=(const Impl&) = delete;
    Impl(Impl&&) = delete;
    Impl& operator=(Impl&&) = delete;

    [[nodiscard]] const std::string& Url() const { return m_Url; }

    void AddSession(const std::string& sessionToken, const std::string& identityId)
    {
        const std::scoped_lock lock(m_Lock);
        m_Sessions.insert_or_assign(sessionToken, identityId);
        m_Identities.try_emplace(identityId);
    }

    void SetUnavailable(bool isUnavailable)
    {
        const std::scoped_lock lock(m_Lock);
        m_IsUnavailable = isUnavailable;
    }

    void AddIdentity(const std::string& identityId, const std::string& username, const std::string& password)
    {
        const std::scoped_lock lock(m_Lock);
        FakeIdentity identity;
        identity.Username = username;
        identity.Password = password;
        m_Identities.insert_or_assign(identityId, identity);
    }

    void FailRequests(const std::string& method, const std::string& pathPrefix, int statusCode, const std::string& message)
    {
        const std::scoped_lock lock(m_Lock);
        m_Failures.push_back(Failure{ method, pathPrefix, statusCode, message });
    }

    void ClearFailures()
    {
        const std::scoped_lock lock(m_Lock);
        m_Failures.clear();
    }

    [[nodiscard]] bool HasIdentity(const std::string& identityId) const
    {
        const std::scoped_lock lock(m_Lock);
        return m_Identities.contains(identityId);
    }

    [[nodiscard]] bool HasSession(const std::string& sessionToken) const
    {
        const std::scoped_lock lock(m_Lock);
        return m_Sessions.contains(sessionToken);
    }

    [[nodiscard]] std::vector<RecordedKratosRequest> GetRequests() const
    {
        const std::scoped_lock lock(m_Lock);
        return m_Requests;
    }

private:
    struct FakeIdentity
    {
        std::string Username; // empty for an identity only known through AddSession
        std::string Password;
        std::string RecoveryEmail;
    };

    struct Failure
    {
        std::string Method;
        std::string PathPrefix;
        int StatusCode = 0;
        std::string Message;
    };

    void Accept()
    {
        m_Acceptor.async_accept([this](const asio::error_code& error, asio::ip::tcp::socket socket) {
            if (!error)
            {
                Answer(socket);
            }
            Accept();
        });
    }

    void Answer(asio::ip::tcp::socket& socket)
    {
        asio::error_code error;
        std::string request;
        const size_t headerSize = asio::read_until(socket, asio::dynamic_buffer(request), "\r\n\r\n", error);
        if (error)
        {
            return;
        }

        // read_until may already have read part of the body; read the rest before answering, because closing a socket with unread input resets the connection on Windows
        const size_t contentLength = ReadContentLength(request.substr(0, headerSize));
        const size_t haveBody = request.size() - headerSize;
        if (haveBody < contentLength)
        {
            asio::read(socket, asio::dynamic_buffer(request), asio::transfer_exactly(contentLength - haveBody), error);
            if (error)
            {
                return;
            }
        }

        const std::string headers = request.substr(0, headerSize);
        const std::string body = request.substr(headerSize, contentLength);

        asio::write(socket, asio::buffer(CreateResponse(headers, body)), error);
        socket.shutdown(asio::ip::tcp::socket::shutdown_both, error);
    }

    [[nodiscard]] std::string CreateResponse(const std::string& request, const std::string& body)
    {
        const size_t methodEnd = request.find(' ');
        const size_t targetEnd = request.find(' ', methodEnd + 1);
        const std::string method = request.substr(0, methodEnd);
        const std::string target = methodEnd == std::string::npos ? std::string() : request.substr(methodEnd + 1, targetEnd - methodEnd - 1);
        const std::string path = target.substr(0, target.find('?'));

        const std::scoped_lock lock(m_Lock);
        m_Requests.push_back(RecordedKratosRequest{ method, target, body });

        if (m_IsUnavailable)
        {
            return CreateErrorResponse(503, "Service Unavailable");
        }

        for (const Failure& failure : m_Failures)
        {
            if (failure.Method == method && target.starts_with(failure.PathPrefix))
            {
                return CreateErrorResponse(failure.StatusCode, failure.Message);
            }
        }

        if (method == "GET" && path == "/sessions/whoami")
        {
            return CreateWhoAmIResponse(ReadSessionToken(request));
        }
        if (method == "GET" && path == "/self-service/login/api")
        {
            nlohmann::ordered_json flow;
            flow["id"] = "fake-flow";
            flow["type"] = "api";
            return CreateJsonResponse(200, "OK", flow.dump());
        }
        if (method == "POST" && path == "/self-service/login")
        {
            return CreateLoginResponse(body);
        }
        if (method == "POST" && path == "/admin/identities")
        {
            return CreateIdentityResponse(body);
        }
        if (method == "DELETE" && path.starts_with("/admin/identities/"))
        {
            return CreateDeleteIdentityResponse(path.substr(std::string_view("/admin/identities/").size()));
        }
        if (method == "DELETE" && path.starts_with("/admin/sessions/"))
        {
            return CreateDeleteSessionResponse(path.substr(std::string_view("/admin/sessions/").size()));
        }

        return CreateErrorResponse(404, "Not Found");
    }

    // The callers below hold m_Lock.

    [[nodiscard]] std::string CreateWhoAmIResponse(const std::string& sessionToken) const
    {
        const std::map<std::string, std::string>::const_iterator session = m_Sessions.find(sessionToken);
        if (session == m_Sessions.end())
        {
            return CreateErrorResponse(401, "Unauthorized");
        }

        // "id" must come first: KratosClient takes the first "id" string in the text as the session id
        return CreateJsonResponse(200, "OK", CreateSessionJson(sessionToken, session->second).dump());
    }

    [[nodiscard]] nlohmann::ordered_json CreateSessionJson(const std::string& sessionToken, const std::string& identityId) const
    {
        nlohmann::ordered_json session;
        session["id"] = "session-of-" + sessionToken;
        session["active"] = true;
        session["identity"]["id"] = identityId;
        const std::map<std::string, FakeIdentity>::const_iterator identity = m_Identities.find(identityId);
        if (identity != m_Identities.end() && !identity->second.Username.empty())
        {
            session["identity"]["traits"]["username"] = identity->second.Username;
        }
        return session;
    }

    [[nodiscard]] std::string CreateLoginResponse(const std::string& body)
    {
        const nlohmann::json request = nlohmann::json::parse(body, nullptr, false);
        if (request.is_discarded() || !request.is_object())
        {
            return CreateErrorResponse(400, "Bad Request");
        }

        const std::string username = GetString(request, "identifier");
        const std::string password = GetString(request, "password");
        for (const std::pair<const std::string, FakeIdentity>& identity : m_Identities)
        {
            if (!identity.second.Username.empty() && identity.second.Username == username && identity.second.Password == password)
            {
                const std::string sessionToken = username + "-login";
                m_Sessions.insert_or_assign(sessionToken, identity.first);

                nlohmann::ordered_json answer;
                answer["session_token"] = sessionToken;
                answer["session"] = CreateSessionJson(sessionToken, identity.first);
                return CreateJsonResponse(200, "OK", answer.dump());
            }
        }

        nlohmann::ordered_json message;
        message["id"] = 4000006;
        message["text"] = "The provided credentials are invalid, check for spelling mistakes in your password or username, email address, or phone number.";
        message["type"] = "error";
        nlohmann::ordered_json flow;
        flow["id"] = "fake-flow";
        flow["ui"]["messages"] = nlohmann::ordered_json::array({ message });
        return CreateJsonResponse(400, "Bad Request", flow.dump());
    }

    [[nodiscard]] std::string CreateIdentityResponse(const std::string& body)
    {
        const nlohmann::json request = nlohmann::json::parse(body, nullptr, false);
        if (request.is_discarded() || !request.is_object())
        {
            return CreateErrorResponse(400, "Bad Request");
        }

        const nlohmann::json* traits = FindObject(request, "traits");
        const nlohmann::json* credentials = traits == nullptr ? nullptr : FindObject(request, "credentials");
        const nlohmann::json* passwordCredential = credentials == nullptr ? nullptr : FindObject(*credentials, "password");
        const nlohmann::json* config = passwordCredential == nullptr ? nullptr : FindObject(*passwordCredential, "config");
        if (config == nullptr)
        {
            return CreateErrorResponse(400, "Bad Request");
        }

        FakeIdentity identity;
        identity.Username = GetString(*traits, "username");
        identity.RecoveryEmail = GetString(*traits, "recovery_email");
        identity.Password = GetString(*config, "password");
        if (identity.Username.empty() || identity.Password.empty())
        {
            return CreateErrorResponse(400, "Bad Request");
        }

        for (const std::pair<const std::string, FakeIdentity>& existing : m_Identities)
        {
            if (existing.second.Username == identity.Username)
            {
                return CreateKratosErrorResponse(409, "Conflict", "This identity conflicts with another identity that already exists.", "Conflict");
            }
        }

        ++m_LastIdentityNumber;
        const std::string number = std::to_string(m_LastIdentityNumber);
        const std::string identityId = "00000000-0000-4000-8000-" + std::string(12 - std::min<size_t>(12, number.size()), '0') + number;
        m_Identities.insert_or_assign(identityId, identity);

        nlohmann::ordered_json answer;
        answer["id"] = identityId;
        answer["schema_id"] = "default";
        answer["state"] = "active";
        answer["traits"]["username"] = identity.Username;
        answer["traits"]["recovery_email"] = identity.RecoveryEmail;
        return CreateJsonResponse(201, "Created", answer.dump());
    }

    [[nodiscard]] std::string CreateDeleteIdentityResponse(const std::string& identityId)
    {
        if (identityId.empty() || identityId.find('/') != std::string::npos || m_Identities.erase(identityId) == 0)
        {
            return CreateKratosErrorResponse(404, "Not Found", "The requested resource could not be found", "Unable to locate the resource");
        }

        for (std::map<std::string, std::string>::iterator session = m_Sessions.begin(); session != m_Sessions.end();)
        {
            session = session->second == identityId ? m_Sessions.erase(session) : std::next(session);
        }
        return "HTTP/1.1 204 No Content\r\nConnection: close\r\n\r\n";
    }

    [[nodiscard]] std::string CreateDeleteSessionResponse(const std::string& sessionId)
    {
        constexpr std::string_view prefix = "session-of-";
        if (sessionId.starts_with(prefix))
        {
            const std::map<std::string, std::string>::const_iterator session = m_Sessions.find(sessionId.substr(prefix.size()));
            if (session != m_Sessions.end())
            {
                m_Sessions.erase(session);
                return "HTTP/1.1 204 No Content\r\nConnection: close\r\n\r\n";
            }
        }
        return CreateKratosErrorResponse(404, "Not Found", "The requested resource could not be found", "Unable to locate the resource");
    }

    [[nodiscard]] static std::string CreateJsonResponse(int code, const std::string& statusText, const std::string& body)
    {
        return "HTTP/1.1 " + std::to_string(code) + " " + statusText + "\r\nConnection: close\r\n\r\n" + body;
    }

    [[nodiscard]] static std::string CreateKratosErrorResponse(int code, const std::string& status, const std::string& reason, const std::string& message)
    {
        nlohmann::ordered_json body;
        body["error"]["code"] = code;
        body["error"]["status"] = status;
        body["error"]["reason"] = reason;
        body["error"]["message"] = message;
        return CreateJsonResponse(code, status, body.dump());
    }

    [[nodiscard]] static std::string GetString(const nlohmann::json& object, const std::string& key)
    {
        const nlohmann::json::const_iterator value = object.find(key);
        if (value == object.end() || !value->is_string())
        {
            return {};
        }
        return value->get<std::string>();
    }

    [[nodiscard]] static const nlohmann::json* FindObject(const nlohmann::json& parent, const std::string& key)
    {
        const nlohmann::json::const_iterator value = parent.find(key);
        if (value == parent.end() || !value->is_object())
        {
            return nullptr;
        }
        return &*value;
    }

    [[nodiscard]] static size_t ReadContentLength(const std::string& headers)
    {
        std::string lower = headers;
        for (char& character : lower)
        {
            character = static_cast<char>(std::tolower(static_cast<unsigned char>(character)));
        }

        constexpr std::string_view header = "\r\ncontent-length:";
        const size_t headerStart = lower.find(header);
        if (headerStart == std::string::npos)
        {
            return 0;
        }

        const size_t start = headerStart + header.size();
        const std::string value = lower.substr(start, lower.find("\r\n", start) - start);
        size_t length = 0;
        for (const char character : value)
        {
            if (character >= '0' && character <= '9')
            {
                length = length * 10 + static_cast<size_t>(character - '0');
            }
        }
        return length;
    }

    [[nodiscard]] static std::string CreateErrorResponse(int code, const std::string& message)
    {
        nlohmann::json body;
        body["error"]["code"] = code;
        body["error"]["message"] = message;
        return "HTTP/1.1 " + std::to_string(code) + " " + message + "\r\nConnection: close\r\n\r\n" + body.dump();
    }

    [[nodiscard]] static std::string ReadSessionToken(const std::string& request)
    {
        constexpr std::string_view header = "\r\nX-Session-Token: ";
        const size_t headerStart = request.find(header);
        if (headerStart == std::string::npos)
        {
            return {};
        }

        const size_t start = headerStart + header.size();
        return request.substr(start, request.find("\r\n", start) - start);
    }

    asio::io_context m_IoContext;
    asio::ip::tcp::acceptor m_Acceptor;
    std::string m_Url;
    mutable std::mutex m_Lock; // guards everything below except m_Thread
    std::map<std::string, std::string> m_Sessions; // session token to identity id
    std::map<std::string, FakeIdentity> m_Identities;
    std::vector<Failure> m_Failures;
    std::vector<RecordedKratosRequest> m_Requests;
    int m_LastIdentityNumber = 0;
    bool m_IsUnavailable = false;
    std::thread m_Thread;
};

FakeKratos::FakeKratos()
    : m_Impl(std::make_unique<Impl>())
{
}

FakeKratos::~FakeKratos() = default;

std::string FakeKratos::Url() const
{
    return m_Impl->Url();
}

void FakeKratos::AddSession(const std::string& sessionToken, const std::string& identityId)
{
    m_Impl->AddSession(sessionToken, identityId);
}

void FakeKratos::SetUnavailable(bool isUnavailable)
{
    m_Impl->SetUnavailable(isUnavailable);
}

void FakeKratos::AddIdentity(const std::string& identityId, const std::string& username, const std::string& password)
{
    m_Impl->AddIdentity(identityId, username, password);
}

void FakeKratos::FailRequests(const std::string& method, const std::string& pathPrefix, int statusCode, const std::string& message)
{
    m_Impl->FailRequests(method, pathPrefix, statusCode, message);
}

void FakeKratos::ClearFailures()
{
    m_Impl->ClearFailures();
}

bool FakeKratos::HasIdentity(const std::string& identityId) const
{
    return m_Impl->HasIdentity(identityId);
}

bool FakeKratos::HasSession(const std::string& sessionToken) const
{
    return m_Impl->HasSession(sessionToken);
}

std::vector<RecordedKratosRequest> FakeKratos::GetRequests() const
{
    return m_Impl->GetRequests();
}

} // namespace QuikPush::Tests
// NOLINTEND

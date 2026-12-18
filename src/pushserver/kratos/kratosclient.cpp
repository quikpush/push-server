// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#include <pushserver/kratos/kratosclient.hpp>

#include <asio.hpp>
#include <asio/ssl.hpp>
#include <fmt/format.h>
#include <nlohmann/json.hpp>

#include <map>
#include <regex>
#include <sstream>

namespace QuikPush
{

// Simple HTTP response structure
struct HttpResponse
{
    int StatusCode = 0;
    std::string Body;
    std::map<std::string, std::string> Headers;

    bool IsSuccess() const
    {
        return StatusCode >= 200 && StatusCode < 300;
    }
};

class KratosClient::Impl
{
public:
    std::string AdminUrl;
    std::string PublicUrl;
    asio::io_context IoContext;

    Impl(const std::string& adminUrl, const std::string& publicUrl)
        : AdminUrl(adminUrl)
        , PublicUrl(publicUrl)
    {
        // Remove trailing slashes
        while (!AdminUrl.empty() && AdminUrl.back() == '/')
        {
            AdminUrl.pop_back();
        }
        while (!PublicUrl.empty() && PublicUrl.back() == '/')
        {
            PublicUrl.pop_back();
        }
    }

    // Parse URL into components
    struct UrlParts
    {
        std::string Scheme;
        std::string Host;
        std::string Port;
        std::string Path;
    };

    static UrlParts ParseUrl(const std::string& url)
    {
        UrlParts parts;
        const std::regex urlRegex(R"(^(https?)://([^:/]+)(?::(\d+))?(.*)$)");
        std::smatch match;

        if (std::regex_match(url, match, urlRegex))
        {
            parts.Scheme = match[1];
            parts.Host = match[2];
            const std::string defaultPort = parts.Scheme == "https" ? "443" : "80";
            parts.Port = match[3].matched ? match[3].str() : defaultPort;
            parts.Path = match[4].matched ? match[4].str() : "/";
            if (parts.Path.empty())
            {
                parts.Path = "/";
            }
        }

        return parts;
    }

    // Perform HTTP request
    HttpResponse DoRequest(const std::string& baseUrl, const std::string& method, const std::string& path, const std::string& body = "", const std::map<std::string, std::string>& headers = {})
    {
        HttpResponse response;

        try
        {
            const UrlParts parts = ParseUrl(baseUrl + path);

            asio::ip::tcp::resolver resolver(IoContext);
            const asio::ip::tcp::resolver::results_type endpoints = resolver.resolve(parts.Host, parts.Port);

            asio::ip::tcp::socket socket(IoContext);
            asio::connect(socket, endpoints);

            // Build HTTP request
            std::ostringstream request;
            request << method << " " << parts.Path << " HTTP/1.1\r\n";
            request << "Host: " << parts.Host << "\r\n";
            request << "Accept: application/json\r\n";
            request << "Content-Type: application/json\r\n";

            for (const std::pair<const std::string, std::string>& header : headers)
            {
                request << header.first << ": " << header.second << "\r\n";
            }

            if (!body.empty())
            {
                request << "Content-Length: " << body.size() << "\r\n";
            }

            request << "Connection: close\r\n";
            request << "\r\n";

            if (!body.empty())
            {
                request << body;
            }

            std::string requestStr = request.str();
            asio::write(socket, asio::buffer(requestStr));

            // Read response
            asio::streambuf responseBuffer;
            asio::error_code ec;

            // Read until we have headers
            asio::read_until(socket, responseBuffer, "\r\n\r\n", ec);

            std::istream responseStream(&responseBuffer);
            std::string httpVersion;
            responseStream >> httpVersion;
            responseStream >> response.StatusCode;

            std::string statusMessage;
            std::getline(responseStream, statusMessage);

            // Parse headers
            std::string header;
            // size_t contentLength = 0;
            while (std::getline(responseStream, header) && header != "\r")
            {
                const size_t colonPos = header.find(':');
                if (colonPos != std::string::npos)
                {
                    const std::string name = header.substr(0, colonPos);
                    std::string value = header.substr(colonPos + 2);
                    if (!value.empty() && value.back() == '\r')
                    {
                        value.pop_back();
                    }
                    response.Headers[name] = value;

//                     if (name == "Content-Length")
//                     {
//                         contentLength = std::stoul(value);
//                     }
                }
            }

            // Read body
            std::ostringstream bodyStream;

            // First, output what we already have in the buffer
            if (responseBuffer.size() > 0)
            {
                bodyStream << &responseBuffer;
            }

            // Read remaining content
            while (asio::read(socket, responseBuffer, asio::transfer_at_least(1), ec))
            {
                bodyStream << &responseBuffer;
            }

            response.Body = bodyStream.str();
        }
        catch (const std::exception& e)
        {
            response.StatusCode = 0;
            nlohmann::json json;
            json["error"] = e.what();
            response.Body = json.dump();
        }

        return response;
    }

    // JSON helpers (simplified - in production use nlohmann-json)

    static std::string ExtractJsonString(const std::string& json, const std::string& key)
    {
        const std::string pattern = fmt::format("\"{}\"\\s*:\\s*\"([^\"]*)\"", key);
        const std::regex re(pattern);
        std::smatch match;
        if (std::regex_search(json, match, re))
        {
            return match[1];
        }
        return "";
    }

    static int32_t ExtractJsonInt(const std::string& json, const std::string& key)
    {
        const std::string pattern = fmt::format("\"{}\"\\s*:\\s*(-?\\d+)", key);
        const std::regex re(pattern);
        std::smatch match;
        if (std::regex_search(json, match, re))
        {
            return std::stoi(match[1]);
        }
        return 0;
    }

    static bool ExtractJsonBool(const std::string& json, const std::string& key)
    {
        const std::string pattern = fmt::format("\"{}\"\\s*:\\s*(true|false)", key);
        const std::regex re(pattern);
        std::smatch match;
        if (std::regex_search(json, match, re))
        {
            return match[1] == "true";
        }
        return false;
    }

    static std::string ExtractJsonObject(const std::string& json, const std::string& key)
    {
        const std::string searchKey = fmt::format("\"{}\":", key);
        size_t pos = json.find(searchKey);
        if (pos == std::string::npos)
        {
            return "";
        }

        pos += searchKey.size();
        while (pos < json.size() && std::isspace(json[pos]))
        {
            ++pos;
        }

        if (pos >= json.size() || json[pos] != '{')
        {
            return "";
        }

        int depth = 0;
        const size_t start = pos;
        for (; pos < json.size(); ++pos)
        {
            if (json[pos] == '{')
            {
                ++depth;
            }
            else if (json[pos] == '}')
            {
                --depth;
                if (depth == 0)
                {
                    return json.substr(start, pos - start + 1);
                }
            }
        }

        return "";
    }

    KratosIdentity ParseIdentity(const std::string& json)
    {
        KratosIdentity identity;
        identity.Id = ExtractJsonString(json, "id");
        identity.SchemaId = ExtractJsonString(json, "schema_id");
        identity.State = ExtractJsonString(json, "state");
        identity.CreatedAt = ExtractJsonString(json, "created_at");
        identity.UpdatedAt = ExtractJsonString(json, "updated_at");

        const std::string traits = ExtractJsonObject(json, "traits");
        if (!traits.empty())
        {
            identity.Traits.Username = ExtractJsonString(traits, "username");
            identity.Traits.DisplayName = ExtractJsonString(traits, "display_name");
            identity.Traits.RecoveryEmail = ExtractJsonString(traits, "recovery_email");
            identity.Traits.AccountMode = ExtractJsonInt(traits, "account_mode");
        }

        const std::string metadata = ExtractJsonObject(json, "metadata_public");
        if (!metadata.empty())
        {
            identity.MetadataPublic.EncryptedKek = ExtractJsonString(metadata, "encrypted_kek");
            identity.MetadataPublic.EncryptedKekService = ExtractJsonString(metadata, "encrypted_kek_service");
            identity.MetadataPublic.MasterKeySalt = ExtractJsonString(metadata, "master_key_salt");
            identity.MetadataPublic.IngestPublicKey = ExtractJsonString(metadata, "ingest_public_key");
            identity.MetadataPublic.EncryptedIngestPrivateKey = ExtractJsonString(metadata, "encrypted_ingest_private_key");
            // Arrays use nlohmann for parsing
            try
            {
                nlohmann::json metaJson = nlohmann::json::parse(metadata);
                if (metaJson.contains("recovery_code_hashes") && metaJson["recovery_code_hashes"].is_array())
                {
                    for (const auto& h : metaJson["recovery_code_hashes"])
                    {
                        if (h.is_string())
                        {
                            identity.MetadataPublic.RecoveryCodeHashes.push_back(h.get<std::string>());
                        }
                    }
                }
                if (metaJson.contains("encrypted_kek_backups") && metaJson["encrypted_kek_backups"].is_array())
                {
                    for (const auto& b : metaJson["encrypted_kek_backups"])
                    {
                        if (b.is_string())
                        {
                            identity.MetadataPublic.EncryptedKekBackups.push_back(b.get<std::string>());
                        }
                    }
                }
            }
            catch (...)
            {
            }
        }

        return identity;
    }

    KratosSession ParseSession(const std::string& json)
    {
        KratosSession session;
        session.Id = ExtractJsonString(json, "id");
        session.Token = ExtractJsonString(json, "session_token");
        session.Active = ExtractJsonBool(json, "active");
        session.ExpiresAt = ExtractJsonString(json, "expires_at");
        session.AuthenticatedAt = ExtractJsonString(json, "authenticated_at");
        session.IssuedAt = ExtractJsonString(json, "issued_at");

        const std::string identityJson = ExtractJsonObject(json, "identity");
        if (!identityJson.empty())
        {
            session.Identity = ParseIdentity(identityJson);
        }

        return session;
    }

    KratosError ParseError(const std::string& json)
    {
        KratosError error;
        error.Code = ExtractJsonInt(json, "code");
        error.Status = ExtractJsonString(json, "status");
        error.Reason = ExtractJsonString(json, "reason");
        error.Message = ExtractJsonString(json, "message");

        if (error.Message.empty())
        {
            error.Message = ExtractJsonString(json, "error");
        }

        return error;
    }
};

KratosClient::KratosClient(const std::string& adminUrl, const std::string& publicUrl)
    : m_Impl(std::make_unique<Impl>(adminUrl, publicUrl))
{
}

KratosClient::~KratosClient() = default;

KratosClient::KratosClient(KratosClient&&) noexcept = default;
KratosClient& KratosClient::operator=(KratosClient&&) noexcept = default;

KratosResult<KratosIdentity> KratosClient::CreateIdentity(const std::string& username, const std::string& password, const std::string& recoveryEmail, int32_t mode)
{
    KratosResult<KratosIdentity> result;

    nlohmann::json body;
    body["schema_id"] = "default";
    body["traits"]["username"] = username;
    body["traits"]["recovery_email"] = recoveryEmail;
    body["traits"]["account_mode"] = mode;
    body["credentials"]["password"]["config"]["password"] = password;
    body["state"] = "active";

    const HttpResponse response = m_Impl->DoRequest(m_Impl->AdminUrl, "POST", "/admin/identities", body.dump());

    if (response.IsSuccess())
    {
        result.Value = m_Impl->ParseIdentity(response.Body);
    }
    else
    {
        result.Error = m_Impl->ParseError(response.Body);
        if (result.Error.Code == 0)
        {
            result.Error.Code = response.StatusCode;
        }
    }

    return result;
}

KratosResult<KratosIdentity> KratosClient::GetIdentity(const std::string& identityId)
{
    KratosResult<KratosIdentity> result;

    const HttpResponse response = m_Impl->DoRequest(m_Impl->AdminUrl, "GET", fmt::format("/admin/identities/{}", identityId));

    if (response.IsSuccess())
    {
        result.Value = m_Impl->ParseIdentity(response.Body);
    }
    else
    {
        result.Error = m_Impl->ParseError(response.Body);
        if (result.Error.Code == 0)
        {
            result.Error.Code = response.StatusCode;
        }
    }

    return result;
}

KratosResult<KratosIdentity> KratosClient::GetIdentityByUsername(const std::string& username)
{
    KratosResult<KratosIdentity> result;

    // Kratos doesn't have direct username lookup, need to list and filter
    // In production, use a database index or cache
    HttpResponse response = m_Impl->DoRequest(m_Impl->AdminUrl, "GET", fmt::format("/admin/identities?credentials_identifier={}", username));

    if (response.IsSuccess())
    {
        // Response is an array, find matching identity
        // Simplified: assume first match
        if (response.Body.find("\"id\"") != std::string::npos)
        {
            // Extract first identity from array
            const size_t start = response.Body.find('{');
            if (start != std::string::npos)
            {
                int depth = 0;
                size_t end = start;
                for (size_t i = start; i < response.Body.size(); ++i)
                {
                    if (response.Body[i] == '{')
                    {
                        ++depth;
                    }
                    else if (response.Body[i] == '}')
                    {
                        --depth;
                        if (depth == 0)
                        {
                            end = i;
                            break;
                        }
                    }
                }
                const std::string identityJson = response.Body.substr(start, end - start + 1);
                result.Value = m_Impl->ParseIdentity(identityJson);
            }
        }

        if (!result.Value.has_value())
        {
            result.Error.Code = 404;
            result.Error.Message = "Identity not found";
        }
    }
    else
    {
        result.Error = m_Impl->ParseError(response.Body);
        if (result.Error.Code == 0)
        {
            result.Error.Code = response.StatusCode;
        }
    }

    return result;
}

KratosResult<KratosIdentity> KratosClient::UpdateIdentityTraits(const std::string& identityId, const KratosTraits& traits)
{
    KratosResult<KratosIdentity> result;

    nlohmann::json body;
    body["schema_id"] = "default";
    body["traits"]["username"] = traits.Username;
    body["traits"]["display_name"] = traits.DisplayName;
    body["traits"]["recovery_email"] = traits.RecoveryEmail;
    body["traits"]["account_mode"] = traits.AccountMode;

    const HttpResponse response = m_Impl->DoRequest(m_Impl->AdminUrl, "PUT", fmt::format("/admin/identities/{}", identityId), body.dump());

    if (response.IsSuccess())
    {
        result.Value = m_Impl->ParseIdentity(response.Body);
    }
    else
    {
        result.Error = m_Impl->ParseError(response.Body);
        if (result.Error.Code == 0)
        {
            result.Error.Code = response.StatusCode;
        }
    }

    return result;
}

KratosResult<KratosIdentity> KratosClient::UpdateIdentityMetadata(const std::string& identityId, const KratosMetadataPublic& metadata)
{
    KratosResult<KratosIdentity> result;

    // First get current identity to preserve traits
    const KratosResult<KratosIdentity> current = GetIdentity(identityId);
    if (!current.Success())
    {
        result.Error = current.Error;
        return result;
    }

    nlohmann::json body;
    body["schema_id"] = "default";
    body["traits"]["username"] = current->Traits.Username;
    body["traits"]["display_name"] = current->Traits.DisplayName;
    body["traits"]["recovery_email"] = current->Traits.RecoveryEmail;
    body["traits"]["account_mode"] = current->Traits.AccountMode;
    body["metadata_public"]["encrypted_kek"] = metadata.EncryptedKek;
    body["metadata_public"]["encrypted_kek_backups"] = metadata.EncryptedKekBackups;
    body["metadata_public"]["encrypted_kek_service"] = metadata.EncryptedKekService;
    body["metadata_public"]["master_key_salt"] = metadata.MasterKeySalt;
    body["metadata_public"]["ingest_public_key"] = metadata.IngestPublicKey;
    body["metadata_public"]["encrypted_ingest_private_key"] = metadata.EncryptedIngestPrivateKey;
    body["metadata_public"]["deks"] = metadata.Deks;
    body["metadata_public"]["recovery_code_hashes"] = metadata.RecoveryCodeHashes;

    const HttpResponse response = m_Impl->DoRequest(
        m_Impl->AdminUrl, "PUT",
        fmt::format("/admin/identities/{}", identityId), body.dump());

    if (response.IsSuccess())
    {
        result.Value = m_Impl->ParseIdentity(response.Body);
    }
    else
    {
        result.Error = m_Impl->ParseError(response.Body);
        if (result.Error.Code == 0)
        {
            result.Error.Code = response.StatusCode;
        }
    }

    return result;
}

KratosResult<bool> KratosClient::DeleteIdentity(const std::string& identityId)
{
    KratosResult<bool> result;

    const HttpResponse response = m_Impl->DoRequest(m_Impl->AdminUrl, "DELETE", fmt::format("/admin/identities/{}", identityId));

    if (response.StatusCode == 204 || response.IsSuccess())
    {
        result.Value = true;
    }
    else
    {
        result.Value = false;
        result.Error = m_Impl->ParseError(response.Body);
        if (result.Error.Code == 0)
        {
            result.Error.Code = response.StatusCode;
        }
    }

    return result;
}

KratosResult<std::vector<KratosIdentity>> KratosClient::ListIdentities(int32_t perPage, int32_t page)
{
    KratosResult<std::vector<KratosIdentity>> result;
    result.Value = std::vector<KratosIdentity>();

    HttpResponse response = m_Impl->DoRequest(m_Impl->AdminUrl, "GET", fmt::format("/admin/identities?per_page={}&page={}", perPage, page));

    if (response.IsSuccess())
    {
        // Parse array of identities
        // Simplified parsing - in production use proper JSON library
        size_t pos = 0;
        while ((pos = response.Body.find("{\"id\"", pos)) != std::string::npos)
        {
            int depth = 0;
            const size_t start = pos;
            for (size_t i = pos; i < response.Body.size(); ++i)
            {
                if (response.Body[i] == '{')
                {
                    ++depth;
                }
                else if (response.Body[i] == '}')
                {
                    --depth;
                    if (depth == 0)
                    {
                        const std::string identityJson = response.Body.substr(start, i - start + 1);
                        result.Value->push_back(m_Impl->ParseIdentity(identityJson));
                        pos = i + 1;
                        break;
                    }
                }
            }
        }
    }
    else
    {
        result.Error = m_Impl->ParseError(response.Body);
        if (result.Error.Code == 0)
        {
            result.Error.Code = response.StatusCode;
        }
    }

    return result;
}

KratosResult<KratosIdentity> KratosClient::SetIdentityState(
    const std::string& identityId,
    bool active)
{
    KratosResult<KratosIdentity> result;

    nlohmann::json body;
    body["state"] = active ? "active" : "inactive";

    const HttpResponse response = m_Impl->DoRequest(m_Impl->AdminUrl, "PATCH", fmt::format("/admin/identities/{}", identityId), body.dump());

    if (response.IsSuccess())
    {
        result.Value = m_Impl->ParseIdentity(response.Body);
    }
    else
    {
        result.Error = m_Impl->ParseError(response.Body);
        if (result.Error.Code == 0)
        {
            result.Error.Code = response.StatusCode;
        }
    }

    return result;
}

KratosResult<KratosSession> KratosClient::GetSession(const std::string& sessionToken)
{
    KratosResult<KratosSession> result;

    std::map<std::string, std::string> headers;
    headers["X-Session-Token"] = sessionToken;

    const HttpResponse response = m_Impl->DoRequest(m_Impl->PublicUrl, "GET", "/sessions/whoami", "", headers);
    if (response.IsSuccess())
    {
        result.Value = m_Impl->ParseSession(response.Body);
    }
    else
    {
        result.Error = m_Impl->ParseError(response.Body);
        if (result.Error.Code == 0)
        {
            result.Error.Code = response.StatusCode;
        }
    }

    return result;
}

KratosResult<KratosSession> KratosClient::ValidateSession(const std::string& sessionToken)
{
    return GetSession(sessionToken);
}

KratosResult<KratosSession> KratosClient::ExtendSession(const std::string& sessionToken)
{
    KratosResult<KratosSession> result = GetSession(sessionToken);
    if (!result.Success() || !result->Active)
    {
        return result;
    }

    const HttpResponse response = m_Impl->DoRequest(m_Impl->AdminUrl, "PATCH", fmt::format("/admin/sessions/{}/extend", result->Id));

    if (response.StatusCode == 200 || response.IsSuccess())
    {
        result.Value = m_Impl->ParseSession(response.Body);
    }
    else
    {
        result.Error = m_Impl->ParseError(response.Body);
        if (result.Error.Code == 0)
        {
            result.Error.Code = response.StatusCode;
        }
    }

    return result;
}

KratosResult<bool> KratosClient::RevokeSession(const std::string& sessionId)
{
    KratosResult<bool> result;

    const HttpResponse response = m_Impl->DoRequest(m_Impl->AdminUrl, "DELETE", fmt::format("/admin/sessions/{}", sessionId));

    if (response.StatusCode == 204 || response.IsSuccess())
    {
        result.Value = true;
    }
    else
    {
        result.Value = false;
        result.Error = m_Impl->ParseError(response.Body);
        if (result.Error.Code == 0)
        {
            result.Error.Code = response.StatusCode;
        }
    }

    return result;
}

KratosResult<bool> KratosClient::RevokeIdentitySessions(const std::string& identityId)
{
    KratosResult<bool> result;

    const HttpResponse response = m_Impl->DoRequest(m_Impl->AdminUrl, "DELETE", fmt::format("/admin/identities/{}/sessions", identityId));

    if (response.StatusCode == 204 || response.IsSuccess())
    {
        result.Value = true;
    }
    else
    {
        result.Value = false;
        result.Error = m_Impl->ParseError(response.Body);
        if (result.Error.Code == 0)
        {
            result.Error.Code = response.StatusCode;
        }
    }

    return result;
}

KratosResult<KratosLoginFlow> KratosClient::CreateLoginFlow()
{
    KratosResult<KratosLoginFlow> result;

    const HttpResponse response = m_Impl->DoRequest(m_Impl->PublicUrl, "GET", "/self-service/login/api");

    if (response.IsSuccess())
    {
        KratosLoginFlow flow;
        flow.Id = m_Impl->ExtractJsonString(response.Body, "id");
        flow.Type = m_Impl->ExtractJsonString(response.Body, "type");
        flow.ExpiresAt = m_Impl->ExtractJsonString(response.Body, "expires_at");
        flow.IssuedAt = m_Impl->ExtractJsonString(response.Body, "issued_at");
        flow.RequestUrl = m_Impl->ExtractJsonString(response.Body, "request_url");
        result.Value = flow;
    }
    else
    {
        result.Error = m_Impl->ParseError(response.Body);
        if (result.Error.Code == 0)
        {
            result.Error.Code = response.StatusCode;
        }
    }

    return result;
}

KratosResult<KratosSession> KratosClient::SubmitLoginPassword(const std::string& flowId, const std::string& username, const std::string& password)
{
    KratosResult<KratosSession> result;

    nlohmann::json body;
    body["method"] = "password";
    body["identifier"] = username;
    body["password"] = password;

    const HttpResponse response = m_Impl->DoRequest(m_Impl->PublicUrl, "POST", fmt::format("/self-service/login?flow={}", flowId), body.dump());

    if (response.IsSuccess())
    {
        result.Value = m_Impl->ParseSession(response.Body);
    }
    else
    {
        result.Error = m_Impl->ParseError(response.Body);
        if (result.Error.Code == 0)
        {
            result.Error.Code = response.StatusCode;
        }
    }

    return result;
}

KratosResult<KratosSession> KratosClient::SubmitLoginWebAuthn(const std::string& flowId, const std::string& username, const std::string& credentialJson)
{
    KratosResult<KratosSession> result;

    nlohmann::json body;
    body["method"] = "webauthn";
    body["identifier"] = username;
    body["webauthn_login"] = nlohmann::json::parse(credentialJson);

    const HttpResponse response = m_Impl->DoRequest(m_Impl->PublicUrl, "POST", fmt::format("/self-service/login?flow={}", flowId), body.dump());

    if (response.IsSuccess())
    {
        result.Value = m_Impl->ParseSession(response.Body);
    }
    else
    {
        result.Error = m_Impl->ParseError(response.Body);
        if (result.Error.Code == 0)
        {
            result.Error.Code = response.StatusCode;
        }
    }

    return result;
}

KratosResult<bool> KratosClient::UpdatePassword(const std::string& identityId, const std::string& newPassword)
{
    KratosResult<bool> result;

    nlohmann::json body;
    body["credentials"]["password"]["config"]["password"] = newPassword;

    const HttpResponse response = m_Impl->DoRequest(m_Impl->AdminUrl, "PATCH", fmt::format("/admin/identities/{}", identityId), body.dump());

    if (response.IsSuccess())
    {
        result.Value = true;
    }
    else
    {
        result.Value = false;
        result.Error = m_Impl->ParseError(response.Body);
        if (result.Error.Code == 0)
        {
            result.Error.Code = response.StatusCode;
        }
    }

    return result;
}

KratosResult<bool> KratosClient::VerifyPassword(const std::string& identityId, const std::string& password)
{
    // Create a login flow and try to authenticate
    // If successful, the password is correct
    KratosResult<bool> result;

    const KratosResult<KratosIdentity> identity = GetIdentity(identityId);
    if (!identity.Success())
    {
        result.Value = false;
        result.Error = identity.Error;
        return result;
    }

    const KratosResult<KratosLoginFlow> flow = CreateLoginFlow();
    if (!flow.Success())
    {
        result.Value = false;
        result.Error = flow.Error;
        return result;
    }

    const KratosResult<KratosSession> session = SubmitLoginPassword(flow->Id, identity->Traits.Username, password);

    result.Value = session.Success();
    if (!session.Success())
    {
        result.Error = session.Error;
    }

    return result;
}

KratosResult<KratosRecoveryFlow> KratosClient::CreateRecoveryFlow()
{
    KratosResult<KratosRecoveryFlow> result;

    const HttpResponse response = m_Impl->DoRequest(m_Impl->PublicUrl, "GET", "/self-service/recovery/api");

    if (response.IsSuccess())
    {
        KratosRecoveryFlow flow;
        flow.Id = m_Impl->ExtractJsonString(response.Body, "id");
        flow.Type = m_Impl->ExtractJsonString(response.Body, "type");
        flow.ExpiresAt = m_Impl->ExtractJsonString(response.Body, "expires_at");
        flow.IssuedAt = m_Impl->ExtractJsonString(response.Body, "issued_at");
        flow.State = m_Impl->ExtractJsonString(response.Body, "state");
        result.Value = flow;
    }
    else
    {
        result.Error = m_Impl->ParseError(response.Body);
        if (result.Error.Code == 0)
        {
            result.Error.Code = response.StatusCode;
        }
    }

    return result;
}

KratosResult<bool> KratosClient::SubmitRecoveryEmail(
    const std::string& flowId,
    const std::string& email)
{
    KratosResult<bool> result;

    nlohmann::json body;
    body["method"] = "link";
    body["email"] = email;

    const HttpResponse response = m_Impl->DoRequest(m_Impl->PublicUrl, "POST", fmt::format("/self-service/recovery?flow={}", flowId), body.dump());

    if (response.IsSuccess())
    {
        result.Value = true;
    }
    else
    {
        result.Value = false;
        result.Error = m_Impl->ParseError(response.Body);
        if (result.Error.Code == 0)
        {
            result.Error.Code = response.StatusCode;
        }
    }

    return result;
}

KratosResult<std::vector<KratosWebAuthnCredential>> KratosClient::ListWebAuthnCredentials(const std::string& identityId)
{
    KratosResult<std::vector<KratosWebAuthnCredential>> result;
    result.Value = std::vector<KratosWebAuthnCredential>();

    // WebAuthn credentials are stored in identity credentials
    const KratosResult<KratosIdentity> identity = GetIdentity(identityId);
    if (!identity.Success())
    {
        result.Error = identity.Error;
        return result;
    }

    // Parse WebAuthn credentials from identity
    // In Kratos, these are in credentials.webauthn.config.credentials
    // Simplified - would need proper JSON parsing
    return result;
}

KratosResult<KratosSettingsFlow> KratosClient::CreateSettingsFlow(const std::string& sessionToken)
{
    KratosResult<KratosSettingsFlow> result;

    std::map<std::string, std::string> headers;
    headers["X-Session-Token"] = sessionToken;

    const HttpResponse response = m_Impl->DoRequest(m_Impl->PublicUrl, "GET", "/self-service/settings/api", "", headers);

    if (response.IsSuccess())
    {
        KratosSettingsFlow flow;
        flow.Id = m_Impl->ExtractJsonString(response.Body, "id");
        flow.Type = m_Impl->ExtractJsonString(response.Body, "type");
        flow.ExpiresAt = m_Impl->ExtractJsonString(response.Body, "expires_at");
        flow.IssuedAt = m_Impl->ExtractJsonString(response.Body, "issued_at");
        flow.State = m_Impl->ExtractJsonString(response.Body, "state");
        result.Value = flow;
    }
    else
    {
        result.Error = m_Impl->ParseError(response.Body);
        if (result.Error.Code == 0)
        {
            result.Error.Code = response.StatusCode;
        }
    }

    return result;
}

KratosResult<std::string> KratosClient::GetWebAuthnRegistrationOptions(const std::string& flowId, const std::string& sessionToken)
{
    KratosResult<std::string> result;

    std::map<std::string, std::string> headers;
    headers["X-Session-Token"] = sessionToken;

    nlohmann::json body;
    body["method"] = "webauthn";

    const HttpResponse response = m_Impl->DoRequest(m_Impl->PublicUrl, "POST", fmt::format("/self-service/settings?flow={}", flowId), body.dump(), headers);

    if (response.IsSuccess())
    {
        // Extract WebAuthn options from response
        result.Value = response.Body;
    }
    else
    {
        result.Error = m_Impl->ParseError(response.Body);
        if (result.Error.Code == 0)
        {
            result.Error.Code = response.StatusCode;
        }
    }

    return result;
}

KratosResult<bool> KratosClient::CompleteWebAuthnRegistration(const std::string& flowId, const std::string& sessionToken, const std::string& credentialJson)
{
    KratosResult<bool> result;

    std::map<std::string, std::string> headers;
    headers["X-Session-Token"] = sessionToken;

    nlohmann::json body;
    body["method"] = "webauthn";
    body["webauthn_register"] = nlohmann::json::parse(credentialJson);

    const HttpResponse response = m_Impl->DoRequest(m_Impl->PublicUrl, "POST", fmt::format("/self-service/settings?flow={}", flowId), body.dump(), headers);

    if (response.IsSuccess())
    {
        result.Value = true;
    }
    else
    {
        result.Value = false;
        result.Error = m_Impl->ParseError(response.Body);
        if (result.Error.Code == 0)
        {
            result.Error.Code = response.StatusCode;
        }
    }

    return result;
}

KratosResult<std::string> KratosClient::GetWebAuthnLoginOptions(const std::string& flowId, const std::string& username)
{
    KratosResult<std::string> result;

    nlohmann::json body;
    body["method"] = "webauthn";
    body["identifier"] = username;

    const HttpResponse response = m_Impl->DoRequest(m_Impl->PublicUrl, "POST", fmt::format("/self-service/login?flow={}", flowId), body.dump());

    if (response.IsSuccess() || response.StatusCode == 400)
    {
        // 400 with WebAuthn options is expected (needs credential response)
        result.Value = response.Body;
    }
    else
    {
        result.Error = m_Impl->ParseError(response.Body);
        if (result.Error.Code == 0)
        {
            result.Error.Code = response.StatusCode;
        }
    }

    return result;
}

KratosResult<bool> KratosClient::DeleteWebAuthnCredential([[maybe_unused]] const std::string& identityId, [[maybe_unused]] const std::string& credentialId)
{
    KratosResult<bool> result;

    // Kratos doesn't have direct WebAuthn credential deletion
    // Would need to update identity credentials
    result.Value = false;
    result.Error.Code = 501;
    result.Error.Message = "Not implemented";

    return result;
}

KratosResult<std::string> KratosClient::WhoAmI(const std::string& sessionToken) const
{
    KratosResult<std::string> result;

    std::map<std::string, std::string> headers;
    headers["Authorization"] = fmt::format("Bearer {}", sessionToken);

    const HttpResponse response = m_Impl->DoRequest(m_Impl->PublicUrl, "GET", "/sessions/whoami", "", headers);

    if (response.IsSuccess() || response.StatusCode == 400)
    {
        // 400 with WebAuthn options is expected (needs credential response)
        result.Value = response.Body;
    }
    else
    {
        result.Error = m_Impl->ParseError(response.Body);
        if (result.Error.Code == 0)
        {
            result.Error.Code = response.StatusCode;
        }
    }

    return result;
}

QuikPush::KratosResult<std::string> KratosClient::GetUserId(const std::string& username) const
{
    KratosResult<std::string> result;

    const HttpResponse response = m_Impl->DoRequest(m_Impl->AdminUrl, "GET", fmt::format("/admin/identities?credentials_identifier={}", username));

    if (response.IsSuccess() || response.StatusCode == 400)
    {
        // 400 with WebAuthn options is expected (needs credential response)
        result.Value = response.Body;
    }
    else
    {
        result.Error = m_Impl->ParseError(response.Body);
        if (result.Error.Code == 0)
        {
            result.Error.Code = response.StatusCode;
        }
    }

    return result;
}

bool KratosClient::IsHealthy()
{
    const HttpResponse response = m_Impl->DoRequest(m_Impl->AdminUrl, "GET", "/admin/health/ready");

    return response.IsSuccess();
}

} // namespace QuikPush

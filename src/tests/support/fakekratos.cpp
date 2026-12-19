// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#include <tests/support/fakekratos.hpp>

#include <asio.hpp>
#include <nlohmann/json.hpp>

#include <cstddef>
#include <map>
#include <mutex>
#include <string_view>
#include <thread>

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
    }

    void SetUnavailable(bool isUnavailable)
    {
        const std::scoped_lock lock(m_Lock);
        m_IsUnavailable = isUnavailable;
    }

private:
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
        asio::read_until(socket, asio::dynamic_buffer(request), "\r\n\r\n", error);
        if (error)
        {
            return;
        }

        asio::write(socket, asio::buffer(CreateResponse(request)), error);
        socket.shutdown(asio::ip::tcp::socket::shutdown_both, error);
    }

    [[nodiscard]] std::string CreateResponse(const std::string& request)
    {
        const std::scoped_lock lock(m_Lock);
        if (m_IsUnavailable)
        {
            return CreateErrorResponse(503, "Service Unavailable");
        }
        if (!request.starts_with("GET /sessions/whoami "))
        {
            return CreateErrorResponse(404, "Not Found");
        }

        const std::map<std::string, std::string>::const_iterator session = m_Sessions.find(ReadSessionToken(request));
        if (session == m_Sessions.end())
        {
            return CreateErrorResponse(401, "Unauthorized");
        }

        nlohmann::json body;
        body["id"] = "fake-session";
        body["active"] = true;
        body["identity"]["id"] = session->second;
        return "HTTP/1.1 200 OK\r\nConnection: close\r\n\r\n" + body.dump();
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
    std::mutex m_Lock; // guards m_Sessions and m_IsUnavailable
    std::map<std::string, std::string> m_Sessions;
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

} // namespace QuikPush::Tests

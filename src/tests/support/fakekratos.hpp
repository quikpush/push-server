// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#pragma once

#include <memory>
#include <string>
#include <vector>

namespace QuikPush::Tests
{

/** @brief One request as the fake received it. */
struct RecordedKratosRequest
{
    std::string Method;
    std::string Path; // with the query string
    std::string Body;
};

/**
 * @brief A local HTTP server that answers KratosClient's session checks; unknown tokens get a 401. Thread-safe.
 *
 * It runs on its own thread, because KratosClient blocks the thread that calls it.
 */
class FakeKratos final
{
public:
    FakeKratos();
    ~FakeKratos();

    FakeKratos(const FakeKratos&) = delete;
    FakeKratos& operator=(const FakeKratos&) = delete;
    FakeKratos(FakeKratos&&) = delete;
    FakeKratos& operator=(FakeKratos&&) = delete;

    /**
     * @brief The address to use as the public URL.
     */
    [[nodiscard]] std::string Url() const;

    void AddSession(const std::string& sessionToken, const std::string& identityId);

    /**
     * @brief Makes every request fail with a 503.
     */
    void SetUnavailable(bool isUnavailable);

    /** Adds an identity that can log in with this password. A login creates a session with the token "<username>-login". */
    void AddIdentity(const std::string& identityId, const std::string& username, const std::string& password);

    /** Makes every request whose method and path prefix match fail with this status, as Kratos does. Overrides normal answers until ClearFailures. */
    void FailRequests(const std::string& method, const std::string& pathPrefix, int statusCode, const std::string& message);

    void ClearFailures();

    [[nodiscard]] bool HasIdentity(const std::string& identityId) const;

    [[nodiscard]] bool HasSession(const std::string& sessionToken) const;

    [[nodiscard]] std::vector<RecordedKratosRequest> GetRequests() const;

private:
    class Impl;
    std::unique_ptr<Impl> m_Impl;
};

} // namespace QuikPush::Tests

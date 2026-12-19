// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#pragma once

#include <memory>
#include <string>

namespace QuikPush::Tests
{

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

private:
    class Impl;
    std::unique_ptr<Impl> m_Impl;
};

} // namespace QuikPush::Tests

// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#pragma once

#include <pushserver/options.hpp>

#include <drogon/orm/DbClient.h>
#include <stduuid/uuid.h>

#include <string>

namespace QuikPush::Tests
{

/**
 * @brief The settings of the test database; skips the running test when there is none.
 */
[[nodiscard]] Options::DatabaseConfig RequireTestDatabase();

/**
 * @brief A random user id, so that a test does not see the rows of other tests.
 */
[[nodiscard]] uuids::uuid NewUserId();

/**
 * @brief A database of its own with its own time zone, dropped again on destruction.
 */
class TemporaryDatabase final
{
public:
    TemporaryDatabase(drogon::orm::DbClientPtr admin, const std::string& timeZone);
    ~TemporaryDatabase();

    TemporaryDatabase(const TemporaryDatabase&) = delete;
    TemporaryDatabase& operator=(const TemporaryDatabase&) = delete;
    TemporaryDatabase(TemporaryDatabase&&) = delete;
    TemporaryDatabase& operator=(TemporaryDatabase&&) = delete;

    [[nodiscard]] const std::string& Name() const { return m_Name; }

private:
    drogon::orm::DbClientPtr m_Admin;
    std::string m_Name;
};

} // namespace QuikPush::Tests

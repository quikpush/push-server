// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#pragma once

#include <pushserver/options.hpp>

#include <stduuid/uuid.h>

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

} // namespace QuikPush::Tests

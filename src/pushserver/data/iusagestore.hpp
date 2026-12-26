// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#pragma once

#include <pushserver/limits/planlimits.hpp>

#include <drogon/utils/coroutine.h>
#include <stduuid/uuid.h>

#include <optional>

namespace QuikPush
{

/**
 * @brief What users pay for and use, shared by every server instance.
 *
 * Calls may come from several threads at once.
 */
class IUsageStore
{
public:
    virtual ~IUsageStore() = default;

    /**
     * @brief Reads the plan of a user that is in force now. It is read on every call, so a change takes effect at once.
     * @return Free when the user has no paid plan or it is no longer paid for, or std::nullopt when the store could not
     *         be read.
     */
    [[nodiscard]] virtual drogon::Task<std::optional<Plan>> FindPlan(uuids::uuid owner) = 0;
};

} // namespace QuikPush

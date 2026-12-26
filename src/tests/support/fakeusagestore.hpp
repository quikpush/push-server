// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#pragma once

#include <pushserver/data/iusagestore.hpp>
#include <pushserver/limits/planlimits.hpp>

#include <drogon/utils/coroutine.h>
#include <stduuid/uuid.h>

#include <map>
#include <mutex>
#include <optional>

namespace QuikPush::Tests
{

/**
 * @brief In-memory IUsageStore. A plan set here never runs out. Thread-safe.
 */
class FakeUsageStore final : public IUsageStore
{
public:
    [[nodiscard]] drogon::Task<std::optional<Plan>> FindPlan(uuids::uuid owner) override;

    /**
     * @brief Gives a user a plan. A user without one has Free.
     */
    void SetPlan(uuids::uuid owner, Plan plan);

    /**
     * @brief Makes every read fail from now on.
     */
    void SetReadsFail(bool fails);

private:
    mutable std::mutex m_Lock; // guards everything below
    bool m_ReadsFail = false;
    std::map<uuids::uuid, Plan> m_Plans;
};

} // namespace QuikPush::Tests

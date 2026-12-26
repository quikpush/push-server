// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#include <tests/support/fakeusagestore.hpp>

#include <pushserver/limits/planlimits.hpp>

#include <drogon/utils/coroutine.h>
#include <stduuid/uuid.h>

#include <map>
#include <mutex>
#include <optional>

namespace QuikPush::Tests
{

drogon::Task<std::optional<Plan>> FakeUsageStore::FindPlan(uuids::uuid owner)
{
    const std::scoped_lock lock(m_Lock);
    if (m_ReadsFail)
    {
        co_return std::nullopt;
    }

    const std::map<uuids::uuid, Plan>::const_iterator plan = m_Plans.find(owner);
    co_return plan != m_Plans.end() ? plan->second : Plan::Free;
}

void FakeUsageStore::SetPlan(uuids::uuid owner, Plan plan)
{
    const std::scoped_lock lock(m_Lock);
    m_Plans.insert_or_assign(owner, plan);
}

void FakeUsageStore::SetReadsFail(bool fails)
{
    const std::scoped_lock lock(m_Lock);
    m_ReadsFail = fails;
}

} // namespace QuikPush::Tests

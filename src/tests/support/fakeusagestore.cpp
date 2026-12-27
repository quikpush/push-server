// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#include <tests/support/fakeusagestore.hpp>

#include <pushserver/data/iusagestore.hpp>
#include <pushserver/limits/planlimits.hpp>

#include <drogon/utils/coroutine.h>
#include <stduuid/uuid.h>
#include <trantor/net/EventLoop.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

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

drogon::Task<std::optional<CallCount>> FakeUsageStore::CountCall(uuids::uuid owner, std::string credential, std::string route, bool enforcesMonthlyCalls)
{
    trantor::EventLoop* loop = nullptr;
    {
        const std::scoped_lock lock(m_Lock);
        loop = m_ResumeLoop;
    }
    if (loop != nullptr)
    {
        co_await drogon::switchThreadCoro(loop);
    }

    const std::scoped_lock lock(m_Lock);
    if (m_ReadsFail || m_CountCallFails)
    {
        co_return std::nullopt;
    }

    const PlanLimits& limits = LimitsFor(owner);
    FakeUsageCounters& counters = m_Counters[owner];
    std::optional<LimitReached> refusal;
    if (enforcesMonthlyCalls && counters.MonthCalls >= limits.CallsPerMonth)
    {
        refusal = LimitReached{ .Limit = UsageLimit::CallsPerMonth, .RetryAfter = FAKE_RETRY_AFTER };
    }
    else if (counters.MinuteCalls >= limits.CallsPerMinute)
    {
        refusal = LimitReached{ .Limit = UsageLimit::CallsPerMinute, .RetryAfter = FAKE_RESETS_IN };
    }
    else
    {
        ++counters.MinuteCalls;
        ++counters.MonthCalls;
        ++m_Records[{ owner, credential, route }].Calls;
    }

    co_return CallCount{ .Window = { .Limit = limits.CallsPerMinute,
                                     .Remaining = std::max<int64_t>(limits.CallsPerMinute - counters.MinuteCalls, 0),
                                     .ResetsIn = FAKE_RESETS_IN },
                         .Refusal = refusal };
}

drogon::Task<std::optional<MessageCount>> FakeUsageStore::CountMessage(uuids::uuid owner, std::string credential, std::string route)
{
    trantor::EventLoop* loop = nullptr;
    {
        const std::scoped_lock lock(m_Lock);
        loop = m_ResumeLoop;
    }
    if (loop != nullptr)
    {
        co_await drogon::switchThreadCoro(loop);
    }

    const std::scoped_lock lock(m_Lock);
    const std::map<uuids::uuid, FakeUsageCounters>::iterator counters = m_Counters.find(owner);
    if (m_ReadsFail || m_CountMessageFails || counters == m_Counters.end())
    {
        co_return std::nullopt;
    }

    const PlanLimits& limits = LimitsFor(owner);
    if (counters->second.MonthMessages >= limits.MessagesPerMonth)
    {
        co_return MessageCount{ .Refusal = LimitReached{ .Limit = UsageLimit::MessagesPerMonth, .RetryAfter = FAKE_RETRY_AFTER } };
    }
    if (limits.MessagesPerDay.has_value() && counters->second.DayMessages >= *limits.MessagesPerDay)
    {
        co_return MessageCount{ .Refusal = LimitReached{ .Limit = UsageLimit::MessagesPerDay, .RetryAfter = FAKE_RETRY_AFTER } };
    }

    ++counters->second.DayMessages;
    ++counters->second.MonthMessages;
    ++m_Records[{ owner, credential, route }].Messages;
    co_return MessageCount{};
}

drogon::Task<std::optional<UsageReport>> FakeUsageStore::FindUsage(uuids::uuid owner, UsageGranularity granularity)
{
    trantor::EventLoop* loop = nullptr;
    {
        const std::scoped_lock lock(m_Lock);
        loop = m_ResumeLoop;
    }
    if (loop != nullptr)
    {
        co_await drogon::switchThreadCoro(loop);
    }

    const std::scoped_lock lock(m_Lock);
    if (m_ReadsFail || m_FindUsageFails)
    {
        co_return std::nullopt;
    }

    const std::map<uuids::uuid, Plan>::const_iterator plan = m_Plans.find(owner);
    UsageReport report{ .UserPlan = plan != m_Plans.end() ? plan->second : Plan::Free };
    const std::map<uuids::uuid, FakeUsageCounters>::const_iterator counters = m_Counters.find(owner);
    if (counters != m_Counters.end())
    {
        report.Current = CurrentUsage{ .CallsThisMonth = counters->second.MonthCalls,
                                       .MessagesToday = counters->second.DayMessages,
                                       .MessagesThisMonth = counters->second.MonthMessages };
    }
    const std::map<std::pair<uuids::uuid, UsageGranularity>, std::vector<UsageRow>>::const_iterator history = m_History.find({ owner, granularity });
    if (history != m_History.end())
    {
        report.History = history->second;
    }
    co_return report;
}

drogon::Task<bool> FakeUsageStore::DeleteUsage(uuids::uuid owner)
{
    std::function<void(uuids::uuid)> onDelete;
    {
        const std::scoped_lock lock(m_Lock);
        onDelete = m_OnDeleteUsage;
    }
    if (onDelete)
    {
        onDelete(owner);
    }

    const std::scoped_lock lock(m_Lock);
    if (m_DeleteUsageFails || m_DeleteUsageFailures.contains(owner))
    {
        co_return false;
    }

    m_Plans.erase(owner);
    m_Counters.erase(owner);
    std::erase_if(m_Records, [&owner](const auto& record) { return std::get<0>(record.first) == owner; });
    std::erase_if(m_History, [&owner](const auto& history) { return history.first.first == owner; });
    m_Deleted.insert(owner);
    co_return true;
}

drogon::Task<std::optional<ExpiredUsageBatch>> FakeUsageStore::DeleteExpiredUsage()
{
    std::function<void()> onDelete;
    {
        const std::scoped_lock lock(m_Lock);
        onDelete = m_OnDeleteExpiredUsage;
    }
    if (onDelete)
    {
        onDelete();
    }

    const std::scoped_lock lock(m_Lock);
    ++m_DeleteExpiredCallCount;
    if (m_DeleteExpiredUsageFails)
    {
        co_return std::nullopt;
    }
    if (m_ExpiredBatches == 0)
    {
        co_return ExpiredUsageBatch{};
    }

    --m_ExpiredBatches;
    co_return ExpiredUsageBatch{ .Deleted = 1, .MayHaveMore = true };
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

void FakeUsageStore::SetCountCallFails(bool fails)
{
    const std::scoped_lock lock(m_Lock);
    m_CountCallFails = fails;
}

void FakeUsageStore::SetResumeLoop(trantor::EventLoop* loop)
{
    const std::scoped_lock lock(m_Lock);
    m_ResumeLoop = loop;
}

void FakeUsageStore::SetCountMessageFails(bool fails)
{
    const std::scoped_lock lock(m_Lock);
    m_CountMessageFails = fails;
}

void FakeUsageStore::SetCounters(uuids::uuid owner, const FakeUsageCounters& counters)
{
    const std::scoped_lock lock(m_Lock);
    m_Counters.insert_or_assign(owner, counters);
}

void FakeUsageStore::SetFindUsageFails(bool fails)
{
    const std::scoped_lock lock(m_Lock);
    m_FindUsageFails = fails;
}

void FakeUsageStore::SetDeleteUsageFails(bool fails)
{
    const std::scoped_lock lock(m_Lock);
    m_DeleteUsageFails = fails;
}

void FakeUsageStore::SetDeleteExpiredUsageFails(bool fails)
{
    const std::scoped_lock lock(m_Lock);
    m_DeleteExpiredUsageFails = fails;
}

void FakeUsageStore::SetDeleteUsageFailsFor(uuids::uuid owner)
{
    const std::scoped_lock lock(m_Lock);
    m_DeleteUsageFailures.insert(owner);
}

void FakeUsageStore::SetOnDeleteUsage(std::function<void(uuids::uuid)> onDelete)
{
    const std::scoped_lock lock(m_Lock);
    m_OnDeleteUsage = std::move(onDelete);
}

void FakeUsageStore::SetExpiredBatches(size_t batches)
{
    const std::scoped_lock lock(m_Lock);
    m_ExpiredBatches = batches;
}

void FakeUsageStore::SetOnDeleteExpiredUsage(std::function<void()> onDelete)
{
    const std::scoped_lock lock(m_Lock);
    m_OnDeleteExpiredUsage = std::move(onDelete);
}

size_t FakeUsageStore::DeleteExpiredCallCount() const
{
    const std::scoped_lock lock(m_Lock);
    return m_DeleteExpiredCallCount;
}

void FakeUsageStore::SetHistory(uuids::uuid owner, UsageGranularity granularity, std::vector<UsageRow> rows)
{
    const std::scoped_lock lock(m_Lock);
    m_History.insert_or_assign({ owner, granularity }, std::move(rows));
}

bool FakeUsageStore::WasDeleted(uuids::uuid owner) const
{
    const std::scoped_lock lock(m_Lock);
    return m_Deleted.contains(owner);
}

FakeUsageRecord FakeUsageStore::Recorded(uuids::uuid owner, const std::string& credential, const std::string& route) const
{
    const std::scoped_lock lock(m_Lock);
    const std::map<std::tuple<uuids::uuid, std::string, std::string>, FakeUsageRecord>::const_iterator record = m_Records.find({ owner, credential, route });
    return record != m_Records.end() ? record->second : FakeUsageRecord{};
}

const PlanLimits& FakeUsageStore::LimitsFor(const uuids::uuid& owner) const
{
    const std::map<uuids::uuid, Plan>::const_iterator plan = m_Plans.find(owner);
    return LimitsOf(plan != m_Plans.end() ? plan->second : Plan::Free);
}

} // namespace QuikPush::Tests

// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#pragma once

#include <pushserver/data/iusagestore.hpp>
#include <pushserver/limits/planlimits.hpp>

#include <drogon/utils/coroutine.h>
#include <stduuid/uuid.h>
#include <trantor/net/EventLoop.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace QuikPush::Tests
{

// The fake has no windows, so its times are fixed. ResetsIn and the RetryAfter of the per-minute limit are
// FAKE_RESETS_IN; the RetryAfter of every other limit is FAKE_RETRY_AFTER.
constexpr std::chrono::seconds FAKE_RESETS_IN{ 30 };
constexpr std::chrono::seconds FAKE_RETRY_AFTER{ 3600 };

/**
 * @brief What FakeUsageStore holds a user's limits against.
 */
struct FakeUsageCounters
{
    int64_t MinuteCalls = 0;
    int64_t DayMessages = 0;
    int64_t MonthCalls = 0;
    int64_t MonthMessages = 0;
};

/**
 * @brief What FakeUsageStore counted for one owner, credential and route.
 */
struct FakeUsageRecord
{
    int64_t Calls = 0;
    int64_t Messages = 0;
};

/**
 * @brief In-memory IUsageStore. A plan set here never runs out, and counters only change by counting, SetCounters() or
 *        DeleteUsage(). The history is what SetHistory() stored; counting does not add to it, and it never expires.
 *        Thread-safe.
 */
class FakeUsageStore final : public IUsageStore
{
public:
    [[nodiscard]] drogon::Task<std::optional<Plan>> FindPlan(uuids::uuid owner) override;
    [[nodiscard]] drogon::Task<std::optional<CallCount>> CountCall(uuids::uuid owner, std::string credential, std::string route, bool enforcesMonthlyCalls) override;
    [[nodiscard]] drogon::Task<std::optional<MessageCount>> CountMessage(uuids::uuid owner, std::string credential, std::string route) override;
    [[nodiscard]] drogon::Task<std::optional<UsageReport>> FindUsage(uuids::uuid owner, UsageGranularity granularity) override;
    [[nodiscard]] drogon::Task<bool> DeleteUsage(uuids::uuid owner) override;
    [[nodiscard]] drogon::Task<std::optional<ExpiredUsageBatch>> DeleteExpiredUsage() override;

    /**
     * @brief Gives a user a plan. A user without one has Free.
     */
    void SetPlan(uuids::uuid owner, Plan plan);

    /**
     * @brief Makes everything that reads the plan fail from now on: FindPlan(), CountCall(), CountMessage() and
     *        FindUsage().
     */
    void SetReadsFail(bool fails);

    /**
     * @brief Makes CountCall() fail from now on.
     */
    void SetCountCallFails(bool fails);

    /**
     * @brief Makes CountCall(), CountMessage() and FindUsage() resume their caller on the given loop, as a database
     *        client does. It must outlive the calls.
     */
    void SetResumeLoop(trantor::EventLoop* loop);

    /**
     * @brief Makes CountMessage() fail from now on.
     */
    void SetCountMessageFails(bool fails);

    /**
     * @brief Makes FindUsage() fail from now on.
     */
    void SetFindUsageFails(bool fails);

    /**
     * @brief Makes DeleteUsage() fail from now on.
     */
    void SetDeleteUsageFails(bool fails);

    /**
     * @brief Makes DeleteExpiredUsage() fail from now on.
     */
    void SetDeleteExpiredUsageFails(bool fails);

    /**
     * @brief Makes DeleteUsage() fail for this user from now on.
     */
    void SetDeleteUsageFailsFor(uuids::uuid owner);

    /**
     * @brief Calls this at the start of every DeleteUsage().
     */
    void SetOnDeleteUsage(std::function<void(uuids::uuid)> onDelete);

    /**
     * @brief Makes the next DeleteExpiredUsage() calls report a full batch of 1 record, this many times.
     */
    void SetExpiredBatches(size_t batches);

    /**
     * @brief Calls this at the start of every DeleteExpiredUsage().
     */
    void SetOnDeleteExpiredUsage(std::function<void()> onDelete);

    /**
     * @brief How often DeleteExpiredUsage() was called.
     */
    [[nodiscard]] size_t DeleteExpiredCallCount() const;

    /**
     * @brief Replaces the history that FindUsage() returns for a user, in the given order.
     */
    void SetHistory(uuids::uuid owner, UsageGranularity granularity, std::vector<UsageRow> rows);

    /**
     * @brief Whether DeleteUsage() has succeeded for the user.
     */
    [[nodiscard]] bool WasDeleted(uuids::uuid owner) const;

    /**
     * @brief Replaces the current counters of a user.
     */
    void SetCounters(uuids::uuid owner, const FakeUsageCounters& counters);

    /**
     * @brief The calls and messages that were counted, without refused ones. SetCounters() does not change them.
     */
    [[nodiscard]] FakeUsageRecord Recorded(uuids::uuid owner, const std::string& credential, const std::string& route) const;

private:
    /**
     * @brief The limits of the user's plan. m_Lock must be held.
     */
    [[nodiscard]] const PlanLimits& LimitsFor(const uuids::uuid& owner) const;

    mutable std::mutex m_Lock; // guards everything below
    trantor::EventLoop* m_ResumeLoop = nullptr;
    bool m_ReadsFail = false;
    bool m_CountCallFails = false;
    bool m_CountMessageFails = false;
    bool m_FindUsageFails = false;
    bool m_DeleteUsageFails = false;
    bool m_DeleteExpiredUsageFails = false;
    size_t m_ExpiredBatches = 0;
    size_t m_DeleteExpiredCallCount = 0;
    std::function<void()> m_OnDeleteExpiredUsage;
    std::function<void(uuids::uuid)> m_OnDeleteUsage;
    std::set<uuids::uuid> m_DeleteUsageFailures;
    std::map<uuids::uuid, Plan> m_Plans;
    std::map<uuids::uuid, FakeUsageCounters> m_Counters;
    std::map<std::tuple<uuids::uuid, std::string, std::string>, FakeUsageRecord> m_Records; // by owner, credential and route
    std::map<std::pair<uuids::uuid, UsageGranularity>, std::vector<UsageRow>> m_History;
    std::set<uuids::uuid> m_Deleted;
};

} // namespace QuikPush::Tests

// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#pragma once

#include <pushserver/data/iusagestore.hpp>
#include <pushserver/limits/planlimits.hpp>

#include <drogon/utils/coroutine.h>
#include <stduuid/uuid.h>

#include <chrono>
#include <cstdint>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <tuple>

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
 * @brief In-memory IUsageStore. A plan set here never runs out, and counters only change by counting or SetCounters().
 *        Thread-safe.
 */
class FakeUsageStore final : public IUsageStore
{
public:
    [[nodiscard]] drogon::Task<std::optional<Plan>> FindPlan(uuids::uuid owner) override;
    [[nodiscard]] drogon::Task<std::optional<CallCount>> CountCall(uuids::uuid owner, std::string credential, std::string route, bool enforcesMonthlyCalls) override;
    [[nodiscard]] drogon::Task<std::optional<MessageCount>> CountMessage(uuids::uuid owner, std::string credential, std::string route) override;

    /**
     * @brief Gives a user a plan. A user without one has Free.
     */
    void SetPlan(uuids::uuid owner, Plan plan);

    /**
     * @brief Makes every read fail from now on.
     */
    void SetReadsFail(bool fails);

    /**
     * @brief Makes CountCall() fail from now on.
     */
    void SetCountCallFails(bool fails);

    /**
     * @brief Makes CountMessage() fail from now on.
     */
    void SetCountMessageFails(bool fails);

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
    bool m_ReadsFail = false;
    bool m_CountCallFails = false;
    bool m_CountMessageFails = false;
    std::map<uuids::uuid, Plan> m_Plans;
    std::map<uuids::uuid, FakeUsageCounters> m_Counters;
    std::map<std::tuple<uuids::uuid, std::string, std::string>, FakeUsageRecord> m_Records; // by owner, credential and route
};

} // namespace QuikPush::Tests

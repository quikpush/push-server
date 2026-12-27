// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#pragma once

#include <pushserver/limits/planlimits.hpp>

#include <drogon/utils/coroutine.h>
#include <stduuid/uuid.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace QuikPush
{

/**
 * @brief A limit of a plan that a request can run into.
 */
enum class UsageLimit : uint8_t
{
    CallsPerMinute,
    CallsPerMonth,
    MessagesPerDay,
    MessagesPerMonth
};

/**
 * @brief Why a request was refused.
 */
struct LimitReached
{
    UsageLimit Limit = UsageLimit::CallsPerMinute;
    std::chrono::seconds RetryAfter{ 1 }; // until the window of the limit ends, at least 1
};

/**
 * @brief The state of the per-minute call limit.
 */
struct CallWindow
{
    int64_t Limit = 0;
    int64_t Remaining = 0;               // never negative
    std::chrono::seconds ResetsIn{ 1 };  // until the minute ends, at least 1
};

/**
 * @brief The outcome of counting an API call.
 */
struct CallCount
{
    CallWindow Window;                                   // filled whether the call was counted or refused
    std::optional<LimitReached> Refusal = std::nullopt; // empty when the call was counted
};

/**
 * @brief The outcome of counting a message.
 */
struct MessageCount
{
    std::optional<LimitReached> Refusal = std::nullopt; // empty when the message was counted
};

/**
 * @brief The size of the buckets of the usage history.
 */
enum class UsageGranularity : uint8_t
{
    Hour,
    Day,
    Month
};

/**
 * @brief The name of a granularity, as the usage_records table and the API spell it.
 */
[[nodiscard]] constexpr std::string_view GranularityName(UsageGranularity granularity)
{
    switch (granularity)
    {
    case UsageGranularity::Day:
        return "day";
    case UsageGranularity::Month:
        return "month";
    case UsageGranularity::Hour:
        break;
    }

    return "hour";
}

/**
 * @brief The granularity with exactly the given name, or std::nullopt when there is none.
 */
[[nodiscard]] constexpr std::optional<UsageGranularity> ParseGranularity(std::string_view name)
{
    for (const UsageGranularity granularity : { UsageGranularity::Hour, UsageGranularity::Day, UsageGranularity::Month })
    {
        if (GranularityName(granularity) == name)
        {
            return granularity;
        }
    }

    return std::nullopt;
}

/**
 * @brief What counts against the limits now. A window that has ended counts 0.
 */
struct CurrentUsage
{
    int64_t CallsThisMonth = 0;
    int64_t MessagesToday = 0;
    int64_t MessagesThisMonth = 0;
};

/**
 * @brief What one credential did on one route during one bucket.
 */
struct UsageRow
{
    std::chrono::system_clock::time_point Start; // of the bucket, in whole seconds
    std::string Credential;                      // "session" or the hash of the token
    std::string Route;
    int64_t Calls = 0;
    int64_t Messages = 0;
};

/**
 * @brief The plan and the usage of a user.
 */
struct UsageReport
{
    Plan UserPlan = Plan::Free;
    CurrentUsage Current{};
    std::vector<UsageRow> History{}; // ordered by start, credential and route, the text compared byte by byte
};

/**
 * @brief What one call of IUsageStore::DeleteExpiredUsage() did.
 */
struct ExpiredUsageBatch
{
    size_t Deleted = 0;
    bool MayHaveMore = false; // the batch was full, so another call may delete more
};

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

    /**
     * @brief Counts an API call against the limits of the user's plan and adds it to the usage history. A refused call
     *        changes nothing.
     * @param owner The user the limits belong to.
     * @param credential "session" or the hash of the token.
     * @param route A fixed template such as "GET /v1/devices", never the path of the request.
     * @param enforcesMonthlyCalls Whether the monthly call quota refuses this route. The call counts against it either
     *        way.
     * @return std::nullopt when the store failed.
     */
    [[nodiscard]] virtual drogon::Task<std::optional<CallCount>> CountCall(uuids::uuid owner, std::string credential, std::string route, bool enforcesMonthlyCalls) = 0;

    /**
     * @brief Counts a message against the limits of the user's plan and adds it to the usage history. A refused message
     *        changes nothing. Only call it after CountCall() counted the same request.
     * @param owner The user the limits belong to.
     * @param credential "session" or the hash of the token.
     * @param route A fixed template, as for CountCall().
     * @return std::nullopt when the store failed or no call of the user was ever counted.
     */
    [[nodiscard]] virtual drogon::Task<std::optional<MessageCount>> CountMessage(uuids::uuid owner, std::string credential, std::string route) = 0;

    /**
     * @brief Reads the plan, the current counts and the history of a user. The history holds only the buckets that are
     *        still kept: from the start of the current one back 72 hours, 33 days or 12 months, in UTC.
     * @return std::nullopt when the store failed.
     */
    [[nodiscard]] virtual drogon::Task<std::optional<UsageReport>> FindUsage(uuids::uuid owner, UsageGranularity granularity) = 0;

    /**
     * @brief Deletes the counters, the history and the plan of a user, all or nothing.
     * @return Whether it worked, also when there was nothing to delete.
     */
    [[nodiscard]] virtual drogon::Task<bool> DeleteUsage(uuids::uuid owner) = 0;

    /**
     * @brief Deletes one batch of the history of all users that is no longer kept, as described at FindUsage().
     *        Counters and plans stay. One call deletes only so much that a large backlog cannot make it run into the
     *        query timeout every time. Several server instances may call it at once.
     * @return What was deleted, or std::nullopt when the store failed and nothing was.
     */
    [[nodiscard]] virtual drogon::Task<std::optional<ExpiredUsageBatch>> DeleteExpiredUsage() = 0;
};

} // namespace QuikPush

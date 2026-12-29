// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#pragma once

#include <cstdint>
#include <optional>
#include <string_view>

namespace QuikPush
{

/**
 * @brief What a user pays for. A user without a paid plan has Free.
 */
enum class Plan : uint8_t
{
    Free,
    Plus,
    Pro
};

/**
 * @brief What a user may use, with all their keys and sessions together. The windows are calendar ones in UTC.
 */
struct PlanLimits
{
    int64_t CallsPerMinute = 0;
    int64_t CallsPerMonth = 0;
    std::optional<int64_t> MessagesPerDay = std::nullopt; // no cap when empty
    int64_t MessagesPerMonth = 0;
};

constexpr PlanLimits FREE_LIMITS{ .CallsPerMinute = 60, .CallsPerMonth = 100'000, .MessagesPerDay = 5'000, .MessagesPerMonth = 25'000 };
constexpr PlanLimits PLUS_LIMITS{ .CallsPerMinute = 300, .CallsPerMonth = 1'000'000, .MessagesPerMonth = 250'000 };
constexpr PlanLimits PRO_LIMITS{ .CallsPerMinute = 1'200, .CallsPerMonth = 10'000'000, .MessagesPerMonth = 2'000'000 };

[[nodiscard]] constexpr const PlanLimits& LimitsOf(Plan plan)
{
    switch (plan)
    {
    case Plan::Plus:
        return PLUS_LIMITS;
    case Plan::Pro:
        return PRO_LIMITS;
    case Plan::Free:
        break;
    }

    return FREE_LIMITS;
}

/**
 * @brief The name of a plan, as the user_plans table and the API spell it.
 */
[[nodiscard]] constexpr std::string_view PlanName(Plan plan)
{
    switch (plan)
    {
    case Plan::Plus:
        return "plus";
    case Plan::Pro:
        return "pro";
    case Plan::Free:
        break;
    }

    return "free";
}

/**
 * @brief The plan with the given name, or std::nullopt when there is none.
 */
[[nodiscard]] constexpr std::optional<Plan> ParsePlan(std::string_view name)
{
    for (const Plan plan : { Plan::Free, Plan::Plus, Plan::Pro })
    {
        if (PlanName(plan) == name)
        {
            return plan;
        }
    }

    return std::nullopt;
}

} // namespace QuikPush

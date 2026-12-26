// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#include <pushserver/limits/planlimits.hpp>

#include <catch2/catch_test_macros.hpp>

#include <optional>

namespace QuikPush::Tests
{

TEST_CASE("Every plan has its limits", "[limits]")
{
    const PlanLimits& free = LimitsOf(Plan::Free);
    CHECK(free.CallsPerMinute == 60);
    CHECK(free.CallsPerMonth == 100000);
    CHECK(free.MessagesPerDay == 5000);
    CHECK(free.MessagesPerMonth == 25000);

    const PlanLimits& plus = LimitsOf(Plan::Plus);
    CHECK(plus.CallsPerMinute == 300);
    CHECK(plus.CallsPerMonth == 1000000);
    CHECK_FALSE(plus.MessagesPerDay.has_value());
    CHECK(plus.MessagesPerMonth == 250000);

    const PlanLimits& pro = LimitsOf(Plan::Pro);
    CHECK(pro.CallsPerMinute == 1200);
    CHECK(pro.CallsPerMonth == 10000000);
    CHECK_FALSE(pro.MessagesPerDay.has_value());
    CHECK(pro.MessagesPerMonth == 2000000);
}

TEST_CASE("Plan names are read and written the same way", "[limits]")
{
    CHECK(PlanName(Plan::Free) == "free");
    CHECK(PlanName(Plan::Plus) == "plus");
    CHECK(PlanName(Plan::Pro) == "pro");
    CHECK(ParsePlan("free") == Plan::Free);
    CHECK(ParsePlan("plus") == Plan::Plus);
    CHECK(ParsePlan("pro") == Plan::Pro);
    CHECK(ParsePlan("Pro") == std::nullopt);
    CHECK(ParsePlan("") == std::nullopt);
}

} // namespace QuikPush::Tests

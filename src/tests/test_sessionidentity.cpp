// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#include <pushserver/auth/sessionidentity.hpp>

#include <catch2/catch_test_macros.hpp>
#include <stduuid/uuid.h>

#include <optional>

namespace QuikPush::Tests
{

TEST_CASE("ParseSessionIdentity reads identity_id", "[auth]")
{
    const std::optional<uuids::uuid> identity = ParseSessionIdentity(R"({"identity_id":"3d10043a-7658-4eac-aed6-f72fd0067f4b","other":1})");

    REQUIRE(identity.has_value());
    CHECK(uuids::to_string(*identity) == "3d10043a-7658-4eac-aed6-f72fd0067f4b");
}

TEST_CASE("ParseSessionIdentity rejects an unusable response without throwing", "[auth]")
{
    CHECK_FALSE(ParseSessionIdentity("").has_value());
    CHECK_FALSE(ParseSessionIdentity("{not json").has_value());
    CHECK_FALSE(ParseSessionIdentity(R"({"identity_id":""})").has_value());
    CHECK_FALSE(ParseSessionIdentity(R"({"identity_id":"not-a-uuid"})").has_value());
    CHECK_FALSE(ParseSessionIdentity(R"({"session":"abc"})").has_value());
    CHECK_FALSE(ParseSessionIdentity(R"({"identity_id":42})").has_value());
    CHECK_FALSE(ParseSessionIdentity(R"(["identity_id"])").has_value());
}

} // namespace QuikPush::Tests

// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#include <pushserver/push/devicetokenhash.hpp>

#include <catch2/catch_test_macros.hpp>

#include <string>

namespace QuikPush::Tests
{

TEST_CASE("HashDeviceToken returns the first 8 hex characters of the token's SHA-256", "[push]")
{
    CHECK(HashDeviceToken("fcm-token-phone") == "47f27e19");
    CHECK(HashDeviceToken("") == "e3b0c442");
}

} // namespace QuikPush::Tests

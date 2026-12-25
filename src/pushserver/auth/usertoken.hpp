// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#pragma once

#include <optional>
#include <string>
#include <string_view>

namespace QuikPush
{

/**
 * @brief Creates a new secret token: "token_" and 32 random bytes in unpadded URL-safe Base64, 49 characters in all.
 * @return The token, or std::nullopt when the system has no secure random bytes to give.
 */
[[nodiscard]] std::optional<std::string> GenerateUserToken();

/**
 * @brief Whether the text has the form that GenerateUserToken() creates. It says nothing about the token being known.
 */
[[nodiscard]] bool IsUserToken(std::string_view text);

/**
 * @brief Turns a token into the value that is stored instead of it.
 *
 * A fast hash without a salt is enough here, unlike for a password, because a token holds 256 random bits.
 *
 * @param token The whole token, with its prefix.
 * @return The SHA-256 as 64 lowercase hex characters, or std::nullopt when hashing fails.
 */
[[nodiscard]] std::optional<std::string> HashUserToken(std::string_view token);

/**
 * @brief Whether the text has the form that HashUserToken() returns. It says nothing about the token being known.
 */
[[nodiscard]] bool IsUserTokenHash(std::string_view text);

} // namespace QuikPush

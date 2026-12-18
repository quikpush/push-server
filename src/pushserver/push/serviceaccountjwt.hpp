// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#pragma once

#include <pushserver/utils/error.hpp>

#include <chrono>
#include <expected>
#include <filesystem>
#include <string>

namespace QuikPush
{

/**
 * @brief Creates the signed JWT a Google service account exchanges for an FCM access token.
 * @param clientEmail The service account's email address.
 * @param privateKeyPath The service account's RSA private key in PEM format; it is read on every call.
 * @param issuedAt When the JWT starts being valid; it expires an hour later.
 * @return The RS256 JWT, which is a credential, or an Error when the key cannot be read or used.
 */
[[nodiscard]] std::expected<std::string, Error> CreateServiceAccountJwt(const std::string& clientEmail, const std::filesystem::path& privateKeyPath, std::chrono::system_clock::time_point issuedAt);

} // namespace QuikPush

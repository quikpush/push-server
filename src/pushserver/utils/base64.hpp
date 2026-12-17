// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <string_view>

namespace QuikPush
{

/**
 * @brief Encodes bytes as unpadded URL-safe Base64 (RFC 4648 section 5), the encoding JWTs use.
 */
[[nodiscard]] std::string EncodeBase64Url(std::span<const uint8_t> data);

/**
 * @brief Encodes the bytes of a string; see the overload above.
 */
[[nodiscard]] std::string EncodeBase64Url(std::string_view data);

} // namespace QuikPush

// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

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

/**
 * @brief Decodes URL-safe Base64 (RFC 4648 section 5), with or without padding.
 *
 * Only the canonical form is accepted, so that each byte sequence has one unpadded text: no other characters, padding
 * of the right length or none at all, and zero in the bits that the last character does not use.
 *
 * @return The bytes, or std::nullopt when the text is not such an encoding.
 */
[[nodiscard]] std::optional<std::vector<uint8_t>> DecodeBase64Url(std::string_view encoded);

} // namespace QuikPush

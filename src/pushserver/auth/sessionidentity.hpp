// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#pragma once

#include <stduuid/uuid.h>

#include <optional>
#include <string_view>

namespace QuikPush
{

/**
 * @brief Reads the user's id from the auth service's response to a valid session.
 * @param response The JSON response, for example {"identity_id":"<uuid>"}.
 * @return The id, or std::nullopt when the response is malformed, has no identity_id, or the identity_id is not a UUID.
 */
[[nodiscard]] std::optional<uuids::uuid> ParseSessionIdentity(std::string_view response);

} // namespace QuikPush

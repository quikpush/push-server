// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#pragma once

#include <string>

namespace QuikPush
{

/**
 * @brief Turns a device token into a short value that is safe to log.
 *
 * A device token is enough to address pushes to a device, so it is a secret and is never logged. The result is the
 * first 8 hex characters of the token's SHA-256: stable, so log lines about one device can be correlated, but it
 * reveals nothing of the token.
 *
 * @param deviceToken The FCM or APNs device token, or the identifier of a browser.
 * @return 8 lowercase hex characters, or an empty string when hashing fails.
 */
[[nodiscard]] std::string HashDeviceToken(const std::string& deviceToken);

} // namespace QuikPush

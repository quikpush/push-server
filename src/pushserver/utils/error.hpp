// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#pragma once

#include <string>

namespace QuikPush
{

/**
 * @brief Why an operation failed, as text for the log or an API caller. It never contains a secret.
 */
struct Error
{
    std::string Message;
};

} // namespace QuikPush

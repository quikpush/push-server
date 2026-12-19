// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#include <pushserver/auth/sessionidentity.hpp>

#include <pushserver/utils/error.hpp>
#include <pushserver/utils/json.hpp>

#include <nlohmann/json.hpp>
#include <nlohmann/json_fwd.hpp>
#include <stduuid/uuid.h>

#include <expected>
#include <optional>
#include <string>
#include <string_view>

namespace QuikPush
{

std::optional<uuids::uuid> ParseSessionIdentity(std::string_view response)
{
    const std::expected<nlohmann::json, Error> json = ParseJsonObject(response);
    if (!json.has_value())
    {
        return std::nullopt;
    }

    const auto identityIt = json->find("identity_id");
    if (identityIt == json->end() || !identityIt->is_string())
    {
        return std::nullopt;
    }

    return uuids::uuid::from_string(identityIt->get_ref<const std::string&>());
}

} // namespace QuikPush

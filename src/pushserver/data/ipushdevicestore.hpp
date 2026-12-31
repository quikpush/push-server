// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#pragma once

#include <pushserver/push/webpushsubscription.hpp>

#include <drogon/utils/coroutine.h>
#include <stduuid/uuid.h>

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace QuikPush
{

/**
 * @brief One device registered for push notifications.
 */
struct PushDevice
{
    std::string DeviceName;
    std::string DeviceToken;
    std::string Platform;
    std::chrono::system_clock::time_point LastSeen{};
    std::optional<WebPushSubscription> Subscription{}; // browsers only
};

/**
 * @brief What IPushDeviceStore::UpsertDevice did.
 */
enum class PushDeviceUpsertResult : uint8_t
{
    Inserted,
    Updated,
    Failed
};

/**
 * @brief What IPushDeviceStore::RemoveDevice did.
 */
enum class PushDeviceRemoveResult : uint8_t
{
    Removed,
    NotFound,
    Failed
};

/**
 * @brief Push device registrations, shared by every server instance.
 *
 * PushServer reads a user's devices from the store on every send instead of keeping its own copy, so a device
 * registered on one instance is reached by all of them. Calls may come from several threads at once.
 */
class IPushDeviceStore
{
public:
    virtual ~IPushDeviceStore() = default;

    /**
     * @brief Registers a device for a user, or replaces what is stored of a registered one, the subscription too.
     *
     * The same device may be registered for several users; each registration is separate.
     */
    [[nodiscard]] virtual drogon::Task<PushDeviceUpsertResult> UpsertDevice(std::string_view deviceName, uuids::uuid userId, PushDevice device) = 0;

    /**
     * @brief Removes one device of a user.
     */
    [[nodiscard]] virtual drogon::Task<PushDeviceRemoveResult> RemoveDevice(uuids::uuid userId, std::string deviceToken) = 0;

    /**
     * @brief Lists the devices registered for a user, ordered by device token.
     * @return The devices, empty when there are none, or std::nullopt when the store could not be read.
     */
    [[nodiscard]] virtual drogon::Task<std::optional<std::vector<PushDevice>>> FindDevices(uuids::uuid userId) = 0;
};

} // namespace QuikPush

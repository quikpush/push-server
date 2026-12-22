// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#pragma once

#include <pushserver/data/ipushdevicestore.hpp>

#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace QuikPush::Tests
{

/**
 * @brief In-memory IPushDeviceStore that can be told to fail its calls. Thread-safe.
 *
 * Several PushServer instances can share one fake, as server instances share the Postgres table.
 */
class FakePushDeviceStore final : public IPushDeviceStore
{
public:
    [[nodiscard]] drogon::Task<PushDeviceUpsertResult> UpsertDevice(std::string_view deviceName, uuids::uuid userId, PushDevice device) override;
    [[nodiscard]] drogon::Task<PushDeviceRemoveResult> RemoveDevice(uuids::uuid userId, std::string deviceToken) override;
    [[nodiscard]] drogon::Task<std::optional<std::vector<PushDevice>>> FindDevices(uuids::uuid userId) override;

    /**
     * @brief Stores a device directly, bypassing the failure switches.
     */
    void SeedDevice(const uuids::uuid& userId, const PushDevice& device);

    /**
     * @brief Reads one stored device, bypassing the failure switches.
     */
    [[nodiscard]] std::optional<PushDevice> FindDevice(const uuids::uuid& userId, const std::string& deviceToken) const;

    void SetUpsertFails(bool fails);
    void SetRemoveFails(bool fails);
    void SetFindFails(bool fails);

private:
    mutable std::mutex m_Lock;                                          // guards everything below
    std::map<uuids::uuid, std::map<std::string, PushDevice>> m_Devices; // user, then device token
    bool m_UpsertFails = false;
    bool m_RemoveFails = false;
    bool m_FindFails = false;
};

} // namespace QuikPush::Tests

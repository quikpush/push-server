// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#include <tests/support/fakepushdevicestore.hpp>

#include <pushserver/data/ipushdevicestore.hpp>

#include <drogon/utils/coroutine.h>
#include <stduuid/uuid.h>

#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace QuikPush::Tests
{

drogon::Task<PushDeviceUpsertResult> FakePushDeviceStore::UpsertDevice(std::string_view deviceName, uuids::uuid userId, PushDevice device)
{
    const std::scoped_lock lock(m_Lock);
    if (m_UpsertFails)
    {
        co_return PushDeviceUpsertResult::Failed;
    }

    const bool isNew = m_Devices[userId].insert_or_assign(device.DeviceToken, device).second;
    co_return isNew ? PushDeviceUpsertResult::Inserted : PushDeviceUpsertResult::Updated;
}

drogon::Task<PushDeviceRemoveResult> FakePushDeviceStore::RemoveDevice(uuids::uuid userId, std::string deviceToken)
{
    const std::scoped_lock lock(m_Lock);
    if (m_RemoveFails)
    {
        co_return PushDeviceRemoveResult::Failed;
    }

    const bool isRemoved = m_Devices[userId].erase(deviceToken) > 0;
    co_return isRemoved ? PushDeviceRemoveResult::Removed : PushDeviceRemoveResult::NotFound;
}

drogon::Task<std::optional<std::vector<PushDevice>>> FakePushDeviceStore::FindDevices(uuids::uuid userId)
{
    const std::scoped_lock lock(m_Lock);
    if (m_FindFails)
    {
        co_return std::nullopt;
    }

    std::vector<PushDevice> devices;
    for (const auto& [deviceToken, device] : m_Devices[userId])
    {
        devices.push_back(device);
    }
    co_return devices;
}

void FakePushDeviceStore::SeedDevice(const uuids::uuid& userId, const PushDevice& device)
{
    const std::scoped_lock lock(m_Lock);
    m_Devices[userId].insert_or_assign(device.DeviceToken, device);
}

std::optional<PushDevice> FakePushDeviceStore::FindDevice(const uuids::uuid& userId, const std::string& deviceToken) const
{
    const std::scoped_lock lock(m_Lock);
    const auto user = m_Devices.find(userId);
    if (user == m_Devices.end())
    {
        return std::nullopt;
    }

    const auto device = user->second.find(deviceToken);
    return device != user->second.end() ? std::optional<PushDevice>(device->second) : std::nullopt;
}

void FakePushDeviceStore::SetUpsertFails(bool fails)
{
    const std::scoped_lock lock(m_Lock);
    m_UpsertFails = fails;
}

void FakePushDeviceStore::SetRemoveFails(bool fails)
{
    const std::scoped_lock lock(m_Lock);
    m_RemoveFails = fails;
}

void FakePushDeviceStore::SetFindFails(bool fails)
{
    const std::scoped_lock lock(m_Lock);
    m_FindFails = fails;
}

} // namespace QuikPush::Tests

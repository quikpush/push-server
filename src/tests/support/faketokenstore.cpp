// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#include <tests/support/faketokenstore.hpp>

#include <pushserver/auth/usertoken.hpp>
#include <pushserver/data/itokenstore.hpp>
#include <pushserver/data/token.hpp>

#include <drogon/utils/coroutine.h>
#include <stduuid/uuid.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <expected>
#include <functional>
#include <iterator>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace QuikPush::Tests
{

drogon::Task<std::expected<std::string, TokenCreateError>> FakeTokenStore::CreateToken(uuids::uuid owner, NewUserToken token)
{
    const std::optional<std::string> secret = GenerateUserToken();
    const std::optional<std::string> hash = secret.has_value() ? HashUserToken(*secret) : std::nullopt;
    if (!hash.has_value())
    {
        co_return std::unexpected(TokenCreateError::Failed);
    }

    const std::scoped_lock lock(m_Lock);
    if (m_DeletedOwners.contains(owner))
    {
        co_return std::unexpected(TokenCreateError::OwnerDeleted);
    }

    if (std::ranges::any_of(m_Tokens, [&](const UserToken& stored) { return stored.Owner == owner && stored.Name == token.Name; }))
    {
        co_return std::unexpected(TokenCreateError::DuplicateName);
    }

    if (std::ranges::count(m_Tokens, owner, &UserToken::Owner) >= static_cast<std::ptrdiff_t>(MAX_TOKENS_PER_USER))
    {
        co_return std::unexpected(TokenCreateError::LimitReached);
    }

    m_Tokens.push_back(UserToken{ .TokenHash = *hash, .Owner = owner, .Name = token.Name, .Description = token.Description, .CreatedAt = std::chrono::system_clock::now(), .ExpiresAt = token.ExpiresAt, .Permissions = token.Permissions });
    co_return *secret;
}

drogon::Task<std::optional<std::vector<UserToken>>> FakeTokenStore::FindTokens(uuids::uuid owner)
{
    const std::scoped_lock lock(m_Lock);
    std::vector<UserToken> tokens;
    std::ranges::copy_if(m_Tokens, std::back_inserter(tokens), [&owner](const UserToken& token) { return token.Owner == owner; });
    std::ranges::sort(tokens, [](const UserToken& left, const UserToken& right) { return std::tie(left.Name, left.TokenHash) < std::tie(right.Name, right.TokenHash); });
    co_return tokens;
}

drogon::Task<std::expected<UserToken, TokenValidationError>> FakeTokenStore::ValidateToken(std::string token)
{
    const std::optional<std::string> hash = HashUserToken(token);
    if (!hash.has_value())
    {
        co_return std::unexpected(TokenValidationError::Failed);
    }

    const std::scoped_lock lock(m_Lock);
    if (m_ValidateFails)
    {
        co_return std::unexpected(TokenValidationError::Failed);
    }

    const std::chrono::system_clock::time_point now = std::chrono::system_clock::now();
    const auto stored = std::ranges::find(m_Tokens, *hash, &UserToken::TokenHash);
    if (stored == m_Tokens.end() || (stored->ExpiresAt.has_value() && *stored->ExpiresAt <= now))
    {
        co_return std::unexpected(TokenValidationError::Invalid);
    }

    stored->LastUsed = now;
    co_return *stored;
}

drogon::Task<TokenRemoveResult> FakeTokenStore::RemoveToken(uuids::uuid owner, std::string tokenHash)
{
    const std::scoped_lock lock(m_Lock);
    ++m_RemoveCallCount;
    if (m_RemoveFails)
    {
        co_return TokenRemoveResult::Failed;
    }

    const size_t removed = std::erase_if(m_Tokens, [&](const UserToken& token) { return token.Owner == owner && token.TokenHash == tokenHash; });
    co_return removed > 0 ? TokenRemoveResult::Removed : TokenRemoveResult::NotFound;
}

drogon::Task<bool> FakeTokenStore::RemoveTokens(uuids::uuid owner)
{
    const std::scoped_lock lock(m_Lock);
    if (m_RemoveAllFails)
    {
        co_return false;
    }

    std::erase_if(m_Tokens, [&owner](const UserToken& token) { return token.Owner == owner; });
    m_DeletedOwners.insert_or_assign(owner, Deletion{ .IsCompleted = false, .Since = std::chrono::system_clock::now() });
    co_return true;
}

drogon::Task<bool> FakeTokenStore::CancelOwnerDeletion(uuids::uuid owner)
{
    std::function<void()> onWrite;
    {
        const std::scoped_lock lock(m_Lock);
        onWrite = m_OnDeletionWrite;
    }
    if (onWrite)
    {
        onWrite();
    }

    const std::scoped_lock lock(m_Lock);
    if (m_CancelDeletionFails)
    {
        co_return false;
    }

    const std::map<uuids::uuid, Deletion>::const_iterator deletion = m_DeletedOwners.find(owner);
    if (deletion != m_DeletedOwners.end() && !deletion->second.IsCompleted)
    {
        m_DeletedOwners.erase(deletion);
    }
    co_return true;
}

drogon::Task<bool> FakeTokenStore::CompleteOwnerDeletion(uuids::uuid owner)
{
    std::function<void()> onWrite;
    {
        const std::scoped_lock lock(m_Lock);
        onWrite = m_OnDeletionWrite;
    }
    if (onWrite)
    {
        onWrite();
    }

    const std::scoped_lock lock(m_Lock);
    if (m_CompleteDeletionFails)
    {
        co_return false;
    }

    std::erase_if(m_Tokens, [&owner](const UserToken& token) { return token.Owner == owner; });
    m_DeletedOwners.insert_or_assign(owner, Deletion{ .IsCompleted = true, .Since = std::chrono::system_clock::now() });
    co_return true;
}

drogon::Task<std::optional<std::vector<uuids::uuid>>> FakeTokenStore::FindCompletedDeletions(std::optional<uuids::uuid> after)
{
    const std::scoped_lock lock(m_Lock);
    if (m_FindDeletionsFails)
    {
        co_return std::nullopt;
    }

    std::vector<uuids::uuid> owners;
    for (const auto& [owner, deletion] : m_DeletedOwners)
    {
        if (owners.size() < FAKE_DELETION_PAGE_SIZE && (!after.has_value() || *after < owner) && deletion.IsCompleted && IsOld(deletion))
        {
            owners.push_back(owner);
        }
    }
    co_return owners;
}

drogon::Task<std::optional<size_t>> FakeTokenStore::RemoveCompletedDeletion(uuids::uuid owner)
{
    const std::scoped_lock lock(m_Lock);
    if (m_RemoveDeletionFails)
    {
        co_return std::nullopt;
    }

    co_return std::erase_if(m_DeletedOwners, [&owner](const auto& deletion) { return deletion.first == owner && deletion.second.IsCompleted && IsOld(deletion.second); });
}

drogon::Task<std::optional<size_t>> FakeTokenStore::RemoveUnfinishedDeletions()
{
    const std::scoped_lock lock(m_Lock);
    if (m_RemoveDeletionFails)
    {
        co_return std::nullopt;
    }

    co_return std::erase_if(m_DeletedOwners, [](const auto& deletion) { return !deletion.second.IsCompleted && IsOld(deletion.second); });
}

void FakeTokenStore::AgeDeletion(uuids::uuid owner, std::chrono::seconds age)
{
    const std::scoped_lock lock(m_Lock);
    m_DeletedOwners.at(owner).Since -= age;
}

void FakeTokenStore::SetFindDeletionsFails(bool fails)
{
    const std::scoped_lock lock(m_Lock);
    m_FindDeletionsFails = fails;
}

void FakeTokenStore::SetRemoveDeletionFails(bool fails)
{
    const std::scoped_lock lock(m_Lock);
    m_RemoveDeletionFails = fails;
}

bool FakeTokenStore::IsOld(const Deletion& deletion)
{
    return deletion.Since < std::chrono::system_clock::now() - DELETION_MARK_LIFETIME;
}

void FakeTokenStore::SetValidateFails(bool fails)
{
    const std::scoped_lock lock(m_Lock);
    m_ValidateFails = fails;
}

void FakeTokenStore::SetCancelDeletionFails(bool fails)
{
    const std::scoped_lock lock(m_Lock);
    m_CancelDeletionFails = fails;
}

void FakeTokenStore::SetCompleteDeletionFails(bool fails)
{
    const std::scoped_lock lock(m_Lock);
    m_CompleteDeletionFails = fails;
}

void FakeTokenStore::SetOnDeletionWrite(std::function<void()> onWrite)
{
    const std::scoped_lock lock(m_Lock);
    m_OnDeletionWrite = std::move(onWrite);
}

bool FakeTokenStore::IsOwnerDeleted(uuids::uuid owner) const
{
    const std::scoped_lock lock(m_Lock);
    return m_DeletedOwners.contains(owner);
}

bool FakeTokenStore::IsDeletionCompleted(uuids::uuid owner) const
{
    const std::scoped_lock lock(m_Lock);
    const std::map<uuids::uuid, Deletion>::const_iterator deletion = m_DeletedOwners.find(owner);
    return deletion != m_DeletedOwners.end() && deletion->second.IsCompleted;
}

void FakeTokenStore::SetRemoveAllFails(bool fails)
{
    const std::scoped_lock lock(m_Lock);
    m_RemoveAllFails = fails;
}

void FakeTokenStore::SetRemoveFails(bool fails)
{
    const std::scoped_lock lock(m_Lock);
    m_RemoveFails = fails;
}

size_t FakeTokenStore::RemoveCallCount() const
{
    const std::scoped_lock lock(m_Lock);
    return m_RemoveCallCount;
}

} // namespace QuikPush::Tests

// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#pragma once

#include <pushserver/kratos/types.hpp>

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace QuikPush
{

class KratosClient final
{
public:
    KratosClient(const std::string& adminUrl, const std::string& publicUrl);
    ~KratosClient();

    KratosClient(const KratosClient&) = delete;
    KratosClient& operator=(const KratosClient&) = delete;

    KratosClient(KratosClient&&) noexcept;
    KratosClient& operator=(KratosClient&&) noexcept;

    KratosResult<KratosIdentity> CreateIdentity(const std::string& username, const std::string& password, const std::string& recoveryEmail, int32_t mode);
    KratosResult<KratosIdentity> GetIdentity(const std::string& identityId);
    KratosResult<KratosIdentity> GetIdentityByUsername(const std::string& username);
    KratosResult<KratosIdentity> UpdateIdentityTraits(const std::string& identityId, const KratosTraits& traits);
    KratosResult<KratosIdentity> UpdateIdentityMetadata(const std::string& identityId, const KratosMetadataPublic& metadata);
    KratosResult<bool> DeleteIdentity(const std::string& identityId);
    KratosResult<std::vector<KratosIdentity>> ListIdentities(int32_t perPage = 100, int32_t page = 0);
    KratosResult<KratosIdentity> SetIdentityState(const std::string& identityId, bool active);

    KratosResult<KratosSession> GetSession(const std::string& sessionToken);
    KratosResult<KratosSession> ValidateSession(const std::string& sessionToken);
    KratosResult<KratosSession> ExtendSession(const std::string& sessionToken);
    KratosResult<bool> RevokeSession(const std::string& sessionId);
    KratosResult<bool> RevokeIdentitySessions(const std::string& identityId);

    KratosResult<KratosLoginFlow> CreateLoginFlow();
    KratosResult<KratosSession> SubmitLoginPassword(const std::string& flowId, const std::string& username, const std::string& password);
    KratosResult<KratosSession> SubmitLoginWebAuthn(const std::string& flowId, const std::string& username, const std::string& credentialJson);

    KratosResult<bool> UpdatePassword(const std::string& identityId, const std::string& newPassword);
    KratosResult<bool> VerifyPassword(const std::string& identityId, const std::string& password);

    KratosResult<KratosRecoveryFlow> CreateRecoveryFlow();

    KratosResult<bool> SubmitRecoveryEmail(const std::string& flowId, const std::string& email);

    KratosResult<std::vector<KratosWebAuthnCredential>> ListWebAuthnCredentials(const std::string& identityId);

    KratosResult<KratosSettingsFlow> CreateSettingsFlow(const std::string& sessionToken);

    KratosResult<std::string> GetWebAuthnRegistrationOptions(const std::string& flowId, const std::string& sessionToken);

    KratosResult<bool> CompleteWebAuthnRegistration(const std::string& flowId, const std::string& sessionToken, const std::string& credentialJson);
    KratosResult<std::string> GetWebAuthnLoginOptions(const std::string& flowId, const std::string& username);
    KratosResult<bool> DeleteWebAuthnCredential(const std::string& identityId, const std::string& credentialId);

    KratosResult<std::string> WhoAmI(const std::string& sessionToken) const;
    KratosResult<std::string> GetUserId(const std::string& username) const;

    bool IsHealthy();

private:
    class Impl;
    std::unique_ptr<Impl> m_Impl;
};

} // namespace QuikPush

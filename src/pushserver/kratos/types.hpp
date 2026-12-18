// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace QuikPush
{

/** Kratos identity traits (as defined in identity schema) */
struct KratosTraits
{
    std::string Username;
    std::string DisplayName;
    std::string RecoveryEmail;
    int32_t AccountMode = 1;  // Default: Opportunistic
};

/** Kratos identity metadata (public, stored encrypted keys) */
struct KratosMetadataPublic
{
    std::string EncryptedKek;                   // KEK encrypted with user's master key (from password)
    std::vector<std::string> EncryptedKekBackups; // KEK encrypted with each recovery code (parallel to RecoveryCodeHashes)
    std::string EncryptedKekService;            // KEK encrypted with service KEK (Trustful/Opportunistic only)
    std::string MasterKeySalt;
    std::string IngestPublicKey;                // Public key for outside encryption
    std::string EncryptedIngestPrivateKey;      // Private key encrypted with KEK
    std::map<std::string, std::string> Deks;    // type -> encrypted DEK
    std::vector<std::string> RecoveryCodeHashes;  // BLAKE2b-256 hashes of unused recovery codes (hex, parallel to EncryptedKekBackups)
};

/** Kratos identity object */
struct KratosIdentity
{
    std::string Id;
    std::string SchemaId;
    std::string State;
    KratosTraits Traits;
    KratosMetadataPublic MetadataPublic;
    std::string CreatedAt;
    std::string UpdatedAt;
};

/** Kratos session object */
struct KratosSession
{
    std::string Id;
    std::string Token;
    bool Active = false;
    std::string ExpiresAt;
    std::string AuthenticatedAt;
    std::string IssuedAt;
    KratosIdentity Identity;
};

/** Kratos flow object (for self-service flows) */
struct KratosFlow
{
    std::string Id;
    std::string Type;
    std::string ExpiresAt;
    std::string IssuedAt;
    std::string RequestUrl;
    std::string State;
};

/** Kratos login flow */
struct KratosLoginFlow : KratosFlow
{
    bool Refresh = false;
    std::string RequestedAal;
};

/** Kratos registration flow */
struct KratosRegistrationFlow : KratosFlow
{
    // Registration-specific fields
};

/** Kratos recovery flow */
struct KratosRecoveryFlow : KratosFlow
{
    std::string State;
};

/** Kratos settings flow */
struct KratosSettingsFlow : KratosFlow
{
    KratosIdentity Identity;
};

/** WebAuthn credential */
struct KratosWebAuthnCredential
{
    std::string Id;
    std::string PublicKey;
    std::string AttestationType;
    std::string AddedAt;
    std::string DisplayName;
    bool IsPasswordless = false;
};

/** Kratos error response */
struct KratosError
{
    int32_t Code = 0;
    std::string Status;
    std::string Reason;
    std::string Message;

    bool HasError() const
    {
        return Code != 0 || !Message.empty();
    }
};

/** Result wrapper for Kratos operations */
template <typename T>
struct KratosResult
{
    std::optional<T> Value;
    KratosError Error;

    bool Success() const
    {
        return Value.has_value() && !Error.HasError();
    }

    const T& operator*() const
    {
        return *Value;
    }

    const T* operator->() const
    {
        return &(*Value);
    }
};

} // namespace QuikPush

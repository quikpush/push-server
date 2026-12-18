// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#include <pushserver/kratos/kratosclient.hpp>

#include <catch2/catch_all.hpp>

#include <ctime>
#include <string>

// Note: These tests require a running Kratos instance
// Mark them as integration tests that can be skipped

TEST_CASE("KratosClient construction", "[kratos]")
{
    // Should not throw during construction
    const QuikPush::KratosClient client("http://127.0.0.1:4434", "http://127.0.0.1:4433");
    SUCCEED("KratosClient constructed successfully");
}

TEST_CASE("KratosClient move semantics", "[kratos]")
{
    QuikPush::KratosClient client1("http://127.0.0.1:4434", "http://127.0.0.1:4433");

    // Move construction
    QuikPush::KratosClient client2(std::move(client1));

    // Move assignment
    QuikPush::KratosClient client3("http://localhost:4434", "http://localhost:4433");
    client3 = std::move(client2);
}

// Integration tests - require running Kratos
// These are marked with [.integration] to skip by default

TEST_CASE("KratosClient health check", "[kratos][.integration]")
{
    QuikPush::KratosClient client("http://127.0.0.1:4434", "http://127.0.0.1:4433");

    const bool healthy = client.IsHealthy();
    REQUIRE(healthy);
}

TEST_CASE("KratosClient create and delete identity", "[kratos][.integration]")
{
    QuikPush::KratosClient client("http://127.0.0.1:4434", "http://127.0.0.1:4433");

    // Create identity
    const QuikPush::KratosResult<QuikPush::KratosIdentity> createResult = client.CreateIdentity(
        "test_user_" + std::to_string(std::time(nullptr)),
        "test_password_123",
        "test@example.com",
        1);

    REQUIRE(createResult.Success());
    REQUIRE_FALSE(createResult->Id.empty());

    const std::string identityId = createResult->Id;

    // Get identity
    const QuikPush::KratosResult<QuikPush::KratosIdentity> getResult = client.GetIdentity(identityId);
    REQUIRE(getResult.Success());
    REQUIRE(getResult->Id == identityId);

    // Delete identity
    const QuikPush::KratosResult<bool> deleteResult = client.DeleteIdentity(identityId);
    REQUIRE(deleteResult.Success());
    REQUIRE(*deleteResult == true);
}

// TEST_CASE("KratosClient session management", "[kratos][.integration]")
// {
//     QuikPush::KratosClient client("http://127.0.0.1:4434", "http://127.0.0.1:4433");
//
//     std::string username = "session_test_" + std::to_string(std::time(nullptr));
//
//     // Create identity
//     QuikPush::KratosResult<QuikPush::KratosIdentity> identity = client.CreateIdentity(
//         username, "password123", "", 1);
//
//     REQUIRE(identity.Success());
//
//     // Create session
//     QuikPush::KratosResult<QuikPush::KratosSession> session = client.CreateSession(identity->Id);
//     REQUIRE(session.Success());
//     REQUIRE(session->Active);
//
//     // Validate session
//     QuikPush::KratosResult<QuikPush::KratosSession> validated = client.ValidateSession(session->Id);
//     REQUIRE(validated.Success());
//
//     // Revoke session
//     QuikPush::KratosResult<bool> revoked = client.RevokeSession(session->Id);
//     REQUIRE(revoked.Success());
//
//     // Cleanup
//     client.DeleteIdentity(identity->Id);
// }

TEST_CASE("KratosClient login flow", "[kratos][.integration]")
{
    QuikPush::KratosClient client("http://127.0.0.1:4434", "http://127.0.0.1:4433");

    const std::string username = "login_test_" + std::to_string(std::time(nullptr));
    const std::string password = "secure_password_123";

    // Create identity
    const QuikPush::KratosResult<QuikPush::KratosIdentity> identity = client.CreateIdentity(username, password, "", 1);

    REQUIRE(identity.Success());

    // Create login flow
    const QuikPush::KratosResult<QuikPush::KratosLoginFlow> flow = client.CreateLoginFlow();
    REQUIRE(flow.Success());
    REQUIRE_FALSE(flow->Id.empty());

    // Submit login
    const QuikPush::KratosResult<QuikPush::KratosSession> session = client.SubmitLoginPassword(flow->Id, username, password);

    REQUIRE(session.Success());
    REQUIRE(session->Active);

    // Cleanup
    client.DeleteIdentity(identity->Id);
}

TEST_CASE("KratosClient password verification", "[kratos][.integration]")
{
    QuikPush::KratosClient client("http://127.0.0.1:4434", "http://127.0.0.1:4433");

    const std::string username = "verify_test_" + std::to_string(std::time(nullptr));
    const std::string password = "correct_password";

    // Create identity
    const QuikPush::KratosResult<QuikPush::KratosIdentity> identity = client.CreateIdentity(username, password, "", 1);

    REQUIRE(identity.Success());

    // Verify correct password
    const QuikPush::KratosResult<bool> correct = client.VerifyPassword(identity->Id, password);
    REQUIRE(correct.Success());
    REQUIRE(*correct == true);

    // Verify wrong password
    const QuikPush::KratosResult<bool> wrong = client.VerifyPassword(identity->Id, "wrong_password");
    // Should fail or return false
    REQUIRE((!wrong.Success() || *wrong == false));

    // Cleanup
    client.DeleteIdentity(identity->Id);
}

TEST_CASE("KratosClient identity state management", "[kratos][.integration]")
{
    QuikPush::KratosClient client("http://127.0.0.1:4434", "http://127.0.0.1:4433");

    const std::string username = "state_test_" + std::to_string(std::time(nullptr));

    // Create identity
    const QuikPush::KratosResult<QuikPush::KratosIdentity> identity = client.CreateIdentity(username, "password", "", 1);

    REQUIRE(identity.Success());
    REQUIRE(identity->State == "active");

    // Disable identity
    const QuikPush::KratosResult<QuikPush::KratosIdentity> disabled = client.SetIdentityState(identity->Id, false);

    REQUIRE(disabled.Success());
    REQUIRE(disabled->State == "inactive");

    // Re-enable identity
    const QuikPush::KratosResult<QuikPush::KratosIdentity> enabled = client.SetIdentityState(identity->Id, true);

    REQUIRE(enabled.Success());
    REQUIRE(enabled->State == "active");

    // Cleanup
    client.DeleteIdentity(identity->Id);
}

TEST_CASE("KratosClient list identities", "[kratos][.integration]")
{
    QuikPush::KratosClient client("http://127.0.0.1:4434", "http://127.0.0.1:4433");

    // List identities
    const QuikPush::KratosResult<std::vector<QuikPush::KratosIdentity>> result = client.ListIdentities();

    REQUIRE(result.Success());
    // May be empty or have identities from previous tests
}

TEST_CASE("KratosClient metadata update", "[kratos][.integration]")
{
    QuikPush::KratosClient client("http://127.0.0.1:4434", "http://127.0.0.1:4433");

    const std::string username = "meta_test_" + std::to_string(std::time(nullptr));

    // Create identity
    const QuikPush::KratosResult<QuikPush::KratosIdentity> identity = client.CreateIdentity(username, "password", "", 1);

    REQUIRE(identity.Success());

    // Update metadata
    QuikPush::KratosMetadataPublic metadata;
    metadata.EncryptedKek = "test_encrypted_kek_base64";
    metadata.MasterKeySalt = "test_salt_base64";
    metadata.Deks["mail"] = "encrypted_mail_dek";
    metadata.Deks["contact"] = "encrypted_contact_dek";

    const QuikPush::KratosResult<QuikPush::KratosIdentity> updated = client.UpdateIdentityMetadata(identity->Id, metadata);

    REQUIRE(updated.Success());

    // Verify metadata was stored
    const QuikPush::KratosResult<QuikPush::KratosIdentity> fetched = client.GetIdentity(identity->Id);
    REQUIRE(fetched.Success());
    REQUIRE(fetched->MetadataPublic.EncryptedKek == "test_encrypted_kek_base64");

    // Cleanup
    client.DeleteIdentity(identity->Id);
}

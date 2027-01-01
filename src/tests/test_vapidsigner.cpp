// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#include <pushserver/options.hpp>
#include <pushserver/push/p256.hpp>
#include <pushserver/push/vapidsigner.hpp>
#include <pushserver/utils/base64.hpp>
#include <pushserver/utils/error.hpp>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>
#include <nlohmann/json_fwd.hpp>
#include <openssl/bn.h>
#include <openssl/ec.h>
#include <openssl/evp.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace QuikPush::Tests
{

namespace
{

// The sender's key pair of the example in RFC 8291 section 5
constexpr const char* PRIVATE_KEY = "yfWPiYE-n46HLnH0KqZOF1fJJU3MYrct3AELtAQ-oRw";
constexpr const char* PUBLIC_KEY = "BP4z9KsN6nGRTbVYI_c7VJSPQTBtkgcy27mlmlMoZIIgDll6e3vCYLocInmYWAmS6TlzAC8wEqKK6PBru3jl7A8";
constexpr const char* SUBJECT = "mailto:push@example.com";
constexpr const char* ORIGIN = "https://fcm.googleapis.com";

constexpr std::chrono::sys_seconds NOW{ std::chrono::seconds(1800000000) };

std::unique_ptr<VapidSigner> CreateSigner()
{
    std::expected<std::unique_ptr<VapidSigner>, Error> signer = VapidSigner::Create(Options::VapidConfig{ .PublicKey = PUBLIC_KEY, .PrivateKey = PRIVATE_KEY, .Subject = SUBJECT });
    REQUIRE(signer.has_value());
    return std::move(*signer);
}

std::string Authorization(VapidSigner& signer, const std::string& origin, std::chrono::system_clock::time_point now)
{
    const std::expected<std::string, Error> authorization = signer.CreateAuthorization(origin, now);
    REQUIRE(authorization.has_value());
    return *authorization;
}

struct Token
{
    nlohmann::json Header;
    nlohmann::json Claims;
    std::string SignedText;
    std::vector<uint8_t> Signature;
};

// Splits "vapid t=<header>.<claims>.<signature>, k=<key>"
Token Parse(const std::string& authorization)
{
    const std::string start = "vapid t=";
    const std::string keyPart = std::string(", k=") + PUBLIC_KEY;
    REQUIRE(authorization.starts_with(start));
    REQUIRE(authorization.ends_with(keyPart));
    const std::string jwt = authorization.substr(start.size(), authorization.size() - start.size() - keyPart.size());
    const size_t firstDot = jwt.find('.');
    const size_t lastDot = jwt.rfind('.');
    REQUIRE(firstDot != std::string::npos);
    REQUIRE(firstDot < lastDot);

    const std::vector<uint8_t> header = DecodeBase64Url(std::string_view(jwt).substr(0, firstDot)).value();
    const std::vector<uint8_t> claims = DecodeBase64Url(std::string_view(jwt).substr(firstDot + 1, lastDot - firstDot - 1)).value();
    return Token{ .Header = nlohmann::json::parse(header), .Claims = nlohmann::json::parse(claims), .SignedText = jwt.substr(0, lastDot), .Signature = DecodeBase64Url(std::string_view(jwt).substr(lastDot + 1)).value() };
}

// Verifies an ES256 signature, which OpenSSL takes in DER
bool IsSignedByTheKey(const Token& token)
{
    if (token.Signature.size() != 64)
    {
        return false;
    }

    const std::unique_ptr<ECDSA_SIG, decltype(&ECDSA_SIG_free)> signature(ECDSA_SIG_new(), &ECDSA_SIG_free);
    REQUIRE(ECDSA_SIG_set0(signature.get(), BN_bin2bn(token.Signature.data(), 32, nullptr), BN_bin2bn(token.Signature.data() + 32, 32, nullptr)) == 1);
    std::vector<uint8_t> der(static_cast<size_t>(i2d_ECDSA_SIG(signature.get(), nullptr)));
    unsigned char* position = der.data(); // NOLINT(misc-const-correctness) i2d writes through it
    REQUIRE(i2d_ECDSA_SIG(signature.get(), &position) == static_cast<int>(der.size()));

    const std::expected<EvpKey, Error> publicKey = LoadP256PublicKey(DecodeBase64Url(PUBLIC_KEY).value());
    REQUIRE(publicKey.has_value());
    const std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> context(EVP_MD_CTX_new(), &EVP_MD_CTX_free);
    REQUIRE(EVP_DigestVerifyInit(context.get(), nullptr, EVP_sha256(), nullptr, publicKey->get()) == 1);
    const unsigned char* const bytes = reinterpret_cast<const unsigned char*>(token.SignedText.data());
    return EVP_DigestVerify(context.get(), der.data(), der.size(), bytes, token.SignedText.size()) == 1;
}

std::string Origin(size_t number)
{
    return "https://" + std::to_string(number) + ".push.apple.com";
}

} // namespace

TEST_CASE("VapidSigner signs a token for the origin that lasts 12 hours", "[webpush]")
{
    const std::unique_ptr<VapidSigner> signer = CreateSigner();
    const Token token = Parse(Authorization(*signer, ORIGIN, NOW));

    CHECK(token.Header == nlohmann::json{ { "typ", "JWT" }, { "alg", "ES256" } });
    CHECK(token.Claims == nlohmann::json{ { "aud", ORIGIN }, { "exp", 1800000000 + (12 * 3600) }, { "sub", SUBJECT } });
    CHECK(IsSignedByTheKey(token));
}

TEST_CASE("VapidSigner pads a signature whose numbers are short", "[webpush]")
{
    const std::unique_ptr<VapidSigner> signer = CreateSigner();

    // A number is a byte short in about 1 of 128 signatures, so among 3000 some are (all but 1 run in 10^10)
    size_t padded = 0;
    size_t verified = 0;
    for (int i = 0; i < 3000; ++i)
    {
        const Token token = Parse(Authorization(*signer, ORIGIN, NOW + std::chrono::hours(13 * i)));
        REQUIRE(token.Signature.size() == 64);
        if (token.Signature[0] == 0 || token.Signature[32] == 0)
        {
            ++padded;
        }
        if (IsSignedByTheKey(token))
        {
            ++verified;
        }
    }

    CHECK(padded > 0);
    CHECK(verified == 3000);
}

TEST_CASE("VapidSigner reuses a token until it has under an hour left", "[webpush]")
{
    const std::unique_ptr<VapidSigner> signer = CreateSigner();
    const std::string first = Authorization(*signer, ORIGIN, NOW);

    CHECK(Authorization(*signer, ORIGIN, NOW) == first);
    CHECK(Authorization(*signer, ORIGIN, NOW + std::chrono::hours(11)) == first);

    const std::chrono::system_clock::time_point later = NOW + std::chrono::hours(11) + std::chrono::seconds(1);
    const std::string renewed = Authorization(*signer, ORIGIN, later);
    CHECK(renewed != first);
    CHECK(Parse(renewed).Claims.at("exp") == 1800000000 + (23 * 3600) + 1);
    CHECK(Authorization(*signer, ORIGIN, later) == renewed);
}

TEST_CASE("VapidSigner renews a token that expires over 24 hours ahead after the clock went back", "[webpush]")
{
    const std::unique_ptr<VapidSigner> signer = CreateSigner();
    const std::string first = Authorization(*signer, ORIGIN, NOW);

    CHECK(Authorization(*signer, ORIGIN, NOW - std::chrono::hours(12)) == first);

    const std::string renewed = Authorization(*signer, ORIGIN, NOW - std::chrono::hours(12) - std::chrono::seconds(1));
    CHECK(renewed != first);
    CHECK(Parse(renewed).Claims.at("exp") == 1800000000 - 1);
}

TEST_CASE("VapidSigner signs for each origin", "[webpush]")
{
    const std::unique_ptr<VapidSigner> signer = CreateSigner();
    const std::string google = Authorization(*signer, ORIGIN, NOW);
    const std::string mozilla = Authorization(*signer, "https://updates.push.services.mozilla.com", NOW);

    CHECK(Parse(google).Claims.at("aud") == ORIGIN);
    CHECK(Parse(mozilla).Claims.at("aud") == "https://updates.push.services.mozilla.com");
    CHECK(Authorization(*signer, ORIGIN, NOW) == google);
}

TEST_CASE("VapidSigner drops the least recently used token when its cache is full", "[webpush]")
{
    // Signatures are random, so a token that was signed again differs from the first one
    const std::unique_ptr<VapidSigner> signer = CreateSigner();
    std::vector<std::string> tokens;
    tokens.reserve(MAX_CACHED_VAPID_TOKENS);
    for (size_t i = 0; i < MAX_CACHED_VAPID_TOKENS; ++i)
    {
        tokens.push_back(Authorization(*signer, Origin(i), NOW));
    }
    CHECK(Authorization(*signer, Origin(0), NOW) == tokens[0]);

    static_cast<void>(Authorization(*signer, Origin(MAX_CACHED_VAPID_TOKENS), NOW));

    CHECK(Authorization(*signer, Origin(0), NOW) == tokens[0]);
    CHECK(Authorization(*signer, Origin(2), NOW) == tokens[2]);
    CHECK(Authorization(*signer, Origin(1), NOW) != tokens[1]);
}

TEST_CASE("VapidSigner keeps a token in use however many origins are made up", "[webpush]")
{
    const std::unique_ptr<VapidSigner> signer = CreateSigner();
    const std::string apple = "https://web.push.apple.com";
    const std::string token = Authorization(*signer, apple, NOW);

    for (size_t i = 0; i < 2 * MAX_CACHED_VAPID_TOKENS; ++i)
    {
        static_cast<void>(Authorization(*signer, Origin(i), NOW));
        if (i % 100 == 0)
        {
            REQUIRE(Authorization(*signer, apple, NOW) == token);
        }
    }

    CHECK(Authorization(*signer, apple, NOW) == token);
}

TEST_CASE("VapidSigner drops unusable tokens before usable ones", "[webpush]")
{
    const std::unique_ptr<VapidSigner> signer = CreateSigner();
    const std::string leastRecentlyUsed = Authorization(*signer, Origin(0), NOW);
    // Signed before the clock went back 20 hours, so it expires too far ahead to be used
    static_cast<void>(Authorization(*signer, Origin(1), NOW + std::chrono::hours(20)));
    for (size_t i = 2; i < MAX_CACHED_VAPID_TOKENS; ++i)
    {
        static_cast<void>(Authorization(*signer, Origin(i), NOW + std::chrono::seconds(1)));
    }

    static_cast<void>(Authorization(*signer, Origin(MAX_CACHED_VAPID_TOKENS), NOW + std::chrono::seconds(1)));

    CHECK(Authorization(*signer, Origin(0), NOW + std::chrono::seconds(1)) == leastRecentlyUsed);
}

TEST_CASE("VapidSigner can be used from several threads", "[webpush][threading]")
{
    const std::unique_ptr<VapidSigner> signer = CreateSigner();
    std::vector<std::vector<std::string>> results(8);
    {
        std::vector<std::jthread> threads;
        threads.reserve(results.size());
        for (std::vector<std::string>& result : results)
        {
            threads.emplace_back([&signer, &result]() {
                result.resize(100);
                for (size_t i = 0; i < 100; ++i)
                {
                    // Catch2's assertions are not thread-safe, so failures are checked afterwards
                    result[i] = signer->CreateAuthorization(Origin(i % 10), NOW).value_or(std::string());
                }
            });
        }
    }

    for (const std::vector<std::string>& result : results)
    {
        CHECK(result == results.front());
    }
    for (size_t i = 0; i < 10; ++i)
    {
        CHECK(IsSignedByTheKey(Parse(results.front().at(i))));
    }
}

TEST_CASE("VapidSigner is not created with a key it cannot use", "[webpush]")
{
    for (const std::string& key : { std::string(), std::string("not base64url"), std::string(43, 'A') })
    {
        CAPTURE(key);
        CHECK_FALSE(VapidSigner::Create(Options::VapidConfig{ .PublicKey = PUBLIC_KEY, .PrivateKey = key, .Subject = SUBJECT }).has_value());
    }
}

} // namespace QuikPush::Tests

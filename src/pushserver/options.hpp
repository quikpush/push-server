// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#pragma once

#include <pushserver/kratos/kratosyamlconfig.hpp>
#include <pushserver/utils/error.hpp>
#include <pushserver/utils/logger.hpp>

#include <cstdint>
#include <expected>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace QuikPush
{

/**
 * @brief The server's configuration, one struct per section of the TOML file. See config/server.toml.
 */
struct Options
{
    struct ServerConfig
    {
        std::string BindAddress = "127.0.0.1";
        uint16_t Port = 8080;
        uint16_t Threads = 0; // 0 means one per CPU core
        std::string ApiKey;
        uint32_t MaxPendingSends = 1000;
        std::vector<std::string> AllowedOrigins; // websites that may call the API from a browser
        bool RegistrationAllowed = false;
        bool EnforceMonthlyCalls = false; // whether the monthly call quota refuses sends; calls are counted either way
    } Server;

    struct KratosConfig final
    {
        std::string AdminUrl{ "http://auth.example.com:4434" };
        std::string PublicUrl{ "http://auth.example.com:4433" };
        std::string ConfigFile{ "/etc/kratos/kratos.yml" };

        /** @brief Session settings parsed from the Kratos config file named by ConfigFile. */
        KratosYamlConfig Yaml;
    } Kratos;

    struct PushConfig
    {
        std::string ProjectId;
        std::string ClientEmail;
        std::filesystem::path FcmPrivateKeyPath;
        uint32_t DeviceExpiryDays = 30;
    } Push;

    struct DatabaseConfig
    {
        std::string Host = "localhost";
        uint16_t Port = 5432;
        std::string Username;
        std::string Password;
        std::string Name;
        uint16_t Connections = 4;
    } Database;

    struct LogConfig
    {
        LogLevel Level = LogLevel::Info;
    } Log;

    struct VapidConfig
    {
        std::string PublicKey;  // unpadded base64url of the uncompressed point, as a browser takes it
        std::string PrivateKey; // base64url of the 32 bytes
        std::string Subject;    // a mailto: or https:// address at which a push service can reach the operator
    } Vapid;
};

/**
 * @brief Reads and checks the options in TOML text.
 * @param text The TOML document.
 * @return The options, or an Error naming the first invalid "section.key". It never contains a configured value, which
 *         may be a secret.
 */
[[nodiscard]] std::expected<Options, Error> ParseOptions(const std::string& text);

/**
 * @brief Reads and checks the options in a TOML file; see ParseOptions.
 */
[[nodiscard]] std::expected<Options, Error> LoadOptions(const std::filesystem::path& path);

} // namespace QuikPush

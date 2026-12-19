// Copyright (c) 2026 Michael Filion
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#include <tests/support/signingkey.hpp>

#include <openssl/bio.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/rsa.h>
#include <openssl/types.h>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <ios>
#include <memory>
#include <random>
#include <stdexcept>
#include <string>
#include <system_error>
#include <vector>

namespace QuikPush::Tests
{

SigningKey::SigningKey()
    : m_Key(EVP_RSA_gen(2048), &EVP_PKEY_free)
    , m_Path(std::filesystem::temp_directory_path() / ("quikpush-test-key-" + std::to_string(std::random_device{}()) + ".pem"))
{
    const std::unique_ptr<BIO, decltype(&BIO_free)> bio(BIO_new(BIO_s_mem()), &BIO_free);
    if (m_Key == nullptr || bio == nullptr || PEM_write_bio_PrivateKey(bio.get(), m_Key.get(), nullptr, nullptr, 0, nullptr, nullptr) != 1)
    {
        throw std::runtime_error("could not create a test key");
    }

    std::string pem(BIO_ctrl_pending(bio.get()), '\0');
    const int readLength = BIO_read(bio.get(), pem.data(), static_cast<int>(pem.size()));
    std::ofstream file(m_Path, std::ios::binary);
    file.write(pem.data(), readLength);
    file.close();
    if (!file)
    {
        throw std::runtime_error("could not write the test key");
    }
}

SigningKey::~SigningKey()
{
    std::error_code ignored;
    std::filesystem::remove(m_Path, ignored);
}

const std::filesystem::path& SigningKey::Path() const
{
    return m_Path;
}

bool SigningKey::Verify(const std::string& signedText, const std::vector<uint8_t>& signature) const
{
    const std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> context(EVP_MD_CTX_new(), &EVP_MD_CTX_free);
    if (context == nullptr || EVP_DigestVerifyInit(context.get(), nullptr, EVP_sha256(), nullptr, m_Key.get()) != 1)
    {
        throw std::runtime_error("could not start verifying");
    }

    const std::vector<uint8_t> data(signedText.begin(), signedText.end());
    return EVP_DigestVerify(context.get(), signature.data(), signature.size(), data.data(), data.size()) == 1;
}

const SigningKey& SharedSigningKey()
{
    static const SigningKey SHARED_KEY;
    return SHARED_KEY;
}

} // namespace QuikPush::Tests

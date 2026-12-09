// Copyright 2019 The Cobalt Authors. All Rights Reserved.
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//     http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.

#include "net/cert/internal/trust_store_in_memory_starboard.h"

#include <dirent.h>

#include "base/files/file_path.h"
#include "base/files/file_util.h"
#include "base/logging.h"
#include "base/memory/ptr_util.h"
#include "base/notreached.h"
#include "base/time/time.h"
#include "net/cert/x509_certificate.h"
#include "net/cert/x509_util.h"
#include "starboard/common/paths.h"
#include "starboard/common/string.h"
#include "starboard/configuration_constants.h"
#include "third_party/boringssl/src/include/openssl/x509.h"
#include "third_party/boringssl/src/pki/cert_errors.h"
#include "third_party/boringssl/src/pki/pem.h"

namespace net {

namespace {
// Each certificate file name is 8 bit hash + ".0" suffix.
const short kCertFileNameLength = 10;
const char kCertificateHeader[] = "CERTIFICATE";

std::vector<std::shared_ptr<const bssl::ParsedCertificate>> GetAllCertsOnDisk(
    const base::FilePath& cert_dir_path) {
  DIR* sb_certs_directory = opendir(cert_dir_path.value().c_str());
  if (!sb_certs_directory) {
// Unit tests, for example, do not use production certificates.
#if defined(OFFICIAL_BUILD)
    SB_CHECK(false);
#else
    DLOG(WARNING) << "ssl/certs directory is not valid, no root certificates"
                     " will be loaded";
#endif
    return {};
  }

  std::vector<std::shared_ptr<const bssl::ParsedCertificate>> certs;
  std::vector<char> dir_entry(kSbFileMaxName);

  struct dirent dirent_buffer;
  struct dirent* dirent;

  while (true) {
    if (dir_entry.size() < static_cast<size_t>(kSbFileMaxName) ||
        !sb_certs_directory || !dir_entry.data()) {
      break;
    }
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"
    int result = readdir_r(sb_certs_directory, &dirent_buffer, &dirent);
#pragma GCC diagnostic pop
    if (result || !dirent) {
      break;
    }
    starboard::strlcpy(dir_entry.data(), dirent->d_name, dir_entry.size());
    if (strlen(dir_entry.data()) != kCertFileNameLength) {
      continue;
    }

    base::FilePath cert_path = cert_dir_path.Append(dir_entry.data());
    std::string cert_buffer;
    CHECK(base::ReadFileToString(cert_path, &cert_buffer))
        << "ssl/certs/" << cert_path.value() << " failed to open.";
    bssl::PEMTokenizer pem_tokenizer(cert_buffer, {kCertificateHeader});
    CHECK(pem_tokenizer.GetNext()) << "Failed to parse PEM from cert file: "
                                   << cert_path.value();
    std::string decoded(pem_tokenizer.data());
    CHECK(!pem_tokenizer.GetNext()) << "Multiple certificates found in "
                                    << cert_path.value();
    auto crypto_buffer = x509_util::CreateCryptoBuffer(decoded);
    CHECK(crypto_buffer) << "Failed to create crypto buffer for "
                         << cert_path.value();
    bssl::CertErrors errors;
    auto parsed = bssl::ParsedCertificate::Create(
        std::move(crypto_buffer), x509_util::DefaultParseCertificateOptions(),
        &errors);
    CHECK(parsed) << "Failed to parse certificate " << cert_path.value()
                  << ": " << errors.ToDebugString();
    certs.push_back(parsed);
  }
  closedir(sb_certs_directory);
  return certs;
}
}  // namespace

TrustStoreInMemoryStarboard::TrustStoreInMemoryStarboard()
    : TrustStoreInMemoryStarboard(
          base::FilePath(starboard::GetCACertificatesPath())) {}

TrustStoreInMemoryStarboard::TrustStoreInMemoryStarboard(
    const base::FilePath& cert_dir_path) {
  for (const auto& cert : GetAllCertsOnDisk(cert_dir_path)) {
    underlying_trust_store_.AddTrustAnchor(cert);
  }
}

// static
std::unique_ptr<TrustStoreInMemoryStarboard>
TrustStoreInMemoryStarboard::CreateForTesting(
    const base::FilePath& cert_dir_path) {
  return base::WrapUnique(new TrustStoreInMemoryStarboard(cert_dir_path));
}

TrustStoreInMemoryStarboard::~TrustStoreInMemoryStarboard() = default;

void TrustStoreInMemoryStarboard::SyncGetIssuersOf(
    const bssl::ParsedCertificate* cert,
    bssl::ParsedCertificateList* issuers) {
  underlying_trust_store_.SyncGetIssuersOf(cert, issuers);
}

bssl::CertificateTrust TrustStoreInMemoryStarboard::GetTrust(
    const bssl::ParsedCertificate* cert) {
  return underlying_trust_store_.GetTrust(cert);
}

std::vector<net::PlatformTrustStore::CertWithTrust>
TrustStoreInMemoryStarboard::GetAllUserAddedCerts() {
  // We will never have user-added certs in Cobalt.
  return {};
}

}  // namespace net

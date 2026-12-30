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

#ifndef NET_CERT_INTERNAL_TRUST_STORE_IN_MEMORY_STARBOARD_H_
#define NET_CERT_INTERNAL_TRUST_STORE_IN_MEMORY_STARBOARD_H_

#include <memory>
#include <vector>

#include "base/files/file_path.h"
#include "net/cert/internal/platform_trust_store.h"
#include "third_party/boringssl/src/pki/trust_store_in_memory.h"

namespace net {

// Wrapper around TrustStoreInMemory to eagerly load trusted root certificates.
class NET_EXPORT TrustStoreInMemoryStarboard : public PlatformTrustStore {
 public:
  // Loads the root certificates bundled with the application.
  TrustStoreInMemoryStarboard();
  ~TrustStoreInMemoryStarboard() override;
  TrustStoreInMemoryStarboard(const TrustStoreInMemoryStarboard&) = delete;
  TrustStoreInMemoryStarboard& operator=(const TrustStoreInMemoryStarboard&) =
      delete;

  // Returns a trust store that loads the root certificates in |cert_dir_path|
  // instead of the ones bundled with the application.
  static std::unique_ptr<TrustStoreInMemoryStarboard> CreateForTesting(
      const base::FilePath& cert_dir_path);

  // TrustStore implementation:
  void SyncGetIssuersOf(const bssl::ParsedCertificate* cert,
                        bssl::ParsedCertificateList* issuers) override;
  bssl::CertificateTrust GetTrust(const bssl::ParsedCertificate* cert) override;

  // net::PlatformTrustStore implementation:
  std::vector<net::PlatformTrustStore::CertWithTrust> GetAllUserAddedCerts()
      override;

  // Returns true if the trust store contains the given ParsedCertificate
  // (matches by DER).
  bool Contains(const bssl::ParsedCertificate* cert) const {
    return underlying_trust_store_.Contains(cert);
  }

 private:
  explicit TrustStoreInMemoryStarboard(const base::FilePath& cert_dir_path);

  bssl::TrustStoreInMemory underlying_trust_store_;
};

}  // namespace net

#endif  // NET_CERT_INTERNAL_TRUST_STORE_IN_MEMORY_STARBOARD_H_

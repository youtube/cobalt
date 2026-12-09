// Copyright 2025 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include <memory>

#include "build/build_config.h"
#include "net/cert/internal/system_trust_store.h"
#include "net/cert/internal/trust_store_chrome.h"
#include "net/net_buildflags.h"

#if BUILDFLAG(IS_COBALT)

namespace net {

namespace {

// This is a system trust store stub that contains only Chrome root store.
// Default Linux implementation delegates System trust store to NSS through a
// runtime-loaded dynamic library, Starboard cannot support this.
//
// Note: Used only for Linux/Starboard builds of Cobalt, as Android can leverage
// the default Android implementation.
class SystemTrustStoreChromeOnly : public SystemTrustStore {
 public:
  explicit SystemTrustStoreChromeOnly(
      std::unique_ptr<TrustStoreChrome> trust_store_chrome)
      : trust_store_chrome_(std::move(trust_store_chrome)) {}

  bssl::TrustStore* GetTrustStore() override {
    return trust_store_chrome_.get();
  }
  bool IsKnownRoot(const bssl::ParsedCertificate* trust_anchor) const override {
    return trust_store_chrome_->Contains(trust_anchor);
  }
  bool IsKnownMtcAnchor(const bssl::MTCAnchor* anchor) const override {
    return trust_store_chrome_->ContainsMTCAnchor(anchor);
  }
  int64_t chrome_root_store_version() const override {
    return trust_store_chrome_->version();
  }

  net::PlatformTrustStore* GetPlatformTrustStore() override { return nullptr; }

  bool IsLocallyTrustedRoot(
      const bssl::ParsedCertificate* trust_anchor) override {
    return false;
  }

  std::optional<base::Time> mtc_metadata_update_time() const override {
    return trust_store_chrome_->mtc_metadata_update_time();
  }

  base::span<const ChromeRootCertConstraints> GetChromeRootConstraints(
      const bssl::CertPathBuilderResultPath* path) const override {
    return trust_store_chrome_->GetConstraintsForCert(path);
  }

  const TrustStoreChrome::MtcAnchorExtraData* GetMTCAnchorData(
      base::span<const uint8_t> log_id) const override {
    return trust_store_chrome_->GetMTCAnchorData(log_id);
  }

  std::optional<bssl::VerifyCertificateChainDelegate::MTCCosigner>
  GetMtcMirrorKey(base::span<const uint8_t> cosigner_id) const override {
    // TODO(crbug.com/452983502): Hook this up to TrustStoreChrome.
    return std::nullopt;
  }

  bool IsMtcCosignerPolicySatisfied(
      const bssl::ParsedCertificate& target_cert,
      base::Time current_time,
      const bssl::MTCAnchor* mtc_anchor,
      base::span<const std::vector<uint8_t>> valid_additional_cosigners)
      const override {
    // TODO(crbug.com/452983502): Hook this up to TrustStoreChrome.
    return false;
  }

  std::optional<int32_t> GetCrsRootIdForCert(
      const bssl::CertPathBuilderResultPath* path) const override {
    return trust_store_chrome_->GetCrsRootIdForCert(path);
  }

  bssl::TrustStore* eutl_trust_store() override {
    return trust_store_chrome_->eutl_trust_store();
  }

 private:
  std::unique_ptr<TrustStoreChrome> trust_store_chrome_;
};
}  // namespace

std::unique_ptr<SystemTrustStore> CreateSslSystemTrustStoreChromeRoot(
    std::unique_ptr<TrustStoreChrome> chrome_root) {
  return std::make_unique<SystemTrustStoreChromeOnly>(std::move(chrome_root));
}

}  // namespace net

#endif  // BUILDFLAG(IS_COBALT)

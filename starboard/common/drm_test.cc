// Copyright 2025 The Cobalt Authors. All Rights Reserved.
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

#include "starboard/common/drm.h"

#include <sstream>
#include <string>

#include "starboard/drm.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace starboard {
namespace {

struct DrmSessionRequestTypeParam {
  SbDrmSessionRequestType type;
  const char* name;
};

class SbDrmSessionRequestTypeTest
    : public ::testing::TestWithParam<DrmSessionRequestTypeParam> {};

TEST_P(SbDrmSessionRequestTypeTest, GetSbDrmSessionRequestTypeName) {
  const auto& [type, name] = GetParam();

  EXPECT_STREQ(GetSbDrmSessionRequestTypeName(type), name);
}

TEST_P(SbDrmSessionRequestTypeTest, StreamInsertionOperator) {
  const auto& [type, name] = GetParam();
  std::stringstream ss;

  ss << type;

  EXPECT_EQ(ss.str(), name);
}

INSTANTIATE_TEST_SUITE_P(
    DrmTest,
    SbDrmSessionRequestTypeTest,
    ::testing::Values(
        DrmSessionRequestTypeParam{kSbDrmSessionRequestTypeLicenseRequest,
                                   "license-request"},
        DrmSessionRequestTypeParam{kSbDrmSessionRequestTypeLicenseRenewal,
                                   "license-renewal"},
        DrmSessionRequestTypeParam{kSbDrmSessionRequestTypeLicenseRelease,
                                   "license-release"},
        DrmSessionRequestTypeParam{
            kSbDrmSessionRequestTypeIndividualizationRequest,
            "individualization-request"}));

struct DrmStatusParam {
  SbDrmStatus status;
  const char* name;
};

class SbDrmStatusTest : public ::testing::TestWithParam<DrmStatusParam> {};

TEST_P(SbDrmStatusTest, GetSbDrmStatusName) {
  const auto& [status, name] = GetParam();

  EXPECT_STREQ(GetSbDrmStatusName(status), name);
}

TEST_P(SbDrmStatusTest, StreamInsertionOperator) {
  const auto& [type, name] = GetParam();
  std::stringstream ss;

  ss << type;

  EXPECT_EQ(ss.str(), name);
}

INSTANTIATE_TEST_SUITE_P(
    DrmTest,
    SbDrmStatusTest,
    ::testing::Values(
        DrmStatusParam{kSbDrmStatusSuccess, "success"},
        DrmStatusParam{kSbDrmStatusTypeError, "type-error"},
        DrmStatusParam{kSbDrmStatusNotSupportedError, "not-supported-error"},
        DrmStatusParam{kSbDrmStatusInvalidStateError, "invalid-state-error"},
        DrmStatusParam{kSbDrmStatusQuotaExceededError, "quota-exceeded-error"},
        DrmStatusParam{kSbDrmStatusUnknownError, "unknown-error"}));

// The predicates are constexpr, so they must be usable in constant expressions.
static_assert(IsWidevineDefaultKeySystem(kWidevineKeySystem));
static_assert(IsWidevineDefaultKeySystem(kWidevineAliasKeySystem));
static_assert(!IsWidevineDefaultKeySystem(kWidevineL3KeySystem));
static_assert(IsWidevineL3KeySystem(kWidevineL3KeySystem));
static_assert(!IsWidevineL3KeySystem(kWidevineKeySystem));

struct KeySystemParam {
  const char* key_system;
  bool is_widevine_default;
  bool is_widevine_l3;
};

class KeySystemTest : public ::testing::TestWithParam<KeySystemParam> {};

TEST_P(KeySystemTest, IsWidevineDefaultKeySystem) {
  const auto& [key_system, is_widevine_default, is_widevine_l3] = GetParam();

  EXPECT_EQ(IsWidevineDefaultKeySystem(key_system), is_widevine_default)
      << "key_system: \"" << key_system << "\"";
}

TEST_P(KeySystemTest, IsWidevineL3KeySystem) {
  const auto& [key_system, is_widevine_default, is_widevine_l3] = GetParam();

  EXPECT_EQ(IsWidevineL3KeySystem(key_system), is_widevine_l3)
      << "key_system: \"" << key_system << "\"";
}

INSTANTIATE_TEST_SUITE_P(
    DrmTest,
    KeySystemTest,
    ::testing::Values(
        KeySystemParam{kWidevineKeySystem, true, false},
        KeySystemParam{kWidevineAliasKeySystem, true, false},
        KeySystemParam{kWidevineL3KeySystem, false, true},
        KeySystemParam{kWidevineForceHdcpKeySystem, false, false},
        // The predicates match the bare key system name exactly.
        KeySystemParam{"", false, false},
        KeySystemParam{"com.youtube.playready", false, false},
        KeySystemParam{"com.widevine.alpha.invalid", false, false},
        KeySystemParam{"com.youtube.widevine.l3.invalid", false, false},
        KeySystemParam{"com.widevine.alpha; encryptionscheme=\"cenc\"", false,
                       false}));

}  // namespace
}  // namespace starboard

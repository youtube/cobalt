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

#include "starboard/shared/starboard/feature_list.h"

#include <climits>
#include <cstddef>
#include <iterator>
#include <limits>

#include "starboard/system.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace starboard {
namespace {
using features::FeatureList;
using features::SbFeatureParamExt;

const SbFeature kStarboardFeatureTestEnabled = {"StarboardFeatureTestEnabled",
                                                true};
const SbFeature kStarboardFeatureTestDisabled = {"StarboardFeatureTestDisabled",
                                                 false};

const SbFeature kFeatures[] = {kStarboardFeatureTestEnabled,
                               kStarboardFeatureTestDisabled};

template <typename T>
SbFeatureParam CreateParam(const char* param_name, T param_value) {
  SbFeatureParam param = {};
  param.feature_name = "StarboardFeatureTestEnabled";
  param.param_name = param_name;
  if constexpr (std::is_same_v<T, bool>) {
    param.type = SbFeatureParamTypeBool;
    param.value.bool_value = param_value;
  } else if constexpr (std::is_same_v<T, int>) {
    param.type = SbFeatureParamTypeInt;
    param.value.int_value = param_value;
  } else if constexpr (std::is_same_v<T, double>) {
    param.type = SbFeatureParamTypeDouble;
    param.value.double_value = param_value;
  } else if constexpr (std::is_convertible_v<T, const char*>) {
    param.type = SbFeatureParamTypeString;
    param.value.string_value = param_value;
  }
  return param;
}
// A specific overload for the time type to avoid ambiguity with int/int64_t
SbFeatureParam CreateTimeParam(const char* param_name, int64_t param_value) {
  SbFeatureParam param = {};
  param.feature_name = "StarboardFeatureTestEnabled";
  param.param_name = param_name;
  param.type = SbFeatureParamTypeTime;
  param.value.time_value = param_value;
  return param;
}

SbFeatureParam CreateSizeTParam(const char* param_name, size_t param_value) {
  SbFeatureParam param = {};
  param.feature_name = "StarboardFeatureTestEnabled";
  param.param_name = param_name;
  param.type = SbFeatureParamTypeSizeT;
  param.value.size_t_value = param_value;
  return param;
}

const SbFeatureParam kParams[] = {
    // Bools
    CreateParam("ParamBoolTrue", true),
    CreateParam("ParamBoolFalse", false),

    // Ints
    CreateParam("ParamIntPositive", 10),
    CreateParam("ParamIntLargePositive", 1234567890),
    CreateParam("ParamIntNegative", -10),
    CreateParam("ParamIntLargeNegative", -1234567890),
    CreateParam("ParamIntZero", 0),

    // Doubles
    CreateParam("ParamDoublePositive", 3.14),
    CreateParam("ParamDoubleLargePositive", 1234567.9876),
    CreateParam("ParamDoubleNegative", -3.14),
    CreateParam("ParamDoubleLargeNegative", -1234567.9876),
    CreateParam("ParamDoubleZero", 0.0),

    // Strings
    CreateParam("ParamStringSunnyDay", "Sunny day"),
    CreateParam("ParamStringEmpty", ""),
    CreateParam("ParamStringWithSymbols", "width=1920; height=1080;"),

    // Time
    CreateTimeParam("ParamTime", 123456789),

    // size_t
    CreateSizeTParam("ParamSizeTZero", 0),
    CreateSizeTParam("ParamSizeTSmallPositive", 42),
    CreateSizeTParam("ParamSizeTIntMax", INT_MAX),
    CreateSizeTParam("ParamSizeTMax", std::numeric_limits<size_t>::max()),
};

}  // namespace

class StarboardFeatureListTest : public ::testing::Test {
 protected:
  static void SetUpTestSuite() {
    FeatureList::InitializeFeatureList(kFeatures, std::size(kFeatures), kParams,
                                       std::size(kParams));
  }
};

TEST_F(StarboardFeatureListTest, CanAccessFeatures) {
  EXPECT_TRUE(FeatureList::IsEnabled(kStarboardFeatureTestEnabled));
  EXPECT_FALSE(FeatureList::IsEnabled(kStarboardFeatureTestDisabled));
}

TEST_F(StarboardFeatureListTest, CanAccessParams) {
  for (const auto& param : kParams) {
    switch (param.type) {
      case SbFeatureParamTypeBool: {
        auto key = SbFeatureParamExt<bool>(kStarboardFeatureTestEnabled,
                                           param.param_name);
        EXPECT_EQ(key.Get(), param.value.bool_value);
        break;
      }
      case SbFeatureParamTypeInt: {
        auto key = SbFeatureParamExt<int>(kStarboardFeatureTestEnabled,
                                          param.param_name);
        EXPECT_EQ(key.Get(), param.value.int_value);
        break;
      }
      case SbFeatureParamTypeDouble: {
        auto key = SbFeatureParamExt<double>(kStarboardFeatureTestEnabled,
                                             param.param_name);
        EXPECT_DOUBLE_EQ(key.Get(), param.value.double_value);
        break;
      }
      case SbFeatureParamTypeString: {
        auto key = SbFeatureParamExt<std::string>(kStarboardFeatureTestEnabled,
                                                  param.param_name);
        EXPECT_EQ(key.Get(), param.value.string_value);
        break;
      }
      case SbFeatureParamTypeTime: {
        auto key = SbFeatureParamExt<int64_t>(kStarboardFeatureTestEnabled,
                                              param.param_name);
        EXPECT_EQ(key.Get(), param.value.time_value);
        break;
      }
      case SbFeatureParamTypeSizeT: {
        auto key = SbFeatureParamExt<size_t>(kStarboardFeatureTestEnabled,
                                             param.param_name);
        EXPECT_EQ(key.Get(), param.value.size_t_value);
        break;
      }
      default:
        FAIL() << "Unhandled parameter type for param: " << param.param_name;
    }
  }
}

TEST_F(StarboardFeatureListTest, FeatureParamExtHasCorrectType) {
  SbFeatureParamExt<bool> bool_param(kStarboardFeatureTestEnabled, "ParamBool");
  EXPECT_EQ(SbFeatureParamTypeBool, bool_param.type);

  SbFeatureParamExt<int> int_param(kStarboardFeatureTestEnabled, "ParamInt");
  EXPECT_EQ(SbFeatureParamTypeInt, int_param.type);

  SbFeatureParamExt<double> double_param(kStarboardFeatureTestEnabled,
                                         "ParamDouble");
  EXPECT_EQ(SbFeatureParamTypeDouble, double_param.type);

  SbFeatureParamExt<std::string> string_param(kStarboardFeatureTestEnabled,
                                              "ParamString");
  EXPECT_EQ(SbFeatureParamTypeString, string_param.type);

  SbFeatureParamExt<int64_t> time_param(kStarboardFeatureTestEnabled,
                                        "ParamTime");
  EXPECT_EQ(SbFeatureParamTypeTime, time_param.type);

  SbFeatureParamExt<size_t> size_t_param(kStarboardFeatureTestEnabled,
                                         "ParamSizeT");
  EXPECT_EQ(SbFeatureParamTypeSizeT, size_t_param.type);
}

}  // namespace starboard

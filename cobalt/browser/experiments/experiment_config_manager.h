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

#ifndef COBALT_BROWSER_EXPERIMENTS_EXPERIMENT_CONFIG_MANAGER_H_
#define COBALT_BROWSER_EXPERIMENTS_EXPERIMENT_CONFIG_MANAGER_H_

#include <optional>

#include "base/gtest_prod_util.h"
#include "base/memory/raw_ptr.h"
#include "components/prefs/pref_service.h"

namespace cobalt {

enum class ExperimentConfigType {
  kRegularConfig,
  kSafeConfig,
  kEmptyConfig,
};

// These values are persisted to logs. Entries should not be renumbered and
// numeric values should never be reused.
// LINT.IfChange(FinchConfigOutcome)
enum class FinchConfigOutcome {
  kRegularConfig = 0,
  kSafeConfig = 1,
  kEmptyConfigCrashStreak = 2,
  kEmptyConfigExpired = 3,
  kEmptyConfigRollback = 4,
  kFieldTrialTestingConfig = 5,
  kMaxValue = kFieldTrialTestingConfig
};
// LINT.ThenChange(//tools/metrics/histograms/metadata/cobalt/enums.xml:FinchConfigOutcome)

// This class manages the content of the experiment config stored on disk.
class ExperimentConfigManager {
 public:
  // Enum for the result of comparing two version strings.
  enum class VersionComparisonResult {
    kGreaterThan,
    kLessThanOrEqual,
    kInvalidFormat,
  };

  explicit ExperimentConfigManager(PrefService* experiment_config,
                                   PrefService* metrics_local_state);
  // Returns the experiment config type based on the number of crashes and
  // whether the config has expired.
  ExperimentConfigType GetExperimentConfigType();

  // Whether Cobalt runs in Finch's crash safe mode, i.e., whether
  // GetExperimentConfigType() chose the empty config because of the crash
  // streak, not because the config expired or Cobalt rolled back. False until
  // GetExperimentConfigType() is called.
  bool IsCrashSafeMode() const { return is_crash_safe_mode_; }

  // If regular config is used in the current run, save the active config as
  // safe config.
  // This should only be called before any modification to
  // variations::prefs::kVariationsCrashStreak.
  void StoreSafeConfig();

  // Records that the compiled-in FieldTrialTestingConfig was applied at
  // startup instead of loading the persisted experiment config. Caches
  // kEmptyConfig so subsequent calls to GetExperimentConfigType() or
  // StoreSafeConfig() do not re-evaluate or promote the unused persisted
  // config.
  void RecordFieldTrialTestingConfigApplied();

  void ResetForTesting() {
    cached_config_type_.reset();
    called_store_safe_config_ = false;
    is_crash_safe_mode_ = false;
  }

  // Public getter for testing.
  bool has_called_store_safe_config_for_testing() {
    return called_store_safe_config_;
  }

 private:
  // Custom version comparison for Cobalt.
  // Compares major and minor version numbers, ignoring the purpose string.
  // Format is assumed to be <major>.<purpose>.<minor>.
  static VersionComparisonResult CompareVersions(const std::string& version1,
                                                 const std::string& version2);
  bool called_store_safe_config_ = false;

  // PrefService for experiment config.
  const raw_ptr<PrefService> experiment_config_;
  // PrefService for metrics local state.
  const raw_ptr<PrefService> metrics_local_state_;

  std::optional<ExperimentConfigType> cached_config_type_;
  bool is_crash_safe_mode_ = false;

  FRIEND_TEST_ALL_PREFIXES(ExperimentConfigManagerTest,
                           StoreSafeConfigWithRegularConfig);
  FRIEND_TEST_ALL_PREFIXES(ExperimentConfigManagerTest,
                           StoreSafeConfigWithSafeConfig);
  FRIEND_TEST_ALL_PREFIXES(ExperimentConfigManagerTest,
                           StoreSafeConfigWithEmptyConfig);
  FRIEND_TEST_ALL_PREFIXES(ExperimentConfigManagerTest, CompareVersions);
};

}  // namespace cobalt

#endif  // COBALT_BROWSER_EXPERIMENTS_EXPERIMENT_CONFIG_MANAGER_H_

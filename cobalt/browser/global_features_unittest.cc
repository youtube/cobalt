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

#include "cobalt/browser/global_features.h"

#include <atomic>
#include <cstdint>
#include <string>
#include <type_traits>
#include <variant>

#include "base/files/file_util.h"
#include "base/files/scoped_temp_dir.h"
#include "base/memory/raw_ptr.h"
#include "base/path_service.h"
#include "base/strings/string_number_conversions.h"
#include "base/test/scoped_path_override.h"
#include "base/test/task_environment.h"
#include "base/threading/simple_thread.h"
#include "base/values.h"
#include "cobalt/browser/constants/cobalt_experiment_names.h"
#include "components/prefs/pref_service.h"
#include "components/prefs/testing_pref_service.h"
#include "components/variations/pref_names.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace cobalt {

class GlobalFeaturesTest : public testing::Test {
 public:
  GlobalFeaturesTest() = default;

 protected:
  // SetUpTestSuite is called once before all tests in this fixture run.
  static void SetUpTestSuite() {
    task_environment_ = std::make_unique<base::test::TaskEnvironment>(
        base::test::TaskEnvironment::MainThreadType::DEFAULT,
        base::test::TaskEnvironment::ThreadPoolExecutionMode::QUEUED);
    temp_dir_ = std::make_unique<base::ScopedTempDir>();
    ASSERT_TRUE(temp_dir_->CreateUniqueTempDir());
    cache_override_ = std::make_unique<base::ScopedPathOverride>(
        base::DIR_CACHE, temp_dir_->GetPath(), true, true);
    // Get the instance once, after the environment is set up.
    instance_ = GlobalFeatures::GetInstance();
  }

  // TearDownTestSuite is called once after all tests in this fixture run.
  static void TearDownTestSuite() {
    // Flush any pending tasks before destroying the environment.
    task_environment_->RunUntilIdle();
    instance_ = nullptr;
    cache_override_.reset();
    temp_dir_.reset();
    task_environment_.reset();
  }

  // SetUp is called before each test.
  void SetUp() override {
    // Clear preferences to ensure test isolation, as the PrefService
    // instance is shared across tests.
    ASSERT_NE(instance_, nullptr);
    auto experiment_config = instance_->experiment_config();
    experiment_config->ClearPref(kExperimentConfig);
    experiment_config->ClearPref(kExperimentConfigActiveConfigData);
    experiment_config->ClearPref(kExperimentConfigFeatures);
    experiment_config->ClearPref(kExperimentConfigFeatureParams);
    experiment_config->ClearPref(kSafeConfig);
    experiment_config->ClearPref(kSafeConfigActiveConfigData);
    experiment_config->ClearPref(kSafeConfigFeatures);
    experiment_config->ClearPref(kSafeConfigFeatureParams);
    instance_->InitializeActiveConfigData(ExperimentConfigType::kEmptyConfig);
    // auto metrics_local_state = instance_->metrics_local_state();
  }

  static std::unique_ptr<base::test::TaskEnvironment> task_environment_;
  static std::unique_ptr<base::ScopedTempDir> temp_dir_;
  static std::unique_ptr<base::ScopedPathOverride> cache_override_;
  static GlobalFeatures* instance_;
};

// Initialize static members.
std::unique_ptr<base::test::TaskEnvironment>
    GlobalFeaturesTest::task_environment_;
std::unique_ptr<base::ScopedTempDir> GlobalFeaturesTest::temp_dir_;
std::unique_ptr<base::ScopedPathOverride> GlobalFeaturesTest::cache_override_;
GlobalFeatures* GlobalFeaturesTest::instance_ = nullptr;

TEST_F(GlobalFeaturesTest, DISABLED_CreatesPrefServiceOnInitialization) {
  ASSERT_NE(instance_, nullptr);
  EXPECT_NE(nullptr, instance_->experiment_config());
  EXPECT_NE(nullptr, instance_->metrics_local_state());
  EXPECT_NE(nullptr, instance_->metrics_services_manager());
  EXPECT_NE(nullptr, instance_->metrics_services_manager_client());
  EXPECT_NE(nullptr, instance_->metrics_service());
}

TEST_F(GlobalFeaturesTest, GetInstanceReturnsSameInstance) {
  EXPECT_EQ(instance_, GlobalFeatures::GetInstance());
}

TEST_F(GlobalFeaturesTest, GetMetricsServicesManagerReturnsSameInstance) {
  ASSERT_NE(instance_, nullptr);
  metrics_services_manager::MetricsServicesManager* manager1 =
      instance_->metrics_services_manager();
  metrics_services_manager::MetricsServicesManager* manager2 =
      instance_->metrics_services_manager();
  EXPECT_EQ(manager1, manager2);
  EXPECT_NE(nullptr, manager1);
}

TEST_F(GlobalFeaturesTest, RegisterPrefsRegistersExpectedPrefs) {
  TestingPrefServiceSimple pref_service;
  GlobalFeatures::RegisterPrefs(pref_service.registry());

  EXPECT_TRUE(pref_service.FindPreference(kExperimentConfig));
  EXPECT_TRUE(pref_service.FindPreference(kExperimentConfigActiveConfigData));
  EXPECT_TRUE(pref_service.FindPreference(kExperimentConfigFeatures));
  EXPECT_TRUE(pref_service.FindPreference(kExperimentConfigFeatureParams));
  EXPECT_TRUE(pref_service.FindPreference(kSafeConfig));
  EXPECT_TRUE(pref_service.FindPreference(kSafeConfigActiveConfigData));
  EXPECT_TRUE(pref_service.FindPreference(kSafeConfigFeatures));
  EXPECT_TRUE(pref_service.FindPreference(kSafeConfigFeatureParams));
}

TEST_F(GlobalFeaturesTest,
       InitializedActiveConfigDataUnchangedAfterChangeToStoredData) {
  ASSERT_NE(instance_, nullptr);
  auto* experiment_config = instance_->experiment_config();
  experiment_config->SetString(kExperimentConfigActiveConfigData,
                               "initial_data");

  instance_->InitializeActiveConfigData(ExperimentConfigType::kRegularConfig);
  EXPECT_EQ(instance_->active_config_data(), "initial_data");

  experiment_config->SetString(kExperimentConfigActiveConfigData,
                               "modified_data");

  // Active config data in memory should remain the same.
  EXPECT_EQ(instance_->active_config_data(), "initial_data");
}

TEST_F(GlobalFeaturesTest, InitializedActiveConfigDataClearedOnEmptyConfig) {
  ASSERT_NE(instance_, nullptr);
  auto* experiment_config = instance_->experiment_config();
  experiment_config->SetString(kExperimentConfigActiveConfigData,
                               "initial_data");

  instance_->InitializeActiveConfigData(ExperimentConfigType::kRegularConfig);
  EXPECT_EQ(instance_->active_config_data(), "initial_data");

  instance_->InitializeActiveConfigData(ExperimentConfigType::kEmptyConfig);
  EXPECT_TRUE(instance_->active_config_data().empty());
}

TEST_F(GlobalFeaturesTest, InitializedActiveConfigDataSnapshotsSafeConfig) {
  ASSERT_NE(instance_, nullptr);
  auto* experiment_config = instance_->experiment_config();
  experiment_config->SetString(kSafeConfigActiveConfigData, "safe_data");

  instance_->InitializeActiveConfigData(ExperimentConfigType::kSafeConfig);
  EXPECT_EQ(instance_->active_config_data(), "safe_data");
}

TEST_F(GlobalFeaturesTest, SetAndGetSettingInt) {
  ASSERT_NE(instance_, nullptr);
  instance_->SetSettings("test_int", int64_t(42));
  auto opt_val = instance_->GetSetting("test_int");
  ASSERT_TRUE(opt_val.has_value());
  const int64_t* val = std::get_if<int64_t>(&opt_val.value());
  ASSERT_NE(val, nullptr);
  EXPECT_EQ(*val, 42);
}

TEST_F(GlobalFeaturesTest, SetAndGetSettingString) {
  ASSERT_NE(instance_, nullptr);
  instance_->SetSettings("test_str", std::string("hello"));
  auto opt_val = instance_->GetSetting("test_str");
  ASSERT_TRUE(opt_val.has_value());
  const std::string* val = std::get_if<std::string>(&opt_val.value());
  ASSERT_NE(val, nullptr);
  EXPECT_EQ(*val, "hello");
}

TEST_F(GlobalFeaturesTest, GetSettingNotFound) {
  ASSERT_NE(instance_, nullptr);
  auto opt_val = instance_->GetSetting("non_existent_key");
  EXPECT_FALSE(opt_val.has_value());
}

TEST_F(GlobalFeaturesTest, GetSettingsReturnsSnapshotCopy) {
  ASSERT_NE(instance_, nullptr);
  static_assert(!std::is_reference_v<decltype(instance_->GetSettings())>);

  instance_->SetSettings("snapshot_int", int64_t{10});
  instance_->SetSettings("snapshot_str", std::string("before"));

  const auto snapshot = instance_->GetSettings();
  auto int_it = snapshot.find("snapshot_int");
  ASSERT_NE(int_it, snapshot.end());
  EXPECT_EQ(std::get<int64_t>(int_it->second), 10);
  auto str_it = snapshot.find("snapshot_str");
  ASSERT_NE(str_it, snapshot.end());
  EXPECT_EQ(std::get<std::string>(str_it->second), "before");

  // Mutating settings after GetSettings() must not affect the snapshot.
  instance_->SetSettings("snapshot_int", int64_t{20});
  instance_->ClearSetting("snapshot_str");
  instance_->SetSettings("snapshot_added", std::string("after"));

  EXPECT_EQ(std::get<int64_t>(snapshot.at("snapshot_int")), 10);
  EXPECT_EQ(std::get<std::string>(snapshot.at("snapshot_str")), "before");
  EXPECT_FALSE(snapshot.contains("snapshot_added"));

  instance_->ClearSetting("snapshot_int");
  instance_->ClearSetting("snapshot_added");
}

TEST_F(GlobalFeaturesTest, GetSettingsSafeUnderConcurrentMutations) {
  ASSERT_NE(instance_, nullptr);

  class SettingsWriterThread : public base::SimpleThread {
   public:
    SettingsWriterThread(GlobalFeatures* instance,
                         std::atomic<bool>* writer_done,
                         int key_count)
        : base::SimpleThread("GlobalFeaturesSettingsWriter"),
          instance_(instance),
          writer_done_(writer_done),
          key_count_(key_count) {}

    void Run() override {
      for (int i = 0; i < key_count_; ++i) {
        instance_->SetSettings("concurrent_key_" + base::NumberToString(i),
                               int64_t{i});
      }
      for (int i = 0; i < key_count_; ++i) {
        instance_->ClearSetting("concurrent_key_" + base::NumberToString(i));
      }
      writer_done_->store(true, std::memory_order_release);
    }

   private:
    raw_ptr<GlobalFeatures> instance_;
    raw_ptr<std::atomic<bool>> writer_done_;
    int key_count_;
  };

  constexpr int kKeyCount = 64;
  std::atomic<bool> writer_done{false};
  SettingsWriterThread writer(instance_, &writer_done, kKeyCount);
  writer.Start();

  do {
    const auto settings = instance_->GetSettings();
    for (const auto& [key, value] : settings) {
      EXPECT_FALSE(key.empty());
      EXPECT_TRUE(std::holds_alternative<int64_t>(value) ||
                  std::holds_alternative<std::string>(value));
    }
  } while (!writer_done.load(std::memory_order_acquire));

  writer.Join();
}

}  // namespace cobalt

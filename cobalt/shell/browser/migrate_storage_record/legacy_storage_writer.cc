// Copyright 2026 The Cobalt Authors. All Rights Reserved.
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

#include "cobalt/shell/browser/migrate_storage_record/legacy_storage_writer.h"

#include <algorithm>
#include <set>
#include <string_view>
#include <utility>

#include "base/barrier_closure.h"
#include "base/base_paths.h"
#include "base/cancelable_callback.h"
#include "base/command_line.h"
#include "base/feature_list.h"
#include "base/files/file_util.h"
#include "base/files/important_file_writer.h"
#include "base/functional/bind.h"
#include "base/functional/callback_helpers.h"
#include "base/json/json_reader.h"
#include "base/logging.h"
#include "base/memory/ref_counted.h"
#include "base/metrics/histogram_functions.h"
#include "base/path_service.h"
#include "base/rand_util.h"
#include "base/strings/strcat.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_split.h"
#include "base/strings/string_util.h"
#include "base/task/bind_post_task.h"
#include "base/task/sequenced_task_runner.h"
#include "base/timer/elapsed_timer.h"
#include "cobalt/browser/features.h"
#include "cobalt/browser/switches.h"
#include "cobalt/shell/browser/migrate_storage_record/migration_manager.h"
#include "cobalt/shell/browser/migrate_storage_record/storage.pb.h"
#include "cobalt/shell/common/shell_paths.h"
#include "components/services/storage/public/mojom/local_storage_control.mojom.h"
#include "content/public/browser/browsing_data_filter_builder.h"
#include "content/public/browser/storage_partition.h"
#include "crypto/sha2.h"
#include "mojo/public/cpp/bindings/callback_helpers.h"
#include "net/base/registry_controlled_domains/registry_controlled_domain.h"
#include "services/network/public/mojom/clear_data_filter.mojom.h"
#include "services/network/public/mojom/cookie_manager.mojom.h"
#include "services/network/public/mojom/network_context.mojom.h"
#include "starboard/common/app_key.h"
#include "starboard/configuration_constants.h"
#include "starboard/system.h"
#include "third_party/blink/public/common/storage_key/storage_key.h"
#include "url/gurl.h"

namespace cobalt {
namespace migrate_storage_record {
namespace {

constexpr char kManifestHeader[] = "v1\n";
constexpr size_t kMaxDigestFileBytes = 128;
constexpr size_t kMaxNonceFileBytes = 64;

constexpr char kReconcileDurationHistogram[] =
    "Cobalt.Rollback.Reconcile.Duration";
constexpr char kReconcileOutcomeHistogram[] =
    "Cobalt.Rollback.Reconcile.Outcome";
constexpr char kWriteSuccessHistogram[] =
    "Cobalt.Rollback.LegacyStorageWriter.WriteSuccess";
constexpr char kMatchedKeyCountHistogram[] =
    "Cobalt.Rollback.LegacyStorageWriter.MatchedKeyCount";
constexpr char kPayloadOverCapHistogram[] =
    "Cobalt.Rollback.LegacyStorageWriter.PayloadOverCap";
constexpr char kRebindExhaustedHistogram[] =
    "Cobalt.Rollback.LegacyStorageWriter.RebindExhausted";

bool ContainsTokenInCsv(std::string_view csv, std::string_view needle) {
  if (csv.empty() || needle.empty()) {
    return false;
  }
  for (std::string_view token : base::SplitStringPiece(
           csv, ",", base::TRIM_WHITESPACE, base::SPLIT_WANT_NONEMPTY)) {
    if (token == needle) {
      return true;
    }
  }
  return false;
}

std::optional<std::pair<std::string_view, std::string_view>> SplitNamespacedKey(
    std::string_view key) {
  const size_t sep = key.find("::");
  if (sep == std::string_view::npos) {
    return std::nullopt;
  }
  return std::make_pair(key.substr(0, sep), key.substr(sep + 2));
}

bool IsValidAppKey(std::string_view key) {
  if (key.empty() || kSbFileMaxName <= 24) {
    return false;
  }
  const size_t max_len = static_cast<size_t>(kSbFileMaxName - 24);
  if (key.size() > max_len) {
    return false;
  }
  size_t padding = 0;
  while (padding < key.size() && key[key.size() - 1 - padding] == '=') {
    ++padding;
  }
  if (padding > 2 || padding == key.size()) {
    return false;
  }
  const size_t body_len = key.size() - padding;
  for (size_t i = 0; i < body_len; ++i) {
    const unsigned char c = static_cast<unsigned char>(key[i]);
    const bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                    (c >= '0' && c <= '9') || c == '-' || c == '_';
    if (!ok) {
      return false;
    }
  }
  return true;
}

bool IsValidCleanupNonce(std::string_view nonce) {
  if (nonce.size() != kC27CleanupNonceLength) {
    return false;
  }
  for (unsigned char c : nonce) {
    if (!((c >= '0' && c <= '9') || (c >= 'A' && c <= 'F'))) {
      return false;
    }
  }
  return true;
}

bool IsValidManifestPath(std::string_view path) {
  const size_t max_bytes =
      std::min<size_t>(static_cast<size_t>(kSbFileMaxPath - 1), 1024u);
  if (path.empty() || path.size() > max_bytes || path.front() != '/' ||
      path.back() == '/') {
    return false;
  }
  for (char c : path) {
    if (c == '\0' || c == '\r' || c == '\n' || c == '\t') {
      return false;
    }
  }
  if (path.find("//") != std::string_view::npos) {
    return false;
  }
  for (std::string_view segment : base::SplitStringPiece(
           path.substr(1), "/", base::KEEP_WHITESPACE, base::SPLIT_WANT_ALL)) {
    if (segment.empty() || segment == "." || segment == "..") {
      return false;
    }
  }
  return true;
}

struct CleanupManifestEntry {
  std::string app_key;
  std::string nonce;
  std::string profile_dir;
  std::string cache_dir;

  bool operator==(const CleanupManifestEntry& other) const = default;
};

struct ParsedManifest {
  std::vector<CleanupManifestEntry> entries;
  bool had_invalid_or_duplicate = false;
};

ParsedManifest ParseCleanupManifest(std::string_view payload) {
  ParsedManifest parsed;
  if (payload.size() < std::char_traits<char>::length(kManifestHeader) ||
      payload.compare(0, std::char_traits<char>::length(kManifestHeader),
                      kManifestHeader) != 0 ||
      payload.back() != '\n' || payload.find('\0') != std::string_view::npos ||
      payload.find('\r') != std::string_view::npos) {
    parsed.had_invalid_or_duplicate = true;
    return parsed;
  }
  std::set<std::string> seen_keys;
  size_t pos = std::char_traits<char>::length(kManifestHeader);
  while (pos < payload.size()) {
    const size_t nl = payload.find('\n', pos);
    std::string_view line = payload.substr(pos, nl - pos);
    pos = nl + 1;
    std::vector<std::string> fields = base::SplitString(
        line, "\t", base::KEEP_WHITESPACE, base::SPLIT_WANT_ALL);
    if (fields.size() != 4 || !IsValidAppKey(fields[0]) ||
        !IsValidCleanupNonce(fields[1]) || !IsValidManifestPath(fields[2]) ||
        (!fields[3].empty() && !IsValidManifestPath(fields[3]))) {
      parsed.had_invalid_or_duplicate = true;
      continue;
    }
    if (!seen_keys.insert(fields[0]).second) {
      parsed.had_invalid_or_duplicate = true;
      continue;
    }
    parsed.entries.push_back(CleanupManifestEntry{
        std::move(fields[0]),
        std::move(fields[1]),
        std::move(fields[2]),
        std::move(fields[3]),
    });
  }
  return parsed;
}

std::string SerializeCleanupManifest(
    const std::vector<CleanupManifestEntry>& entries) {
  std::string out(kManifestHeader);
  for (const CleanupManifestEntry& entry : entries) {
    base::StrAppend(&out, {entry.app_key, "\t", entry.nonce, "\t",
                           entry.profile_dir, "\t", entry.cache_dir, "\n"});
  }
  return out;
}

void WriteDigestBestEffort(const base::FilePath& digest_path,
                           std::string_view contents) {
  if (digest_path.empty()) {
    return;
  }
  if (!base::CreateDirectory(digest_path.DirName()) ||
      !base::ImportantFileWriter::WriteFileAtomically(digest_path, contents)) {
    LOG(ERROR) << "LegacyStorageWriter: failed to write record digest.";
  }
}

void RecordReconcileMetrics(base::TimeDelta elapsed, ReconcileOutcome outcome) {
  base::UmaHistogramTimes(kReconcileDurationHistogram, elapsed);
  base::UmaHistogramEnumeration(kReconcileOutcomeHistogram, outcome);
}

enum class ReconcileDecision {
  kCompleteNow,
  kApplyEntries,
};

struct ReconcilePlan {
  ReconcileDecision decision = ReconcileDecision::kCompleteNow;
  ReconcileOutcome outcome = ReconcileOutcome::kNoRecordNoDigest;
  ReconcileResult result;
  std::map<std::string, std::string> c25_mirrored;
};

// Runs on GetSharedStorageTaskRunner(). Evaluates the 5-row (digest, .storage)
// transition table plus read-error and parse-error guards.
ReconcilePlan LoadReconcilePlanBlocking(const url::Origin& origin,
                                        const std::string& record_name,
                                        const base::FilePath& digest_path) {
  ReconcilePlan plan;
  const bool has_digest_file =
      !digest_path.empty() && base::PathExists(digest_path);
  std::optional<std::string> stored_digest;
  if (has_digest_file) {
    std::string raw_digest;
    if (base::ReadFileToStringWithMaxSize(digest_path, &raw_digest,
                                          kMaxDigestFileBytes)) {
      stored_digest =
          std::string(base::TrimWhitespaceASCII(raw_digest, base::TRIM_ALL));
    }
  }

  auto read_result = ReadStorageRecord(record_name, kMaxLegacyRecordReadBytes);
  if (!read_result.has_value()) {
    switch (read_result.error()) {
      case StorageRecordReadError::kTooLarge:
        LOG(WARNING) << "LegacyStorageWriter: C25 record exceeds read cap ("
                     << kMaxLegacyRecordReadBytes
                     << " bytes); keeping C27 credentials.";
        plan.outcome = ReconcileOutcome::kReadTooLarge;
        plan.result = ReconcileResult(/*ok=*/false, std::nullopt);
        return plan;
      case StorageRecordReadError::kIoError:
        LOG(WARNING) << "LegacyStorageWriter: failed to read C25 record; "
                        "keeping C27 credentials.";
        plan.outcome = ReconcileOutcome::kReadIoError;
        plan.result = ReconcileResult(/*ok=*/false, std::nullopt);
        return plan;
      case StorageRecordReadError::kAbsentOrEmpty:
        if (has_digest_file) {
          // Row 3: digest marker proves Cobalt 27 previously managed this
          // record, so an absent/empty record fails closed to signed-out.
          LOG(INFO) << "LegacyStorageWriter: digest marker present with empty "
                       "or missing C25 record; reconciling credential keys "
                       "(present in record=0).";
          plan.decision = ReconcileDecision::kApplyEntries;
          return plan;
        }
        // Row 5: pure in-place upgrade from a build without rollback mirroring.
        LOG(INFO) << "LegacyStorageWriter: no C25 record and no digest marker; "
                     "nothing to reconcile.";
        plan.outcome = ReconcileOutcome::kNoRecordNoDigest;
        plan.result = ReconcileResult(/*ok=*/true, std::nullopt);
        return plan;
    }
  }

  const std::string digest = ComputeLegacyRecordDigest(*read_result);
  if (stored_digest.has_value() && *stored_digest == digest) {
    // Row 1a: steady relaunch with no intermediate Cobalt 25 modification.
    LOG(INFO) << "LegacyStorageWriter: C25 record unchanged since C27 wrote "
                 "it; nothing to reconcile.";
    plan.outcome = ReconcileOutcome::kUnchanged;
    plan.result = ReconcileResult(/*ok=*/true, digest);
    return plan;
  }

  // Rows 1b, 2, and 4: parse before modifying Cobalt 27 storage.
  auto parsed = ParseLegacyStorageRecord(*read_result);
  if (!parsed.has_value()) {
    LOG(WARNING) << "LegacyStorageWriter: C25 record changed but does not "
                    "parse; keeping C27 credentials.";
    plan.outcome = ReconcileOutcome::kParseError;
    plan.result = ReconcileResult(/*ok=*/false, std::nullopt);
    return plan;
  }

  plan.c25_mirrored = ExtractLegacyCredentialEntries(origin, **parsed);
  LOG(INFO) << "LegacyStorageWriter: C25 record changed since C27 last wrote "
               "it; reconciling credential keys (present in record="
            << plan.c25_mirrored.size() << ").";
  plan.decision = ReconcileDecision::kApplyEntries;
  return plan;
}

class ReconcileState : public base::RefCounted<ReconcileState> {
 public:
  ReconcileState(StoragePartitionGetter get_partition,
                 url::Origin origin,
                 std::map<std::string, std::string> c25_mirrored,
                 base::ElapsedTimer elapsed_timer,
                 ReconcileCallback done)
      : get_partition_(std::move(get_partition)),
        origin_(std::move(origin)),
        c25_mirrored_(std::move(c25_mirrored)),
        elapsed_timer_(std::move(elapsed_timer)),
        done_(std::move(done)) {}

  void Start() {
    ipc_timer_.emplace();
    ArmTimeout(kReconcileTimeout);
    if (!BindArea()) {
      Finish(ReconcileOutcome::kOpFailed);
      return;
    }
    area_->GetAll(mojo::NullRemote(),
                  base::BindOnce(&ReconcileState::OnGetAll, this));
  }

 private:
  friend class base::RefCounted<ReconcileState>;
  ~ReconcileState() = default;

  bool BindArea() {
    area_.reset();
    content::StoragePartition* partition =
        get_partition_ ? get_partition_.Run() : nullptr;
    if (!partition) {
      return false;
    }
    partition->GetLocalStorageControl()->BindStorageArea(
        blink::StorageKey::CreateFirstParty(origin_),
        area_.BindNewPipeAndPassReceiver());
    area_.set_disconnect_handler(
        base::BindOnce(&ReconcileState::OnDisconnect, this));
    return true;
  }

  void ArmTimeout(base::TimeDelta total_timeout) {
    timeout_callback_.Reset(base::BindOnce(&ReconcileState::Finish, this,
                                           ReconcileOutcome::kTimedOut));
    const base::TimeDelta elapsed =
        ipc_timer_ ? ipc_timer_->Elapsed() : base::TimeDelta();
    const base::TimeDelta remaining =
        std::max(base::TimeDelta(), total_timeout - elapsed);
    base::SequencedTaskRunner::GetCurrentDefault()->PostDelayedTask(
        FROM_HERE, timeout_callback_.callback(), remaining);
  }

  void OnDisconnect() {
    all_ops_ok_ = false;
    Finish(ReconcileOutcome::kOpFailed);
  }

  void OnGetAll(std::vector<blink::mojom::KeyValuePtr> data) {
    if (!done_) {
      return;
    }
    std::map<std::string, std::string> c27_all;
    std::map<std::string, std::string> c27_mirrored;
    std::set<std::string> keys_to_delete;
    bool has_undecodable_entry = false;

    for (const auto& kv : data) {
      std::optional<std::string> key = DecodeLocalStorageString(kv->key);
      if (!key) {
        has_undecodable_entry = true;
        continue;
      }
      std::optional<std::string> value = DecodeLocalStorageString(kv->value);
      std::string effective_value =
          value ? std::move(*value)
                : std::string(kv->value.begin(), kv->value.end());
      const KeyCategory category = ClassifyLocalStorageKey(*key);
      if (category == KeyCategory::kIdentity ||
          category == KeyCategory::kSecurityOrSafety) {
        c27_mirrored[*key] = effective_value;
        if (c25_mirrored_.find(*key) == c25_mirrored_.end()) {
          keys_to_delete.insert(*key);
        }
      } else if (category == KeyCategory::kDropOnReconcile) {
        keys_to_delete.insert(*key);
      }
      c27_all[std::move(*key)] = std::move(effective_value);
    }

    for (const auto& [key, _] : c25_mirrored_) {
      if (auto parts = SplitNamespacedKey(key)) {
        keys_to_delete.insert(
            base::StrCat({parts->first, "::", kCachedAccessTokensSuffix}));
      }
    }

    const bool should_clear =
        (c25_mirrored_.empty() && has_undecodable_entry) ||
        ShouldClearOriginData(c27_all, c27_mirrored, c25_mirrored_);
    if (!should_clear) {
      RunPhase2(std::move(keys_to_delete));
      return;
    }

    cleared_origin_ = true;
    area_.reset();
    ArmTimeout(kReconcileWithClearTimeout);

    filter_builder_ = content::BrowsingDataFilterBuilder::Create(
        content::BrowsingDataFilterBuilder::Mode::kDelete);
    filter_builder_->AddOrigin(origin_);
    const std::string domain =
        net::registry_controlled_domains::GetDomainAndRegistry(
            origin_.host(),
            net::registry_controlled_domains::INCLUDE_PRIVATE_REGISTRIES);
    auto cookie_filter = network::mojom::CookieDeletionFilter::New();
    cookie_filter->including_domains = {domain.empty() ? origin_.host()
                                                       : domain};

    constexpr uint32_t kRemoveMask =
        content::StoragePartition::REMOVE_DATA_MASK_COOKIES |
        content::StoragePartition::REMOVE_DATA_MASK_LOCAL_STORAGE |
        content::StoragePartition::REMOVE_DATA_MASK_INDEXEDDB |
        content::StoragePartition::REMOVE_DATA_MASK_SERVICE_WORKERS |
        content::StoragePartition::REMOVE_DATA_MASK_CACHE_STORAGE |
        content::StoragePartition::REMOVE_DATA_MASK_FILE_SYSTEMS;

    content::StoragePartition* partition =
        get_partition_ ? get_partition_.Run() : nullptr;
    if (!partition) {
      Finish(ReconcileOutcome::kOpFailed);
      return;
    }
    base::RepeatingClosure barrier =
        base::BarrierClosure(2, base::BindOnce(&ReconcileState::RunPhase2, this,
                                               std::move(keys_to_delete)));
    partition->ClearData(
        kRemoveMask, content::StoragePartition::QUOTA_MANAGED_STORAGE_MASK_ALL,
        filter_builder_.get(),
        content::StoragePartition::StorageKeyPolicyMatcherFunction(),
        std::move(cookie_filter), /*perform_storage_cleanup=*/false,
        base::Time(), base::Time::Max(), barrier);

    auto http_filter = network::mojom::ClearDataFilter::New();
    http_filter->type = network::mojom::ClearDataFilter::Type::DELETE_MATCHES;
    http_filter->origins.push_back(origin_);
    partition = get_partition_ ? get_partition_.Run() : nullptr;
    if (auto* network_context =
            partition ? partition->GetNetworkContext() : nullptr) {
      network_context->ClearHttpCache(base::Time(), base::Time::Max(),
                                      std::move(http_filter), barrier);
    } else {
      barrier.Run();
    }
  }

  void RunPhase2(std::set<std::string> keys_to_delete) {
    if (!done_) {
      return;
    }
    filter_builder_.reset();
    if (!area_.is_bound() && !BindArea()) {
      Finish(ReconcileOutcome::kOpFailed);
      return;
    }
    base::RepeatingClosure barrier = base::BarrierClosure(
        c25_mirrored_.size() + keys_to_delete.size(),
        base::BindOnce(&ReconcileState::OnPhase2Complete, this));
    for (const auto& [key, value] : c25_mirrored_) {
      area_->Put(EncodeLocalStorageString(key), EncodeLocalStorageString(value),
                 std::nullopt, kReconcileSource,
                 base::BindOnce(&ReconcileState::OnOp, this, barrier, key));
    }
    for (const std::string& key : keys_to_delete) {
      area_->Delete(EncodeLocalStorageString(key), std::nullopt,
                    kReconcileSource,
                    base::BindOnce(&ReconcileState::OnOp, this, barrier, key));
    }
  }

  void OnOp(base::RepeatingClosure barrier,
            const std::string& key,
            bool success) {
    if (!success) {
      LOG(ERROR) << "LegacyStorageWriter: reconcile failed for " << key;
      all_ops_ok_ = false;
    }
    barrier.Run();
  }

  void OnPhase2Complete() {
    if (!done_) {
      return;
    }
    if (!all_ops_ok_) {
      Finish(ReconcileOutcome::kOpFailed);
      return;
    }
    content::StoragePartition* partition =
        get_partition_ ? get_partition_.Run() : nullptr;
    if (!partition) {
      Finish(ReconcileOutcome::kOpFailed);
      return;
    }
    partition->GetLocalStorageControl()->FlushWithStatus(
        mojo::WrapCallbackWithDefaultInvokeIfNotRun(
            base::BindPostTaskToCurrentDefault(
                base::BindOnce(&ReconcileState::OnFlushComplete, this)),
            false));
  }

  void OnFlushComplete(bool success) {
    if (!done_) {
      return;
    }
    if (!success) {
      LOG(ERROR) << "LegacyStorageWriter: failed to flush reconciled "
                    "localStorage changes.";
      all_ops_ok_ = false;
    }
    const ReconcileOutcome outcome =
        all_ops_ok_ ? (cleared_origin_ ? ReconcileOutcome::kReconciledWithClear
                                       : ReconcileOutcome::kReconciled)
                    : ReconcileOutcome::kOpFailed;
    Finish(outcome);
  }

  // When reconciliation times out or fails, returning ok=false suppresses
  // LegacyStorageWriter so the legacy record and digest remain intact for retry
  // on the next launch, while the caller still unblocks initial navigation (so
  // this single session may read stale C27 localStorage rather than stalling
  // startup indefinitely).
  void Finish(ReconcileOutcome outcome) {
    if (!done_) {
      return;
    }
    timeout_callback_.Cancel();
    area_.reset();
    filter_builder_.reset();
    RecordReconcileMetrics(elapsed_timer_.Elapsed(), outcome);
    const bool ok = outcome == ReconcileOutcome::kReconciled ||
                    outcome == ReconcileOutcome::kReconciledWithClear;
    LOG(INFO) << "LegacyStorageWriter: credential reconcile "
              << (outcome == ReconcileOutcome::kTimedOut
                      ? "timed out"
                      : (ok ? "complete" : "failed"))
              << ".";
    std::move(done_).Run(ReconcileResult(ok, std::nullopt));
  }

  StoragePartitionGetter get_partition_;
  const url::Origin origin_;
  const std::map<std::string, std::string> c25_mirrored_;
  base::ElapsedTimer elapsed_timer_;
  std::optional<base::ElapsedTimer> ipc_timer_;
  ReconcileCallback done_;
  mojo::Remote<blink::mojom::StorageArea> area_;
  std::unique_ptr<content::BrowsingDataFilterBuilder> filter_builder_;
  base::CancelableOnceClosure timeout_callback_;
  bool all_ops_ok_ = true;
  bool cleared_origin_ = false;
};

void OnReconcilePlanLoaded(StoragePartitionGetter get_partition,
                           url::Origin origin,
                           base::ElapsedTimer elapsed_timer,
                           ReconcileCallback done,
                           ReconcilePlan plan) {
  if (plan.decision == ReconcileDecision::kCompleteNow) {
    RecordReconcileMetrics(elapsed_timer.Elapsed(), plan.outcome);
    std::move(done).Run(std::move(plan.result));
    return;
  }
  if (!get_partition || !get_partition.Run()) {
    RecordReconcileMetrics(elapsed_timer.Elapsed(),
                           ReconcileOutcome::kOpFailed);
    std::move(done).Run(ReconcileResult(/*ok=*/false, std::nullopt));
    return;
  }
  auto state = base::MakeRefCounted<ReconcileState>(
      std::move(get_partition), std::move(origin), std::move(plan.c25_mirrored),
      std::move(elapsed_timer), std::move(done));
  state->Start();
}

void RemoveCleanupManifestEntry(const std::string& raw_url) {
  const std::string app_key = starboard::GetAppKey(raw_url);
  if (!IsValidAppKey(app_key)) {
    return;
  }
  auto existing =
      ReadStorageRecord(kC27CleanupManifestRecordName, kMaxManifestBytes);
  if (!existing.has_value() || !base::StartsWith(*existing, kManifestHeader)) {
    return;
  }
  ParsedManifest parsed = ParseCleanupManifest(*existing);
  const size_t before_count = parsed.entries.size();
  std::erase_if(parsed.entries, [&app_key](const CleanupManifestEntry& entry) {
    return entry.app_key == app_key;
  });
  if (parsed.entries.size() == before_count &&
      !parsed.had_invalid_or_duplicate) {
    return;
  }
  StorageRecordCallbacks callbacks = GetStorageRecordCallbacks();
  if (parsed.entries.empty()) {
    callbacks.remove.Run(kC27CleanupManifestRecordName);
    return;
  }
  const std::string serialized = SerializeCleanupManifest(parsed.entries);
  if (!callbacks.write.Run(kC27CleanupManifestRecordName, serialized)) {
    LOG(WARNING) << "LegacyStorageWriter: failed to prune cleanup manifest.";
  }
}

}  // namespace

ReconcileResult::ReconcileResult() = default;
ReconcileResult::ReconcileResult(
    bool ok,
    std::optional<std::string> verified_on_disk_digest)
    : ok(ok), verified_on_disk_digest(std::move(verified_on_disk_digest)) {}
ReconcileResult::ReconcileResult(const ReconcileResult&) = default;
ReconcileResult& ReconcileResult::operator=(const ReconcileResult&) = default;
ReconcileResult::ReconcileResult(ReconcileResult&&) = default;
ReconcileResult& ReconcileResult::operator=(ReconcileResult&&) = default;
ReconcileResult::~ReconcileResult() = default;

bool IsLegacyRollbackSunset() {
  return base::FeatureList::IsEnabled(
      features::kCobaltSunsetLegacyRollbackRecord);
}

bool IsLegacyRollbackActive() {
  return !IsLegacyRollbackSunset() &&
         base::FeatureList::IsEnabled(features::kCobaltLegacyRollbackRecord);
}

KeyCategory ClassifyLocalStorageKey(std::string_view key) {
  auto parts = SplitNamespacedKey(key);
  if (!parts) {
    return KeyCategory::kIgnored;
  }
  const auto [ns, suffix] = *parts;
  bool namespace_allowed = false;
  for (std::string_view allowed_ns : kLegacyStorageNamespaces) {
    if (ns == allowed_ns) {
      namespace_allowed = true;
      break;
    }
  }
  if (!namespace_allowed &&
      !ContainsTokenInCsv(features::kCobaltRollbackExtraNamespaces.Get(), ns)) {
    return KeyCategory::kIgnored;
  }
  if (suffix == kCachedAccessTokensSuffix) {
    return KeyCategory::kDropOnReconcile;
  }
  for (std::string_view security_suffix : kLegacySecuritySuffixes) {
    if (suffix == security_suffix) {
      return KeyCategory::kSecurityOrSafety;
    }
  }
  for (std::string_view credential_suffix : kLegacyCredentialSuffixes) {
    if (suffix == credential_suffix) {
      return KeyCategory::kIdentity;
    }
  }
  if (ContainsTokenInCsv(features::kCobaltRollbackExtraKeySuffixes.Get(),
                         suffix)) {
    return KeyCategory::kSecurityOrSafety;
  }
  if (key == kUpgClientSettingsKey) {
    return KeyCategory::kIdentity;
  }
  return KeyCategory::kIgnored;
}

bool IsMirroredKey(std::string_view key) {
  const KeyCategory category = ClassifyLocalStorageKey(key);
  return category == KeyCategory::kIdentity ||
         category == KeyCategory::kSecurityOrSafety;
}

std::string ComputeLegacyRecordDigest(std::string_view bytes) {
  return base::HexEncode(crypto::SHA256HashString(bytes));
}

base::FilePath GetLegacyRecordDigestPath() {
  base::FilePath user_data_path;
  if (!base::PathService::Get(content::SHELL_DIR_USER_DATA, &user_data_path)) {
    return base::FilePath();
  }
  return user_data_path.Append(kLegacyRecordDigestFileName);
}

base::FilePath GetCleanupNoncePath() {
  base::FilePath user_data_path;
  if (!base::PathService::Get(content::SHELL_DIR_USER_DATA, &user_data_path)) {
    return base::FilePath();
  }
  return user_data_path.Append(kC27CleanupNonceFileName);
}

std::map<std::string, std::string> ExtractLegacyCredentialEntries(
    const url::Origin& origin,
    const cobalt::storage::Storage& storage) {
  std::map<std::string, std::string> out;
  for (const auto& local_storage : storage.local_storages()) {
    if (!IsHttpsSameOrigin(origin, local_storage.serialized_origin())) {
      continue;
    }
    for (const auto& entry : local_storage.local_storage_entries()) {
      if (IsMirroredKey(entry.key())) {
        out[entry.key()] = entry.value();
      }
    }
  }
  return out;
}

bool ShouldClearOriginData(
    const std::map<std::string, std::string>& c27_all,
    const std::map<std::string, std::string>& c27_mirrored,
    const std::map<std::string, std::string>& c25_mirrored) {
  if (c25_mirrored.empty()) {
    return !c27_all.empty();
  }
  std::set<std::string> namespaces;
  auto collect_namespaces =
      [&namespaces](const std::map<std::string, std::string>& entries) {
        for (const auto& [key, _] : entries) {
          auto parts = SplitNamespacedKey(key);
          if (parts && (parts->second == "available-identities" ||
                        parts->second == "last-identity-used")) {
            namespaces.emplace(parts->first);
          }
        }
      };
  collect_namespaces(c27_mirrored);
  collect_namespaces(c25_mirrored);

  auto find_opt =
      [](const std::map<std::string, std::string>& map,
         const std::string& key) -> std::optional<std::string_view> {
    auto it = map.find(key);
    if (it == map.end()) {
      return std::nullopt;
    }
    return it->second;
  };

  for (const std::string& ns : namespaces) {
    const std::string ids_key = base::StrCat({ns, "::available-identities"});
    auto c27_ids = find_opt(c27_mirrored, ids_key);
    auto c25_ids = find_opt(c25_mirrored, ids_key);
    if (c27_ids.has_value() && c27_ids != c25_ids) {
      std::optional<base::Value::Dict> c27_dict =
          base::JSONReader::ReadDict(*c27_ids);
      const base::Value::Dict* c27_data =
          c27_dict ? c27_dict->FindDict("data") : nullptr;
      if (!c27_data) {
        return true;
      }
      if (!c25_ids.has_value()) {
        if (!c27_data->empty()) {
          return true;
        }
      } else {
        std::optional<base::Value::Dict> c25_dict =
            base::JSONReader::ReadDict(*c25_ids);
        const base::Value::Dict* c25_data =
            c25_dict ? c25_dict->FindDict("data") : nullptr;
        if (!c25_data) {
          return true;
        }
        for (const auto [account_id, _] : *c27_data) {
          if (!c25_data->Find(account_id)) {
            return true;
          }
        }
      }
    }

    const std::string last_key = base::StrCat({ns, "::last-identity-used"});
    auto c27_last = find_opt(c27_mirrored, last_key);
    auto c25_last = find_opt(c25_mirrored, last_key);
    if (c27_last != c25_last) {
      if (!c27_last.has_value() || !c25_last.has_value()) {
        return true;
      }
      std::optional<base::Value::Dict> c27_dict =
          base::JSONReader::ReadDict(*c27_last);
      std::optional<base::Value::Dict> c25_dict =
          base::JSONReader::ReadDict(*c25_last);
      const base::Value::Dict* c27_data =
          c27_dict ? c27_dict->FindDict("data") : nullptr;
      const base::Value::Dict* c25_data =
          c25_dict ? c25_dict->FindDict("data") : nullptr;
      if (!c27_data || !c25_data) {
        return true;
      }
      if (*c27_data != *c25_data) {
        return true;
      }
    }
  }
  return false;
}

bool HasSignedInCredentials(const std::map<std::string, std::string>& entries) {
  for (const auto& [key, value] : entries) {
    auto parts = SplitNamespacedKey(key);
    if (!parts || value.empty()) {
      continue;
    }
    if (parts->second == "available-identities") {
      std::optional<base::Value::Dict> dict = base::JSONReader::ReadDict(value);
      if (!dict) {
        return true;
      }
      const base::Value* data = dict->Find("data");
      if (!data || data->is_none()) {
        continue;
      }
      if (!data->is_dict() || !data->GetDict().empty()) {
        return true;
      }
    } else if (parts->second == "last-identity-used") {
      std::optional<base::Value::Dict> dict = base::JSONReader::ReadDict(value);
      if (!dict) {
        return true;
      }
      const base::Value* data = dict->Find("data");
      if (!data || data->is_none()) {
        continue;
      }
      if (!data->is_dict()) {
        if (data->is_string() && data->GetString().empty()) {
          continue;
        }
        return true;
      }
      const base::Value::Dict& data_dict = data->GetDict();
      const std::string* identity_type = data_dict.FindString("identityType");
      if (identity_type && !identity_type->empty() &&
          *identity_type != "UNAUTHENTICATED" &&
          *identity_type != "SIGNED_OUT") {
        return true;
      }
      if (!identity_type && !data_dict.empty()) {
        return true;
      }
    }
  }
  return false;
}

std::string SerializeLegacyStorageRecord(
    const url::Origin& origin,
    const std::map<std::string, std::string>& entries) {
  cobalt::storage::Storage storage;
  if (!entries.empty()) {
    cobalt::storage::LocalStorage* local_storage = storage.add_local_storages();
    local_storage->set_serialized_origin(origin.Serialize());
    for (const auto& [key, value] : entries) {
      cobalt::storage::LocalStorageEntry* entry =
          local_storage->add_local_storage_entries();
      entry->set_key(key);
      entry->set_value(value);
    }
  }
  std::string out(kLegacyRecordHeader);
  storage.AppendToString(&out);
  return out;
}

std::optional<std::string> SerializeLegacyStorageRecordCapped(
    const url::Origin& origin,
    const std::map<std::string, std::string>& entries) {
  std::map<std::string, std::string> security_entries;
  for (const auto& [key, value] : entries) {
    if (ClassifyLocalStorageKey(key) == KeyCategory::kSecurityOrSafety) {
      if (value.size() > kMaxSecurityKeyValueBytes) {
        return std::nullopt;
      }
      security_entries.emplace(key, value);
    }
  }
  if (!security_entries.empty() &&
      SerializeLegacyStorageRecord(origin, security_entries).size() >
          kMaxLegacyRecordWriteBytes) {
    return std::nullopt;
  }
  std::string combined = SerializeLegacyStorageRecord(origin, entries);
  if (combined.size() > kMaxLegacyRecordWriteBytes) {
    return std::nullopt;
  }
  return combined;
}

void ReconcileLocalStorageWithEntries(
    StoragePartitionGetter get_partition,
    const url::Origin& origin,
    std::map<std::string, std::string> c25_mirrored,
    ReconcileCallback done) {
  base::ElapsedTimer elapsed_timer;
  if (!get_partition || !get_partition.Run()) {
    RecordReconcileMetrics(elapsed_timer.Elapsed(),
                           ReconcileOutcome::kInvalidUrl);
    std::move(done).Run(ReconcileResult(/*ok=*/false, std::nullopt));
    return;
  }
  auto state = base::MakeRefCounted<ReconcileState>(
      std::move(get_partition), origin, std::move(c25_mirrored),
      std::move(elapsed_timer), std::move(done));
  state->Start();
}

void ReconcileCredentialsFromLegacyRecord(StoragePartitionGetter get_partition,
                                          const url::Origin& origin,
                                          const std::string& record_name,
                                          const base::FilePath& digest_path,
                                          ReconcileCallback done) {
  base::ElapsedTimer elapsed_timer;
  if (!get_partition || !get_partition.Run()) {
    RecordReconcileMetrics(elapsed_timer.Elapsed(),
                           ReconcileOutcome::kInvalidUrl);
    std::move(done).Run(ReconcileResult(/*ok=*/false, std::nullopt));
    return;
  }
  GetSharedStorageTaskRunner()->PostTaskAndReplyWithResult(
      FROM_HERE,
      base::BindOnce(&LoadReconcilePlanBlocking, origin, record_name,
                     digest_path),
      base::BindOnce(&OnReconcilePlanLoaded, std::move(get_partition), origin,
                     std::move(elapsed_timer), std::move(done)));
}

void ReconcileCredentialsFromLegacyRecordForInitialUrl(
    StoragePartitionGetter get_partition,
    ReconcileCallback done) {
  GURL initial_url(
      switches::GetInitialURL(*base::CommandLine::ForCurrentProcess()));
  if (!get_partition || !get_partition.Run() || !initial_url.is_valid() ||
      !initial_url.SchemeIs("https") ||
      url::Origin::Create(initial_url).opaque()) {
    RecordReconcileMetrics(base::TimeDelta(), ReconcileOutcome::kInvalidUrl);
    std::move(done).Run(ReconcileResult(/*ok=*/true, std::nullopt));
    return;
  }
  ReconcileCredentialsFromLegacyRecord(
      std::move(get_partition), url::Origin::Create(initial_url),
      GetApplicationKey(initial_url), GetLegacyRecordDigestPath(),
      std::move(done));
}

void DeleteUnnamedFallbackRecord() {
  if (!GetStorageRecordCallbacks().remove.Run("")) {
    // POSIX SbStorageDeleteRecord returns false with ENOENT once deleted.
    VLOG(1) << "Unnamed legacy storage record absent or could not be deleted.";
  }
}

void EnsureCleanupManifestWrittenForPaths(const std::string& raw_url,
                                          const base::FilePath& user_data_dir,
                                          const base::FilePath& cache_dir,
                                          const base::FilePath& sb_cache_dir) {
  const std::string app_key = starboard::GetAppKey(raw_url);
  if (!IsValidAppKey(app_key)) {
    return;
  }
  const base::FilePath clean_profile_dir =
      user_data_dir.StripTrailingSeparators();
  if (!IsValidManifestPath(clean_profile_dir.value())) {
    return;
  }
  std::string cache_dir_str;
  if (!sb_cache_dir.empty() && !cache_dir.empty()) {
    const base::FilePath clean_sb_cache =
        sb_cache_dir.StripTrailingSeparators();
    const base::FilePath clean_cache = cache_dir.StripTrailingSeparators();
    if (clean_sb_cache.IsAbsolute() && clean_cache.IsAbsolute() &&
        clean_sb_cache.Append(app_key) == clean_cache &&
        IsValidManifestPath(clean_cache.value())) {
      cache_dir_str = clean_cache.value();
    }
  }

  // Write the ownership nonce before upserting the manifest record.
  const base::FilePath nonce_path =
      clean_profile_dir.Append(kC27CleanupNonceFileName);
  std::string nonce;
  if (!base::ReadFileToStringWithMaxSize(nonce_path, &nonce,
                                         kMaxNonceFileBytes) ||
      !IsValidCleanupNonce(nonce)) {
    uint8_t raw[16];
    base::RandBytes(raw);
    nonce = base::HexEncode(raw);
    if (!base::CreateDirectory(clean_profile_dir) ||
        !base::ImportantFileWriter::WriteFileAtomically(nonce_path, nonce)) {
      LOG(WARNING) << "LegacyStorageWriter: failed to write cleanup nonce.";
      return;
    }
  }

  auto existing =
      ReadStorageRecord(kC27CleanupManifestRecordName, kMaxManifestBytes);
  ParsedManifest parsed;
  if (existing.has_value()) {
    if (!base::StartsWith(*existing, kManifestHeader)) {
      LOG(WARNING) << "LegacyStorageWriter: preserving unrecognized cleanup "
                      "manifest version.";
      return;
    }
    parsed = ParseCleanupManifest(*existing);
  } else if (existing.error() != StorageRecordReadError::kAbsentOrEmpty) {
    LOG(WARNING) << "LegacyStorageWriter: failed to read cleanup manifest.";
    return;
  }

  const CleanupManifestEntry desired{app_key, nonce, clean_profile_dir.value(),
                                     cache_dir_str};
  if (!parsed.had_invalid_or_duplicate) {
    for (const CleanupManifestEntry& entry : parsed.entries) {
      if (entry.app_key == app_key) {
        if (entry == desired) {
          return;
        }
        break;
      }
    }
  }

  std::erase_if(parsed.entries, [&app_key](const CleanupManifestEntry& entry) {
    return entry.app_key == app_key;
  });
  parsed.entries.push_back(desired);
  while (parsed.entries.size() > kMaxManifestEntries) {
    parsed.entries.erase(parsed.entries.begin());
  }

  std::string serialized = SerializeCleanupManifest(parsed.entries);
  while (serialized.size() > kMaxManifestBytes && parsed.entries.size() > 1) {
    parsed.entries.erase(parsed.entries.begin());
    serialized = SerializeCleanupManifest(parsed.entries);
  }
  if (serialized.size() > kMaxManifestBytes) {
    LOG(WARNING) << "LegacyStorageWriter: cleanup manifest entry exceeds "
                 << kMaxManifestBytes << " bytes; skipping write.";
    return;
  }
  if (!GetStorageRecordCallbacks().write.Run(kC27CleanupManifestRecordName,
                                             serialized)) {
    LOG(WARNING) << "LegacyStorageWriter: failed to write cleanup manifest.";
  }
}

void EnsureCleanupManifestWritten(const std::string& raw_url) {
  base::FilePath user_data_dir;
  if (!base::PathService::Get(content::SHELL_DIR_USER_DATA, &user_data_dir)) {
    return;
  }
  base::FilePath cache_dir;
  base::PathService::Get(base::DIR_CACHE, &cache_dir);
  base::FilePath sb_cache_dir;
  std::vector<char> sb_cache_buf(static_cast<size_t>(kSbFileMaxPath) + 1, 0);
  if (SbSystemGetPath(kSbSystemPathCacheDirectory, sb_cache_buf.data(),
                      kSbFileMaxPath)) {
    sb_cache_dir = base::FilePath(sb_cache_buf.data());
  }
  EnsureCleanupManifestWrittenForPaths(raw_url, user_data_dir, cache_dir,
                                       sb_cache_dir);
}

void RunSunsetLegacyRollbackCleanup(const std::string& raw_url) {
  StorageRecordCallbacks callbacks = GetStorageRecordCallbacks();
  GURL initial_url(raw_url);
  if (initial_url.is_valid()) {
    const std::string record_name = GetApplicationKey(initial_url);
    if (!callbacks.remove.Run(record_name)) {
      VLOG(1) << "Named legacy storage record absent or could not be deleted.";
    }
  }
  DeleteUnnamedFallbackRecord();
  const base::FilePath digest_path = GetLegacyRecordDigestPath();
  if (!digest_path.empty() && base::PathExists(digest_path)) {
    base::DeleteFile(digest_path);
  }
  const base::FilePath nonce_path = GetCleanupNoncePath();
  if (!nonce_path.empty() && base::PathExists(nonce_path)) {
    base::DeleteFile(nonce_path);
  }
  RemoveCleanupManifestEntry(raw_url);
}

// static
std::unique_ptr<LegacyStorageWriter> LegacyStorageWriter::CreateForInitialUrl(
    content::StoragePartition* partition,
    const ReconcileResult& reconcile_result,
    BindAreaCallback bind_area) {
  if (!reconcile_result.ok) {
    return nullptr;
  }
  GURL initial_url(
      switches::GetInitialURL(*base::CommandLine::ForCurrentProcess()));
  if ((!partition && !bind_area) || !initial_url.is_valid() ||
      !initial_url.SchemeIs("https")) {
    return nullptr;
  }
  url::Origin origin = url::Origin::Create(initial_url);
  if (origin.opaque()) {
    return nullptr;
  }
  if (!bind_area) {
    bind_area = base::BindRepeating(
        [](content::StoragePartition* partition, url::Origin origin,
           mojo::PendingReceiver<blink::mojom::StorageArea> receiver) {
          partition->GetLocalStorageControl()->BindStorageArea(
              blink::StorageKey::CreateFirstParty(origin), std::move(receiver));
        },
        base::Unretained(partition), origin);
  }
  auto writer = std::make_unique<LegacyStorageWriter>(
      origin, GetApplicationKey(initial_url), GetLegacyRecordDigestPath(),
      reconcile_result.verified_on_disk_digest, std::move(bind_area));
  writer->BindAndSnapshot();
  return writer;
}

LegacyStorageWriter::LegacyStorageWriter(
    const url::Origin& origin,
    std::string record_name,
    base::FilePath digest_path,
    std::optional<std::string> initial_on_disk_digest,
    BindAreaCallback bind_area)
    : origin_(origin),
      record_name_(std::move(record_name)),
      digest_path_(std::move(digest_path)),
      bind_area_(std::move(bind_area)),
      io_task_runner_(GetSharedStorageTaskRunner()),
      last_committed_digest_(std::move(initial_on_disk_digest)) {}

LegacyStorageWriter::~LegacyStorageWriter() {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  write_timer_.Stop();
  rebind_timer_.Stop();
  if (has_snapshot_ && dirty_) {
    WriteNow(/*allow_reply_callback=*/false);
  }
}

void LegacyStorageWriter::Start(
    mojo::PendingRemote<blink::mojom::StorageArea> area) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  rebind_timer_.Stop();
  area_.reset();
  observer_receiver_.reset();
  area_.Bind(std::move(area));
  AttachDisconnectHandlersAndSnapshot();
}

void LegacyStorageWriter::Flush(base::OnceClosure callback) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  write_timer_.Stop();
  write_retry_pending_ = false;
  if (has_snapshot_ && (dirty_ || !last_committed_digest_)) {
    WriteNow(/*allow_reply_callback=*/true);
  }
  io_task_runner_->PostTaskAndReply(FROM_HERE, base::DoNothing(),
                                    std::move(callback));
}

void LegacyStorageWriter::KeyChanged(
    const std::vector<uint8_t>& key,
    const std::vector<uint8_t>& new_value,
    const std::optional<std::vector<uint8_t>>& old_value,
    const std::string& source) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  if (UpdateEntry(key, &new_value)) {
    ++mutation_gen_;
    dirty_ = true;
    write_retry_count_ = 0;
    ScheduleWrite();
  }
}

void LegacyStorageWriter::KeyDeleted(
    const std::vector<uint8_t>& key,
    const std::optional<std::vector<uint8_t>>& old_value,
    const std::string& source) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  if (UpdateEntry(key, nullptr)) {
    ++mutation_gen_;
    dirty_ = true;
    write_retry_count_ = 0;
    ScheduleWrite();
  }
}

void LegacyStorageWriter::AllDeleted(bool was_nonempty,
                                     const std::string& source) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  entries_.clear();
  undecodable_security_keys_.clear();
  has_snapshot_ = true;
  ++mutation_gen_;
  dirty_ = true;
  write_retry_count_ = 0;
  ScheduleWrite();
}

// static
LegacyStorageWriter::WriteRecordResult LegacyStorageWriter::WriteRecordBlocking(
    const std::string& record_name,
    const base::FilePath& digest_path,
    const std::string& bytes,
    const std::string& digest,
    bool is_signed_out) {
  StorageRecordCallbacks callbacks = GetStorageRecordCallbacks();
  if (!callbacks.write.Run(record_name, bytes)) {
    if (is_signed_out && callbacks.remove.Run(record_name)) {
      if (callbacks.write.Run(record_name, bytes)) {
        LOG(INFO) << "LegacyStorageWriter: wrote C25 record (" << bytes.size()
                  << " bytes) after removing prior record.";
        WriteDigestBestEffort(digest_path, digest);
        base::UmaHistogramBoolean(kWriteSuccessHistogram, true);
        return {.ok = true, .deleted_fallback = false};
      }
      // Remove any empty record created by the failed retry write.
      callbacks.remove.Run(record_name);
      LOG(WARNING) << "LegacyStorageWriter: write failed during sign-out; "
                      "deleted prior C25 record as fallback.";
      WriteDigestBestEffort(digest_path, kDeletedRecordDigestSentinel);
      base::UmaHistogramBoolean(kWriteSuccessHistogram, false);
      return {.ok = true, .deleted_fallback = true};
    }
    LOG(ERROR) << "LegacyStorageWriter: failed to write C25 record.";
    base::UmaHistogramBoolean(kWriteSuccessHistogram, false);
    return {.ok = false, .deleted_fallback = false};
  }
  LOG(INFO) << "LegacyStorageWriter: wrote C25 record (" << bytes.size()
            << " bytes).";
  // Write the digest only after the storage record succeeds so an interrupted
  // update leaves a mismatched digest and triggers an idempotent reconcile.
  WriteDigestBestEffort(digest_path, digest);
  base::UmaHistogramBoolean(kWriteSuccessHistogram, true);
  return {.ok = true, .deleted_fallback = false};
}

void LegacyStorageWriter::BindAndSnapshot() {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  if (!bind_area_) {
    return;
  }
  rebind_timer_.Stop();
  area_.reset();
  observer_receiver_.reset();
  bind_area_.Run(area_.BindNewPipeAndPassReceiver());
  AttachDisconnectHandlersAndSnapshot();
}

void LegacyStorageWriter::AttachDisconnectHandlersAndSnapshot() {
  area_.set_disconnect_handler(base::BindOnce(
      &LegacyStorageWriter::OnMojoDisconnect, base::Unretained(this)));
  auto observer_remote = observer_receiver_.BindNewPipeAndPassRemote();
  observer_receiver_.set_disconnect_handler(base::BindOnce(
      &LegacyStorageWriter::OnMojoDisconnect, base::Unretained(this)));
  area_->GetAll(std::move(observer_remote),
                base::BindOnce(&LegacyStorageWriter::OnSnapshot,
                               weak_factory_.GetWeakPtr(), mutation_gen_,
                               /*is_reconnect=*/true));
}

void LegacyStorageWriter::OnMojoDisconnect() {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  // Reset both pipes immediately to coalesce simultaneous disconnects.
  area_.reset();
  observer_receiver_.reset();
  if (!bind_area_ || rebind_timer_.IsRunning()) {
    return;
  }
  if (rebind_attempts_ >= kMaxRebindAttempts) {
    LOG(ERROR) << "LegacyStorageWriter: exhausted StorageArea rebind attempts.";
    base::UmaHistogramBoolean(kRebindExhaustedHistogram, true);
    return;
  }
  const base::TimeDelta delay =
      base::Milliseconds(250) * (1 << rebind_attempts_);
  ++rebind_attempts_;
  LOG(WARNING) << "LegacyStorageWriter: StorageArea disconnected; rebinding in "
               << delay.InMilliseconds() << " ms (attempt " << rebind_attempts_
               << " of " << kMaxRebindAttempts << ").";
  rebind_timer_.Start(FROM_HERE, delay,
                      base::BindOnce(&LegacyStorageWriter::BindAndSnapshot,
                                     base::Unretained(this)));
}

bool LegacyStorageWriter::UpdateEntry(const std::vector<uint8_t>& key,
                                      const std::vector<uint8_t>* value) {
  std::optional<std::string> decoded_key = DecodeLocalStorageString(key);
  if (!decoded_key) {
    return false;
  }
  const KeyCategory category = ClassifyLocalStorageKey(*decoded_key);
  if (category != KeyCategory::kIdentity &&
      category != KeyCategory::kSecurityOrSafety) {
    return false;
  }
  if (!value) {
    entries_.erase(*decoded_key);
    undecodable_security_keys_.erase(*decoded_key);
    return true;
  }
  std::optional<std::string> decoded_value = DecodeLocalStorageString(*value);
  if (!decoded_value) {
    if (category == KeyCategory::kSecurityOrSafety) {
      LOG(WARNING) << "LegacyStorageWriter: undecodable security value for "
                   << *decoded_key << "; skipping signed-in record writes.";
      undecodable_security_keys_.insert(*decoded_key);
      return true;
    }
    LOG(WARNING) << "LegacyStorageWriter: undecodable value for "
                 << *decoded_key << "; clearing stale entry.";
    entries_.erase(*decoded_key);
    return true;
  }
  undecodable_security_keys_.erase(*decoded_key);
  entries_[*decoded_key] = std::move(*decoded_value);
  return true;
}

void LegacyStorageWriter::ScheduleWrite() {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  if (!write_timer_.IsRunning() || write_retry_pending_) {
    write_retry_pending_ = false;
    write_timer_.Start(FROM_HERE, kWriteDelay,
                       base::BindOnce(&LegacyStorageWriter::OnWriteTimer,
                                      base::Unretained(this)));
  }
}

void LegacyStorageWriter::OnWriteTimer() {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  write_retry_pending_ = false;
  if (!area_.is_connected()) {
    if (has_snapshot_) {
      WriteNow(/*allow_reply_callback=*/true);
    }
    return;
  }
  area_->GetAll(mojo::NullRemote(),
                base::BindOnce(&LegacyStorageWriter::OnSnapshot,
                               weak_factory_.GetWeakPtr(), mutation_gen_,
                               /*is_reconnect=*/false));
}

void LegacyStorageWriter::OnSnapshot(
    uint64_t snapshot_gen,
    bool is_reconnect,
    std::vector<blink::mojom::KeyValuePtr> data) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  rebind_attempts_ = 0;
  if (!has_snapshot_) {
    if (snapshot_gen != mutation_gen_) {
      if (area_.is_connected()) {
        area_->GetAll(mojo::NullRemote(),
                      base::BindOnce(&LegacyStorageWriter::OnSnapshot,
                                     weak_factory_.GetWeakPtr(), mutation_gen_,
                                     /*is_reconnect=*/false));
      }
      return;
    }
    has_snapshot_ = true;
    write_timer_.Stop();
    write_retry_pending_ = false;
  } else if (snapshot_gen != mutation_gen_) {
    ScheduleWrite();
    return;
  } else if (write_timer_.IsRunning()) {
    if (!is_reconnect) {
      return;
    }
    write_timer_.Stop();
    write_retry_pending_ = false;
  }
  entries_.clear();
  undecodable_security_keys_.clear();
  for (const auto& key_value : data) {
    UpdateEntry(key_value->key, &key_value->value);
  }
  WriteNow(/*allow_reply_callback=*/true);
}

void LegacyStorageWriter::WriteNow(bool allow_reply_callback) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  dirty_ = false;
  base::UmaHistogramCounts100(kMatchedKeyCountHistogram,
                              static_cast<int>(entries_.size()));
  const bool is_signed_out = !HasSignedInCredentials(entries_);
  std::optional<std::string> bytes;
  if (!undecodable_security_keys_.empty()) {
    if (!is_signed_out) {
      LOG(ERROR) << "LegacyStorageWriter: undecodable security key present; "
                    "skipping write.";
      return;
    }
    LOG(ERROR) << "LegacyStorageWriter: signed-out C25 record has undecodable "
                  "security key; writing header-only SAV1 record to clear "
                  "prior credentials.";
    bytes = std::string(kLegacyRecordHeader, kLegacyRecordHeaderSize);
  }
  if (!bytes) {
    bytes = SerializeLegacyStorageRecordCapped(origin_, entries_);
  }
  if (!bytes) {
    base::UmaHistogramBoolean(kPayloadOverCapHistogram, true);
    if (!is_signed_out) {
      LOG(ERROR) << "LegacyStorageWriter: C25 record exceeds size cap; "
                    "skipping write.";
      return;
    }
    LOG(ERROR) << "LegacyStorageWriter: signed-out C25 record exceeds size "
                  "cap; writing header-only SAV1 record to clear prior "
                  "credentials.";
    bytes = std::string(kLegacyRecordHeader, kLegacyRecordHeaderSize);
  }
  std::string digest = ComputeLegacyRecordDigest(*bytes);
  if ((!in_flight_digest_ && last_committed_digest_ == digest) ||
      (in_flight_digest_ && *in_flight_digest_ == digest)) {
    return;
  }
  const uint64_t gen = ++next_write_gen_;
  in_flight_digest_ = digest;
  LOG(INFO) << "LegacyStorageWriter: credential keys present="
            << entries_.size();
  auto write_task =
      base::BindOnce(&LegacyStorageWriter::WriteRecordBlocking, record_name_,
                     digest_path_, std::move(*bytes), digest, is_signed_out);
  if (allow_reply_callback) {
    io_task_runner_->PostTaskAndReplyWithResult(
        FROM_HERE, std::move(write_task),
        base::BindOnce(&LegacyStorageWriter::OnWriteComplete,
                       weak_factory_.GetWeakPtr(), gen, std::move(digest)));
  } else {
    io_task_runner_->PostTask(
        FROM_HERE,
        std::move(write_task).Then(base::BindOnce([](WriteRecordResult) {})));
  }
}

void LegacyStorageWriter::OnWriteComplete(uint64_t gen,
                                          std::string attempted_digest,
                                          WriteRecordResult result) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  const bool is_latest = (gen == next_write_gen_);
  if (is_latest) {
    in_flight_digest_.reset();
  }
  if (result.ok) {
    last_committed_digest_ =
        result.deleted_fallback
            ? std::nullopt
            : std::optional<std::string>(std::move(attempted_digest));
    write_retry_count_ = 0;
    return;
  }
  if (!is_latest) {
    return;
  }
  dirty_ = true;
  if (!write_timer_.IsRunning() && write_retry_count_ < kMaxWriteRetries) {
    const base::TimeDelta delay = base::Seconds(2) * (1 << write_retry_count_);
    ++write_retry_count_;
    write_retry_pending_ = true;
    write_timer_.Start(FROM_HERE, delay,
                       base::BindOnce(&LegacyStorageWriter::OnWriteTimer,
                                      base::Unretained(this)));
  }
}

}  // namespace migrate_storage_record
}  // namespace cobalt

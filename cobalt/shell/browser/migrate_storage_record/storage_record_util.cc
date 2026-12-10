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

#include "cobalt/shell/browser/migrate_storage_record/storage_record_util.h"

#include <cstring>
#include <limits>
#include <utility>

#include "base/functional/bind.h"
#include "base/no_destructor.h"
#include "base/strings/utf_string_conversions.h"
#include "base/synchronization/lock.h"
#include "base/task/lazy_thread_pool_task_runner.h"
#include "base/task/sequenced_task_runner.h"
#include "cobalt/shell/browser/migrate_storage_record/storage.pb.h"
#include "starboard/common/storage.h"
#include "starboard/storage.h"
#include "url/gurl.h"

namespace cobalt {
namespace migrate_storage_record {
namespace {

// blink::CachedStorageArea StorageFormat values.
constexpr uint8_t kFormatUTF16 = 0;
constexpr uint8_t kFormatLatin1 = 1;

base::LazyThreadPoolSequencedTaskRunner g_shared_storage_task_runner =
    LAZY_THREAD_POOL_SEQUENCED_TASK_RUNNER_INITIALIZER(
        base::TaskTraits(base::MayBlock(),
                         base::TaskPriority::USER_VISIBLE,
                         base::TaskShutdownBehavior::BLOCK_SHUTDOWN));

base::Lock& StorageCallbacksLock() {
  static base::NoDestructor<base::Lock> lock;
  return *lock;
}

std::optional<StorageRecordCallbacks>& StorageCallbacksOverride() {
  static base::NoDestructor<std::optional<StorageRecordCallbacks>> callbacks;
  return *callbacks;
}

base::expected<std::string, StorageRecordReadError> DefaultReadStorageRecord(
    const std::string& record_name,
    size_t max_bytes) {
  auto record =
      record_name.empty()
          ? std::make_unique<starboard::StorageRecord>()
          : std::make_unique<starboard::StorageRecord>(record_name.c_str());
  if (!record->IsValid()) {
    return base::unexpected(StorageRecordReadError::kIoError);
  }
  const int64_t size = record->GetSize();
  if (size < 0) {
    return base::unexpected(StorageRecordReadError::kIoError);
  }
  if (size == 0) {
    // SbStorageOpenRecord opens with O_CREAT; delete empty records immediately
    // so read probes do not leave stray 0-byte files behind.
    record->Delete();
    return base::unexpected(StorageRecordReadError::kAbsentOrEmpty);
  }
  if (static_cast<uint64_t>(size) > max_bytes) {
    return base::unexpected(StorageRecordReadError::kTooLarge);
  }
  std::string bytes(static_cast<size_t>(size), '\0');
  if (record->Read(bytes.data(), size) != size) {
    return base::unexpected(StorageRecordReadError::kIoError);
  }
  return bytes;
}

bool DefaultWriteStorageRecord(const std::string& record_name,
                               const std::string& bytes) {
  auto record =
      record_name.empty()
          ? std::make_unique<starboard::StorageRecord>()
          : std::make_unique<starboard::StorageRecord>(record_name.c_str());
  return record->IsValid() &&
         record->Write(bytes.data(), static_cast<int64_t>(bytes.size())) &&
         record->Close();
}

bool DefaultDeleteStorageRecord(const std::string& record_name) {
  // Call SbStorageDeleteRecord directly instead of constructing
  // starboard::StorageRecord, which calls open(O_CREAT).
  return SbStorageDeleteRecord(record_name.empty() ? nullptr
                                                   : record_name.c_str());
}

StorageRecordCallbacks DefaultStorageRecordCallbacks() {
  StorageRecordCallbacks callbacks;
  callbacks.read = base::BindRepeating(&DefaultReadStorageRecord);
  callbacks.write = base::BindRepeating(&DefaultWriteStorageRecord);
  callbacks.remove = base::BindRepeating(&DefaultDeleteStorageRecord);
  return callbacks;
}

}  // namespace

StorageRecordCallbacks::StorageRecordCallbacks() = default;
StorageRecordCallbacks::StorageRecordCallbacks(const StorageRecordCallbacks&) =
    default;
StorageRecordCallbacks& StorageRecordCallbacks::operator=(
    const StorageRecordCallbacks&) = default;
StorageRecordCallbacks::StorageRecordCallbacks(StorageRecordCallbacks&&) =
    default;
StorageRecordCallbacks& StorageRecordCallbacks::operator=(
    StorageRecordCallbacks&&) = default;
StorageRecordCallbacks::~StorageRecordCallbacks() = default;

scoped_refptr<base::SequencedTaskRunner> GetSharedStorageTaskRunner() {
  return g_shared_storage_task_runner.Get();
}

StorageRecordCallbacks GetStorageRecordCallbacks() {
  base::AutoLock lock(StorageCallbacksLock());
  if (StorageCallbacksOverride().has_value()) {
    return *StorageCallbacksOverride();
  }
  return DefaultStorageRecordCallbacks();
}

ScopedStorageRecordCallbacksForTesting::ScopedStorageRecordCallbacksForTesting(
    StorageRecordCallbacks callbacks) {
  base::AutoLock lock(StorageCallbacksLock());
  previous_ = std::move(StorageCallbacksOverride());
  StorageCallbacksOverride() = std::move(callbacks);
}

ScopedStorageRecordCallbacksForTesting::
    ~ScopedStorageRecordCallbacksForTesting() {
  base::AutoLock lock(StorageCallbacksLock());
  StorageCallbacksOverride() = std::move(previous_);
}

base::expected<std::string, StorageRecordReadError> ReadStorageRecord(
    const std::string& record_name,
    size_t max_bytes) {
  auto result = GetStorageRecordCallbacks().read.Run(record_name, max_bytes);
  if (result.has_value()) {
    if (result->empty()) {
      return base::unexpected(StorageRecordReadError::kAbsentOrEmpty);
    }
    if (result->size() > max_bytes) {
      return base::unexpected(StorageRecordReadError::kTooLarge);
    }
  }
  return result;
}

base::expected<std::unique_ptr<cobalt::storage::Storage>,
               StorageRecordParseError>
ParseLegacyStorageRecord(std::string_view bytes) {
  if (bytes.size() < kLegacyRecordHeaderSize) {
    return base::unexpected(StorageRecordParseError::kTooSmall);
  }
  if (bytes.compare(0, kLegacyRecordHeaderSize, kLegacyRecordHeader) != 0) {
    return base::unexpected(StorageRecordParseError::kHeaderMismatch);
  }
  const size_t payload_size = bytes.size() - kLegacyRecordHeaderSize;
  if (payload_size > static_cast<size_t>(std::numeric_limits<int>::max())) {
    return base::unexpected(StorageRecordParseError::kParseError);
  }
  auto storage = std::make_unique<cobalt::storage::Storage>();
  if (!storage->ParseFromArray(bytes.data() + kLegacyRecordHeaderSize,
                               static_cast<int>(payload_size))) {
    return base::unexpected(StorageRecordParseError::kParseError);
  }
  return storage;
}

bool IsHttpsSameOrigin(const url::Origin& expected_origin,
                       std::string_view serialized_origin) {
  GURL candidate(serialized_origin);
  return candidate.SchemeIs("https") &&
         expected_origin.IsSameOriginWith(candidate);
}

std::vector<uint8_t> EncodeLocalStorageString(const std::string& utf8) {
  const std::u16string utf16 = base::UTF8ToUTF16(utf8);
  bool latin1 = true;
  for (char16_t c : utf16) {
    if (c > 0xFF) {
      latin1 = false;
      break;
    }
  }
  std::vector<uint8_t> out;
  if (latin1) {
    out.reserve(utf16.size() + 1);
    out.push_back(kFormatLatin1);
    for (char16_t c : utf16) {
      out.push_back(static_cast<uint8_t>(c));
    }
  } else {
    out.resize(1 + utf16.size() * sizeof(char16_t));
    out[0] = kFormatUTF16;
    std::memcpy(out.data() + 1, utf16.data(), utf16.size() * sizeof(char16_t));
  }
  return out;
}

std::optional<std::string> DecodeLocalStorageString(
    const std::vector<uint8_t>& bytes) {
  if (bytes.empty()) {
    return std::string();
  }
  std::u16string utf16;
  const size_t payload_size = bytes.size() - 1;
  switch (bytes[0]) {
    case kFormatLatin1:
      // Widen each Latin-1 byte to a UTF-16 code unit (U+0000..U+00FF) so raw
      // bytes >= 0x80 become valid UTF-8.
      utf16.reserve(payload_size);
      for (size_t i = 1; i < bytes.size(); ++i) {
        utf16.push_back(static_cast<char16_t>(bytes[i]));
      }
      break;
    case kFormatUTF16:
      if (payload_size % sizeof(char16_t) != 0) {
        return std::nullopt;
      }
      utf16.resize(payload_size / sizeof(char16_t));
      std::memcpy(utf16.data(), bytes.data() + 1, payload_size);
      break;
    default:
      return std::nullopt;
  }
  // UTF16ToUTF8 replaces unpaired surrogates with U+FFFD so Cobalt 25's proto3
  // parser accepts the encoded value.
  return base::UTF16ToUTF8(utf16);
}

}  // namespace migrate_storage_record
}  // namespace cobalt

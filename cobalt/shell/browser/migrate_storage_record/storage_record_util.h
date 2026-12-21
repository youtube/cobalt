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

#ifndef COBALT_SHELL_BROWSER_MIGRATE_STORAGE_RECORD_STORAGE_RECORD_UTIL_H_
#define COBALT_SHELL_BROWSER_MIGRATE_STORAGE_RECORD_STORAGE_RECORD_UTIL_H_

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "base/functional/callback.h"
#include "base/memory/scoped_refptr.h"
#include "base/types/expected.h"
#include "url/origin.h"

namespace base {
class SequencedTaskRunner;
}  // namespace base

namespace content {
class StoragePartition;
}  // namespace content

namespace cobalt {
namespace storage {
class Storage;
}  // namespace storage

namespace migrate_storage_record {

// Returns the active StoragePartition, or nullptr once the owning
// BrowserContext begins tearing down during shutdown.
using StoragePartitionGetter =
    base::RepeatingCallback<content::StoragePartition*()>;

// Matches Cobalt 25 cobalt/storage/storage_constants.cc kStorageHeader.
inline constexpr char kLegacyRecordHeader[] = "SAV1";
inline constexpr size_t kLegacyRecordHeaderSize = 4;

// Upper read caps enforced before allocating record buffers (and again on
// callback output length).
inline constexpr size_t kMaxLegacyRecordReadBytes = 1024 * 1024;
inline constexpr size_t kMaxMigrationRecordReadBytes = 4 * 1024 * 1024;

// Structured failure category for reading a Starboard storage record so
// callers do not confuse oversized records or transient I/O errors with an
// absent/empty record.
enum class StorageRecordReadError {
  kAbsentOrEmpty,
  kTooLarge,
  kIoError,
};

// Structured failure category for decoding a raw SAV1 storage record payload.
enum class StorageRecordParseError {
  kTooSmall,
  kHeaderMismatch,
  kParseError,
};

// Injectable Starboard storage backend seam (defaults to Starboard storage
// APIs). Enables Evergreen-safe hermetic unit tests without relying on
// setenv("HOME") reaching host glibc, and lets tests observe sequence
// placement and inject read/write failures deterministically.
// An empty |record_name| denotes the unnamed default storage record.
struct StorageRecordCallbacks {
  base::RepeatingCallback<base::expected<std::string, StorageRecordReadError>(
      const std::string& record_name,
      size_t max_bytes)>
      read;
  base::RepeatingCallback<bool(const std::string& record_name,
                               const std::string& bytes)>
      write;
  base::RepeatingCallback<bool(const std::string& record_name)> remove;

  StorageRecordCallbacks();
  StorageRecordCallbacks(const StorageRecordCallbacks&);
  StorageRecordCallbacks& operator=(const StorageRecordCallbacks&);
  StorageRecordCallbacks(StorageRecordCallbacks&&);
  StorageRecordCallbacks& operator=(StorageRecordCallbacks&&);
  ~StorageRecordCallbacks();
};

// Returns the single process-wide serialized MayBlock BLOCK_SHUTDOWN task
// runner used for all Starboard storage record I/O so no two records are ever
// opened concurrently (as required by starboard/storage.h).
scoped_refptr<base::SequencedTaskRunner> GetSharedStorageTaskRunner();

// Returns the active storage backend (test override if installed, otherwise
// the default Starboard storage backend). Thread-safe.
StorageRecordCallbacks GetStorageRecordCallbacks();

// Installs |callbacks| as the active storage backend for the lifetime of this
// object, then restores the previous callbacks.
class ScopedStorageRecordCallbacksForTesting {
 public:
  explicit ScopedStorageRecordCallbacksForTesting(
      StorageRecordCallbacks callbacks);
  ScopedStorageRecordCallbacksForTesting(
      const ScopedStorageRecordCallbacksForTesting&) = delete;
  ScopedStorageRecordCallbacksForTesting& operator=(
      const ScopedStorageRecordCallbacksForTesting&) = delete;
  ~ScopedStorageRecordCallbacksForTesting();

 private:
  std::optional<StorageRecordCallbacks> previous_;
};

// Reads |record_name| through the active storage callbacks, enforcing
// |max_bytes| both before allocation (in the default backend) and on the
// returned buffer.
base::expected<std::string, StorageRecordReadError> ReadStorageRecord(
    const std::string& record_name,
    size_t max_bytes);

// Validates the 4-byte "SAV1" prefix and parses the serialized
// cobalt.storage.Storage protobuf payload that follows it.
base::expected<std::unique_ptr<cobalt::storage::Storage>,
               StorageRecordParseError>
ParseLegacyStorageRecord(std::string_view bytes);

// Returns true if |serialized_origin| parses as an https URL matching
// |expected_origin|.
bool IsHttpsSameOrigin(const url::Origin& expected_origin,
                       std::string_view serialized_origin);

// Encodes UTF-8 as Blink's kLocalStorageDetectFormat bytes (Latin-1 if
// representable, else host-endian UTF-16). Inverse of
// DecodeLocalStorageString().
std::vector<uint8_t> EncodeLocalStorageString(const std::string& utf8);

// Inverse of Blink's kLocalStorageDetectFormat encoding: byte 0 is 1 (Latin-1,
// one byte per UTF-16 code unit) or 0 (host-endian UTF-16). Returns valid
// UTF-8, or nullopt if |bytes| is malformed.
std::optional<std::string> DecodeLocalStorageString(
    const std::vector<uint8_t>& bytes);

}  // namespace migrate_storage_record
}  // namespace cobalt

#endif  // COBALT_SHELL_BROWSER_MIGRATE_STORAGE_RECORD_STORAGE_RECORD_UTIL_H_

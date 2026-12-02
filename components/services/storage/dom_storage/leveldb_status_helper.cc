// Copyright 2025 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "components/services/storage/dom_storage/leveldb_status_helper.h"

#include "build/build_config.h"
#include "components/services/storage/dom_storage/db_status.h"
#include "third_party/leveldatabase/src/include/leveldb/status.h"

#if BUILDFLAG(IS_COBALT)
#include "base/files/file.h"
#include "base/metrics/histogram_functions.h"
#include "third_party/leveldatabase/env_chromium.h"
#endif  // BUILDFLAG(IS_COBALT)

namespace storage {

DbStatus FromLevelDBStatus(const leveldb::Status& status) {
  if (status.ok()) {
    return DbStatus::OK();
  } else if (status.IsNotFound()) {
    return DbStatus::NotFound(status.ToString());
  } else if (status.IsCorruption()) {
    return DbStatus::Corruption(status.ToString());
  } else if (status.IsNotSupportedError()) {
    return DbStatus::NotSupported(status.ToString());
  } else if (status.IsIOError()) {
    return DbStatus::IOError(status.ToString());
  } else {
    return DbStatus::InvalidArgument(status.ToString());
  }
}

#if BUILDFLAG(IS_COBALT)
void RecordCobaltLocalStorageDatabaseFileError(std::string_view stage,
                                               const DbStatus& status) {
  // `DbStatus` keeps the original leveldb::Status message, which carries the
  // ChromiumEnv method and base::File::Error. Rewrap it so
  // `ParseMethodAndError()` can extract the OS error.
  leveldb_env::MethodID method = leveldb_env::kNumEntries;
  base::File::Error error = base::File::FILE_OK;
  leveldb_env::ParseMethodAndError(leveldb::Status::IOError(status.ToString()),
                                   &method, &error);

  const int sample = -error;
  const int boundary = -base::File::FILE_ERROR_MAX;
  if (stage == "Open") {
    base::UmaHistogramExactLinear("Cobalt.LocalStorage.DatabaseFileError.Open",
                                  sample, boundary);
  } else if (stage == "Read") {
    base::UmaHistogramExactLinear("Cobalt.LocalStorage.DatabaseFileError.Read",
                                  sample, boundary);
  } else if (stage == "Commit") {
    base::UmaHistogramExactLinear(
        "Cobalt.LocalStorage.DatabaseFileError.Commit", sample, boundary);
  }
}
#endif  // BUILDFLAG(IS_COBALT)

}  // namespace storage

// Copyright 2025 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef COMPONENTS_SERVICES_STORAGE_DOM_STORAGE_LEVELDB_STATUS_HELPER_H_
#define COMPONENTS_SERVICES_STORAGE_DOM_STORAGE_LEVELDB_STATUS_HELPER_H_

#include "build/build_config.h"
#include "third_party/leveldatabase/src/include/leveldb/status.h"

#if BUILDFLAG(IS_COBALT)
#include <string_view>
#endif  // BUILDFLAG(IS_COBALT)

namespace storage {

class DbStatus;

// Creates a `storage::DbStatus` using the leveldb::Status's type and error
// message.
DbStatus FromLevelDBStatus(const leveldb::Status& status);

#if BUILDFLAG(IS_COBALT)
// Records the OS error behind a failed open, a failed VERSION read, or the
// first failed commit of a run of failures of the on-disk Local Storage
// database to `Cobalt.LocalStorage.DatabaseFileError.{stage}`, so fleet data
// shows which failures happen. FILE_OK means LevelDB reported no OS error (e.g.
// corruption). `stage` must be "Open", "Read" or "Commit".
void RecordCobaltLocalStorageDatabaseFileError(std::string_view stage,
                                               const DbStatus& status);
#endif  // BUILDFLAG(IS_COBALT)

}  // namespace storage

#endif  // COMPONENTS_SERVICES_STORAGE_DOM_STORAGE_LEVELDB_STATUS_HELPER_H_

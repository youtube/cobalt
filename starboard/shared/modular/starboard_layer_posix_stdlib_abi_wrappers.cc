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

#include "starboard/shared/modular/starboard_layer_posix_stdlib_abi_wrappers.h"

#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>

#include "starboard/common/log.h"
#include "starboard/shared/modular/starboard_layer_posix_fcntl_abi_wrappers.h"
#include "starboard/shared/modular/starboard_layer_posix_pipe2_abi_wrappers.h"

namespace {

int musl_flags_to_platform_flags(int flags) {
  int remaining_bits = flags;
  int platform_flags = 0;
  if (flags & MUSL_O_APPEND) {
    platform_flags |= O_APPEND;
    remaining_bits &= ~MUSL_O_APPEND;
  }
  if (flags & MUSL_O_CLOEXEC) {
    platform_flags |= O_CLOEXEC;
    remaining_bits &= ~MUSL_O_CLOEXEC;
  }
  if (flags & MUSL_O_CREAT) {
    platform_flags |= O_CREAT;
    remaining_bits &= ~MUSL_O_CREAT;
  }
  if (flags & MUSL_O_EXCL) {
    platform_flags |= O_EXCL;
    remaining_bits &= ~MUSL_O_EXCL;
  }
  if ((flags & MUSL_O_ACCMODE) == MUSL_O_RDWR) {
    platform_flags |= O_RDWR;
    remaining_bits &= ~MUSL_O_RDWR;
  }
  // musl's O_SYNC (and O_RSYNC) includes the O_DSYNC bit.
  if ((flags & MUSL_O_SYNC) == MUSL_O_SYNC) {
    platform_flags |= O_SYNC;
    remaining_bits &= ~MUSL_O_SYNC;
  } else if (flags & MUSL_O_DSYNC) {
    platform_flags |= O_DSYNC;
    remaining_bits &= ~MUSL_O_DSYNC;
  }

  if (remaining_bits) {
    SB_LOG(WARNING) << "Unexplained bits remaining in flags after conversion: "
                    << remaining_bits;
    return -1;
  }

  return platform_flags;
}

}  // namespace

int __abi_wrap_mkostemp(char* tmpl, int flags) {
  int platform_flags = musl_flags_to_platform_flags(flags);
  if (platform_flags == -1) {
    errno = EINVAL;
    return -1;
  }
  return mkostemp(tmpl, platform_flags);
}

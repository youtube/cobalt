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

#include <fcntl.h>
#include <stdlib.h>

static_assert(O_APPEND == 02000,
              "The Starboard layer wrapper expects this value from musl");
static_assert(O_CLOEXEC == 02000000,
              "The Starboard layer wrapper expects this value from musl");
static_assert(O_CREAT == 0100,
              "The Starboard layer wrapper expects this value from musl");
static_assert(O_DSYNC == 010000,
              "The Starboard layer wrapper expects this value from musl");
static_assert(O_EXCL == 0200,
              "The Starboard layer wrapper expects this value from musl");
static_assert(O_RSYNC == 04010000,
              "The Starboard layer wrapper expects this value from musl");
static_assert(O_SYNC == 04010000,
              "The Starboard layer wrapper expects this value from musl");

// On AOSP, -Wl,--wrap=mkostemp routes this to posix_emu's `__wrap_mkostemp()`.
int __abi_wrap_mkostemp(char* tmpl, int flags) {
  return mkostemp(tmpl, flags);
}

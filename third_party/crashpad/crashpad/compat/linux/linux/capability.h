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

#ifndef CRASHPAD_COMPAT_LINUX_LINUX_CAPABILITY_H_
#define CRASHPAD_COMPAT_LINUX_LINUX_CAPABILITY_H_

#if defined(__has_include_next) && __has_include_next(<linux/capability.h>)
#include_next <linux/capability.h>
#else
#include <stdint.h>

#define _LINUX_CAPABILITY_VERSION_3 0x20080522
#define _LINUX_CAPABILITY_U32S_3 2
#define CAP_SYS_PTRACE 19
#define CAP_TO_INDEX(x) ((x) >> 5)
#define CAP_TO_MASK(x) (1U << ((x) & 31))

typedef struct __user_cap_header_struct {
  uint32_t version;
  int pid;
} *cap_user_header_t;

typedef struct __user_cap_data_struct {
  uint32_t effective;
  uint32_t permitted;
  uint32_t inheritable;
} *cap_user_data_t;
#endif

#endif  // CRASHPAD_COMPAT_LINUX_LINUX_CAPABILITY_H_

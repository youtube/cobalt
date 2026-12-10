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

#ifndef CRASHPAD_COMPAT_LINUX_UNISTD_H_
#define CRASHPAD_COMPAT_LINUX_UNISTD_H_

#include_next <unistd.h>

#if defined(_LIBCPP_HAS_MUSL_LIBC) && defined(SB_IS_EVERGREEN)
// Evergreen musl's <unistd.h> includes syscall_arch.h, which defines a
// `syscall(name, ...)` macro. Undefine it so Crashpad handler code resolves to
// the real `syscall()` function exported by the restricted handler interface.
#ifdef syscall
#undef syscall
#endif
#ifdef __cplusplus
extern "C" {
#endif
long syscall(long number, ...);
#ifdef __cplusplus
}
#endif
#endif

#endif  // CRASHPAD_COMPAT_LINUX_UNISTD_H_

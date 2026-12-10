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

#ifndef CRASHPAD_COMPAT_LINUX_SYS_SYSCALL_H_
#define CRASHPAD_COMPAT_LINUX_SYS_SYSCALL_H_

#if defined(_LIBCPP_HAS_MUSL_LIBC) && defined(SB_IS_EVERGREEN)
#if defined(__x86_64__)
#include "third_party/musl/arch/x86_64/bits/syscall.h.in"
#elif defined(__aarch64__)
#include "third_party/musl/arch/aarch64/bits/syscall.h.in"
#elif defined(__arm__)
#include "third_party/musl/arch/arm/bits/syscall.h.in"
#elif defined(__i386__)
#include "third_party/musl/arch/i386/bits/syscall.h.in"
#else
#include_next <sys/syscall.h>
#endif

// Evergreen musl's <unistd.h> pulls in syscall_arch.h which defines a
// `syscall(name, ...)` macro for Starboard ABI redirection. Undefine it here
// so Crashpad handler code resolves to the real `syscall()` exported by the
// restricted handler interface.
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

#ifndef SYS_getdents64
#define SYS_getdents64 __NR_getdents64
#endif
#ifndef SYS_capget
#define SYS_capget __NR_capget
#endif
#ifndef SYS_tgkill
#define SYS_tgkill __NR_tgkill
#endif
#ifndef SYS_gettid
#define SYS_gettid __NR_gettid
#endif
#ifndef SYS_rt_tgsigqueueinfo
#define SYS_rt_tgsigqueueinfo __NR_rt_tgsigqueueinfo
#endif
#ifndef SYS_process_vm_readv
#define SYS_process_vm_readv __NR_process_vm_readv
#endif
#else
#include_next <sys/syscall.h>
#endif

#endif  // CRASHPAD_COMPAT_LINUX_SYS_SYSCALL_H_

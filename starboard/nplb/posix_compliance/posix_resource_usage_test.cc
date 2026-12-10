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

#include <errno.h>
#include <string.h>
#include <sys/resource.h>

#include "testing/gtest/include/gtest/gtest.h"

namespace nplb {
namespace {

class PosixGetrusageSuccessTests : public ::testing::TestWithParam<int> {};

TEST_P(PosixGetrusageSuccessTests, SucceedsForValidResource) {
  const int who = GetParam();
  struct rusage usage;

  errno = 0;
  const int result = getrusage(who, &usage);
  const int call_errno = errno;

  EXPECT_EQ(0, result) << "getrusage() failed unexpectedly. Errno: "
                       << call_errno << " (" << strerror(call_errno) << ")";
  EXPECT_EQ(0, call_errno);
}

INSTANTIATE_TEST_SUITE_P(PosixGetrusageTests,
                         PosixGetrusageSuccessTests,
                         ::testing::Values(RUSAGE_SELF,
                                           RUSAGE_CHILDREN,
                                           RUSAGE_THREAD));

TEST(PosixGetrusageTests, FailsForInvalidWho) {
  const int invalid_who = 42;
  struct rusage usage;

  errno = 0;
  EXPECT_EQ(-1, getrusage(invalid_who, &usage));
  EXPECT_EQ(EINVAL, errno) << "Expected EINVAL for invalid who, got: " << errno
                           << " (" << strerror(errno) << ")";
}

TEST(PosixGetrusageTests, FailsForInvalidRusage) {
  errno = 0;
  EXPECT_EQ(-1, getrusage(RUSAGE_SELF, nullptr));
  EXPECT_EQ(EFAULT, errno) << "Expected EFAULT for invalid who, got: " << errno
                           << " (" << strerror(errno) << ")";
}

}  // namespace
}  // namespace nplb

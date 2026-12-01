//
// Copyright 2019 Google LLC
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//      http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.
//

#include "googlesql/public/analyzer_output.h"

#include <string>
#include <utility>

#include "googlesql/common/timer_util.h"
#include "googlesql/public/options.pb.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "absl/container/flat_hash_map.h"
#include "absl/time/time.h"

namespace googlesql {

// Test peer granting read-only inspection of AnalyzerRuntimeInfo's private
// rewriters_details map without adding test-only accessors to the public API.
class AnalyzerRuntimeInfoTestPeer {
 public:
  static const absl::flat_hash_map<ResolvedASTRewrite,
                                   AnalyzerRuntimeInfo::RewriterDetails>&
  rewriters_details(const AnalyzerRuntimeInfo& info) {
    return info.impl_->rewriters_details;
  }
};

namespace {

using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Key;
using ::testing::Not;
using ::testing::UnorderedElementsAre;

internal::TimedValue MakeRecordedTimedValue() {
  const internal::ElapsedTimer timer = internal::MakeTimerStarted();
  while (true) {
    internal::TimedValue timed_value;
    timed_value.Accumulate(timer);
    if (timed_value.elapsed_duration() > absl::ZeroDuration()) {
      return timed_value;
    }
  }
}

TEST(AnalyzerRuntimeInfoTest,
     AccumulateAllWithEmptyRhsDoesNotAllocateRewritersDetails) {
  AnalyzerRuntimeInfo dst;
  AnalyzerRuntimeInfo rhs;

  dst.AccumulateAll(rhs);

  EXPECT_THAT(AnalyzerRuntimeInfoTestPeer::rewriters_details(dst), IsEmpty());
  EXPECT_EQ(AnalyzerRuntimeInfoTestPeer::rewriters_details(dst).capacity(), 0);
  const AnalyzerRuntimeInfo::RewriterDetails& absent =
      std::as_const(dst).rewriters_details(REWRITE_FLATTEN);
  EXPECT_EQ(absent.count, 0);
  EXPECT_EQ(absent.elapsed_duration(), absl::ZeroDuration());
  EXPECT_THAT(AnalyzerRuntimeInfoTestPeer::rewriters_details(dst), IsEmpty());
}

TEST(AnalyzerRuntimeInfoTest, AccumulateAllMergesOnlyPresentRewritersDetails) {
  AnalyzerRuntimeInfo dst;
  dst.rewriters_timed_value().Accumulate(MakeRecordedTimedValue());
  dst.rewriters_details(REWRITE_FLATTEN).count = 2;
  dst.rewriters_details(REWRITE_FLATTEN)
      .timed_value.Accumulate(MakeRecordedTimedValue());
  const absl::Duration dst_flatten_duration =
      std::as_const(dst).rewriters_details(REWRITE_FLATTEN).elapsed_duration();
  EXPECT_GT(dst_flatten_duration, absl::ZeroDuration());

  AnalyzerRuntimeInfo rhs;
  rhs.rewriters_timed_value().Accumulate(MakeRecordedTimedValue());
  rhs.rewriters_details(REWRITE_FLATTEN).count = 3;
  rhs.rewriters_details(REWRITE_FLATTEN)
      .timed_value.Accumulate(MakeRecordedTimedValue());
  const absl::Duration rhs_flatten_duration =
      std::as_const(rhs).rewriters_details(REWRITE_FLATTEN).elapsed_duration();
  EXPECT_GT(rhs_flatten_duration, absl::ZeroDuration());
  rhs.rewriters_details(REWRITE_PIVOT).count = 1;
  rhs.rewriters_details(REWRITE_PIVOT)
      .timed_value.Accumulate(MakeRecordedTimedValue());
  const absl::Duration rhs_pivot_duration =
      std::as_const(rhs).rewriters_details(REWRITE_PIVOT).elapsed_duration();
  EXPECT_GT(rhs_pivot_duration, absl::ZeroDuration());

  dst.AccumulateAll(rhs);

  EXPECT_THAT(AnalyzerRuntimeInfoTestPeer::rewriters_details(dst),
              UnorderedElementsAre(Key(REWRITE_FLATTEN), Key(REWRITE_PIVOT)));

  const AnalyzerRuntimeInfo& const_dst = dst;
  EXPECT_EQ(const_dst.rewriters_details(REWRITE_FLATTEN).count, 5);
  EXPECT_EQ(const_dst.rewriters_details(REWRITE_FLATTEN).elapsed_duration(),
            dst_flatten_duration + rhs_flatten_duration);
  EXPECT_EQ(const_dst.rewriters_details(REWRITE_PIVOT).count, 1);
  EXPECT_EQ(const_dst.rewriters_details(REWRITE_PIVOT).elapsed_duration(),
            rhs_pivot_duration);
  EXPECT_EQ(const_dst.rewriters_details(REWRITE_UNPIVOT).count, 0);
  EXPECT_EQ(const_dst.rewriters_details(REWRITE_UNPIVOT).elapsed_duration(),
            absl::ZeroDuration());
  EXPECT_EQ(AnalyzerRuntimeInfoTestPeer::rewriters_details(dst).size(), 2);

  const std::string debug_string = const_dst.DebugString(/*total_runs=*/1);
  EXPECT_THAT(debug_string, HasSubstr("REWRITE_FLATTEN"));
  EXPECT_THAT(debug_string, HasSubstr("REWRITE_PIVOT"));
  EXPECT_THAT(debug_string, Not(HasSubstr("REWRITE_UNPIVOT")));
}

TEST(AnalyzerRuntimeInfoTest, AccumulateAllSelfAccumulation) {
  AnalyzerRuntimeInfo info;
  info.rewriters_details(REWRITE_FLATTEN).count = 2;
  info.rewriters_details(REWRITE_FLATTEN)
      .timed_value.Accumulate(MakeRecordedTimedValue());
  const absl::Duration flatten_duration =
      std::as_const(info).rewriters_details(REWRITE_FLATTEN).elapsed_duration();
  EXPECT_GT(flatten_duration, absl::ZeroDuration());

  info.rewriters_details(REWRITE_PIVOT).count = 3;
  info.rewriters_details(REWRITE_PIVOT)
      .timed_value.Accumulate(MakeRecordedTimedValue());
  const absl::Duration pivot_duration =
      std::as_const(info).rewriters_details(REWRITE_PIVOT).elapsed_duration();
  EXPECT_GT(pivot_duration, absl::ZeroDuration());

  info.AccumulateAll(info);

  EXPECT_THAT(AnalyzerRuntimeInfoTestPeer::rewriters_details(info),
              UnorderedElementsAre(Key(REWRITE_FLATTEN), Key(REWRITE_PIVOT)));
  const AnalyzerRuntimeInfo& const_info = info;
  EXPECT_EQ(const_info.rewriters_details(REWRITE_FLATTEN).count, 4);
  EXPECT_EQ(const_info.rewriters_details(REWRITE_FLATTEN).elapsed_duration(),
            2 * flatten_duration);
  EXPECT_EQ(const_info.rewriters_details(REWRITE_PIVOT).count, 6);
  EXPECT_EQ(const_info.rewriters_details(REWRITE_PIVOT).elapsed_duration(),
            2 * pivot_duration);
}

}  // namespace
}  // namespace googlesql

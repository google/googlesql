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

#include "googlesql/resolved_ast/resolved_ast_data_visitor.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "googlesql/base/testing/status_matchers.h"
#include "googlesql/public/analyzer.h"
#include "googlesql/public/analyzer_options.h"
#include "googlesql/public/analyzer_output.h"
#include "googlesql/public/builtin_function_options.h"
#include "googlesql/public/id_string.h"
#include "googlesql/public/simple_catalog.h"
#include "googlesql/public/type.h"
#include "googlesql/public/types/annotation.h"
#include "googlesql/public/value.h"
#include "googlesql/resolved_ast/resolved_ast.h"
#include "googlesql/resolved_ast/resolved_ast_builder.h"
#include "googlesql/resolved_ast/resolved_ast_data_rewrite_visitor.h"
#include "googlesql/resolved_ast/resolved_ast_deep_copy_visitor.h"
#include "googlesql/resolved_ast/resolved_ast_rewrite_visitor.h"
#include "googlesql/resolved_ast/resolved_column.h"
#include "googlesql/resolved_ast/resolved_node.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "absl/status/status.h"
#include "googlesql/base/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/types/span.h"

namespace googlesql {
namespace {

using ::testing::ElementsAre;
using ::absl_testing::StatusIs;

struct SubtreeLiteralStats {
  int total_literals = 0;
  int filter_literals = 0;
};

class LiteralStatsDataVisitor
    : public ResolvedASTDataVisitor<SubtreeLiteralStats> {
 public:
  absl::Status VisitResolvedLiteral(const ResolvedLiteral* node,
                                    SubtreeLiteralStats& data) override {
    ++data.total_literals;
    return DefaultVisit(node, data);
  }

  absl::Status VisitResolvedFilterScan(const ResolvedFilterScan* node,
                                       SubtreeLiteralStats& data) override {
    auto filter_data = std::make_unique<SubtreeLiteralStats>();
    GOOGLESQL_RETURN_IF_ERROR(Visit(node->filter_expr(), *filter_data));
    data.filter_literals += filter_data->total_literals;
    data.total_literals += filter_data->total_literals;
    return Visit(node->input_scan(), data);
  }
};

struct RewriteLiteralData {
  int pre_visit_count = 0;
  int post_visit_count = 0;
  int64_t literal_sum = 0;
};

class AddOneToLiteralsDataRewriter
    : public ResolvedASTDataRewriteVisitor<RewriteLiteralData> {
 protected:
  absl::StatusOr<std::unique_ptr<RewriteLiteralData>> PreVisitResolvedLiteral(
      const ResolvedLiteral& node, RewriteLiteralData& data) override {
    ++data.pre_visit_count;
    return nullptr;
  }

  absl::StatusOr<std::unique_ptr<const ResolvedNode>> PostVisitResolvedLiteral(
      std::unique_ptr<const ResolvedLiteral> node, RewriteLiteralData& data,
      std::unique_ptr<RewriteLiteralData> local_data) override {
    EXPECT_EQ(local_data, nullptr);
    ++data.post_visit_count;
    if (node->value().type()->IsInt64() && !node->value().is_null()) {
      data.literal_sum += node->value().int64_value();
      ResolvedLiteralBuilder builder = ToBuilder(std::move(node));
      builder.set_value(Value::Int64(builder.value().int64_value() + 1));
      return std::move(builder).Build();
    }
    return node;
  }
};

struct ScopedDepthData {
  int depth = 0;
  int max_depth = 0;
  int local_literals = 0;
  int total_literals = 0;
};

// Pushes a new ScopedDepthData layer on every ResolvedFunctionCall, verifying
// nested scopes isolate local_literals while propagating max_depth and
// total_literals up to `data` without any std::stack.
class NestedFunctionCallScopeRewriter
    : public ResolvedASTDataRewriteVisitor<ScopedDepthData> {
 protected:
  absl::StatusOr<std::unique_ptr<ScopedDepthData>> PreVisitResolvedFunctionCall(
      const ResolvedFunctionCall&, ScopedDepthData& data) override {
    auto local_data = std::make_unique<ScopedDepthData>();
    local_data->depth = data.depth + 1;
    local_data->max_depth = local_data->depth;
    return local_data;
  }

  absl::StatusOr<std::unique_ptr<const ResolvedNode>> PostVisitResolvedLiteral(
      std::unique_ptr<const ResolvedLiteral> node, ScopedDepthData& data,
      std::unique_ptr<ScopedDepthData> local_data) override {
    EXPECT_EQ(local_data, nullptr);
    ++data.local_literals;
    ++data.total_literals;
    return node;
  }

  absl::StatusOr<std::unique_ptr<const ResolvedNode>>
  PostVisitResolvedFunctionCall(
      std::unique_ptr<const ResolvedFunctionCall> node, ScopedDepthData& data,
      std::unique_ptr<ScopedDepthData> local_data) override {
    if (local_data == nullptr) {
      return absl::InternalError("expected non-null local_data");
    }
    // At depth 2 (inner `1 + 2`), local_literals is 2; at depth 1 (`(1 + 2) +
    // 3`), local_literals is only 1 (the direct literal `3`), while
    // total_literals is 3.
    if (local_data->depth == 2) {
      EXPECT_EQ(local_data->local_literals, 2);
      EXPECT_EQ(local_data->total_literals, 2);
    } else if (local_data->depth == 1) {
      EXPECT_EQ(local_data->local_literals, 1);
      EXPECT_EQ(local_data->total_literals, 3);
    }
    if (local_data->max_depth > data.max_depth) {
      data.max_depth = local_data->max_depth;
    }
    data.total_literals += local_data->total_literals;
    return node;
  }
};

class ResolvedASTDataVisitorTest : public ::testing::Test {
 protected:
  ResolvedASTDataVisitorTest() : catalog_("Test catalog", nullptr) {}

  void SetUp() override {
    catalog_.AddBuiltinFunctions(
        BuiltinFunctionOptions::AllReleasedFunctions());
    catalog_.AddOwnedTable(std::make_unique<SimpleTable>(
        "campaign", std::vector<SimpleTable::NameAndType>{
                        {"campaign_id", type_factory_.get_string()},
                        {"campaign_name", type_factory_.get_string()},
                    }));
  }

  TypeFactory type_factory_;
  SimpleCatalog catalog_;
  AnalyzerOptions options_;
};

TEST_F(ResolvedASTDataVisitorTest, DataVisitorPassesLocalStateChildToParent) {
  const std::string input_sql =
      "SELECT 1, 2 FROM campaign WHERE campaign_id = 'abc'";
  std::unique_ptr<const AnalyzerOutput> analyzed;
  GOOGLESQL_ASSERT_OK(AnalyzeStatement(input_sql, options_, &catalog_, &type_factory_,
                             &analyzed));

  LiteralStatsDataVisitor visitor;
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(std::unique_ptr<SubtreeLiteralStats> stats,
                       visitor.VisitAll(analyzed->resolved_statement()));
  EXPECT_EQ(stats->total_literals, 3);
  EXPECT_EQ(stats->filter_literals, 1);
}

TEST_F(ResolvedASTDataVisitorTest, DataRewriteVisitorThreadsData) {
  const std::string input_sql = "SELECT 10, 20";
  std::unique_ptr<const AnalyzerOutput> analyzed;
  GOOGLESQL_ASSERT_OK(AnalyzeStatement(input_sql, options_, &catalog_, &type_factory_,
                             &analyzed));

  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<ResolvedNode> deep_copy,
      ResolvedASTDeepCopyVisitor::Copy(analyzed->resolved_statement()));

  AddOneToLiteralsDataRewriter rewriter;
  RewriteLiteralData data;
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<const ResolvedNode> rewritten,
      rewriter.VisitAll<ResolvedNode>(std::move(deep_copy), data));
  EXPECT_EQ(data.pre_visit_count, 2);
  EXPECT_EQ(data.post_visit_count, 2);
  EXPECT_EQ(data.literal_sum, 30);

  LiteralStatsDataVisitor stats_visitor;
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(std::unique_ptr<SubtreeLiteralStats> stats,
                       stats_visitor.VisitAll(rewritten.get()));
  EXPECT_EQ(stats->total_literals, 2);

  RewriteLiteralData sum_after;
  GOOGLESQL_ASSERT_OK(rewriter.VisitAll<ResolvedNode>(std::move(rewritten), sum_after));
  EXPECT_EQ(sum_after.literal_sum, 32);
}

TEST_F(ResolvedASTDataVisitorTest, DataRewriteVisitorScopedLayers) {
  const std::string input_sql = "SELECT (1 + 2) + 3";
  std::unique_ptr<const AnalyzerOutput> analyzed;
  GOOGLESQL_ASSERT_OK(AnalyzeStatement(input_sql, options_, &catalog_, &type_factory_,
                             &analyzed));

  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<ResolvedNode> deep_copy,
      ResolvedASTDeepCopyVisitor::Copy(analyzed->resolved_statement()));

  NestedFunctionCallScopeRewriter rewriter;
  ScopedDepthData root_data;
  GOOGLESQL_ASSERT_OK(rewriter.VisitAll<ResolvedNode>(std::move(deep_copy), root_data));
  EXPECT_EQ(root_data.depth, 0);
  EXPECT_EQ(root_data.max_depth, 2);
  EXPECT_EQ(root_data.local_literals, 0);
  EXPECT_EQ(root_data.total_literals, 3);
}

struct ScalarVisitStats {
  int columns_visited = 0;
  int types_visited = 0;
  int string_types_visited = 0;
};

class ScalarDataVisitor : public ResolvedASTDataVisitor<ScalarVisitStats> {
 public:
  absl::Status VisitResolvedColumn(const ResolvedColumn&,
                                   ScalarVisitStats& data) override {
    ++data.columns_visited;
    return absl::OkStatus();
  }

  absl::Status VisitType(const Type* type, ScalarVisitStats& data) override {
    ++data.types_visited;
    if (type != nullptr && type->IsString()) {
      ++data.string_types_visited;
    }
    return absl::OkStatus();
  }
};

TEST_F(ResolvedASTDataVisitorTest,
       DataVisitorVisitsColumnsAndTypesWithCallerData) {
  const std::string input_sql =
      "SELECT campaign_id FROM campaign WHERE campaign_id = 'abc'";
  std::unique_ptr<const AnalyzerOutput> analyzed;
  GOOGLESQL_ASSERT_OK(AnalyzeStatement(input_sql, options_, &catalog_, &type_factory_,
                             &analyzed));

  ScalarDataVisitor visitor;
  ScalarVisitStats stats;
  stats.columns_visited = 10;
  GOOGLESQL_ASSERT_OK(visitor.VisitAll(analyzed->resolved_statement(), stats));
  EXPECT_GT(stats.columns_visited, 10);
  EXPECT_GT(stats.types_visited, 0);
  EXPECT_GT(stats.string_types_visited, 0);
}

class FailingDataVisitor : public ResolvedASTDataVisitor<SubtreeLiteralStats> {
 public:
  absl::Status VisitResolvedLiteral(const ResolvedLiteral*,
                                    SubtreeLiteralStats&) override {
    return absl::FailedPreconditionError("literal visit failed");
  }
};

TEST_F(ResolvedASTDataVisitorTest, DataVisitorPropagatesErrors) {
  const std::string input_sql = "SELECT 1";
  std::unique_ptr<const AnalyzerOutput> analyzed;
  GOOGLESQL_ASSERT_OK(AnalyzeStatement(input_sql, options_, &catalog_, &type_factory_,
                             &analyzed));

  FailingDataVisitor visitor;
  EXPECT_THAT(
      visitor.VisitAll(analyzed->resolved_statement()),
      StatusIs(absl::StatusCode::kFailedPrecondition, "literal visit failed"));

  SubtreeLiteralStats stats;
  EXPECT_THAT(
      visitor.VisitAll(analyzed->resolved_statement(), stats),
      StatusIs(absl::StatusCode::kFailedPrecondition, "literal visit failed"));
}

TEST_F(ResolvedASTDataVisitorTest, DataRewriteVisitorSingleArgVisitAll) {
  const std::string input_sql = "SELECT 10, 20";
  std::unique_ptr<const AnalyzerOutput> analyzed;
  GOOGLESQL_ASSERT_OK(AnalyzeStatement(input_sql, options_, &catalog_, &type_factory_,
                             &analyzed));

  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<ResolvedNode> deep_copy,
      ResolvedASTDeepCopyVisitor::Copy(analyzed->resolved_statement()));

  AddOneToLiteralsDataRewriter rewriter;
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(std::unique_ptr<const ResolvedNode> rewritten,
                       rewriter.VisitAll<ResolvedNode>(std::move(deep_copy)));

  RewriteLiteralData sum_after;
  GOOGLESQL_ASSERT_OK(rewriter.VisitAll<ResolvedNode>(std::move(rewritten), sum_after));
  EXPECT_EQ(sum_after.literal_sum, 32);
}

struct ColumnAndTypeScopeData {
  bool in_function_call = false;
  int root_pre_columns = 0;
  int root_post_columns = 0;
  int scoped_pre_columns = 0;
  int scoped_post_columns = 0;
  int root_pre_types = 0;
  int root_post_types = 0;
  int scoped_pre_types = 0;
  int scoped_post_types = 0;
};

class ScopedColumnAndTypeDataRewriter
    : public ResolvedASTDataRewriteVisitor<ColumnAndTypeScopeData> {
 protected:
  absl::StatusOr<std::unique_ptr<ColumnAndTypeScopeData>>
  PreVisitResolvedFunctionCall(const ResolvedFunctionCall&,
                               ColumnAndTypeScopeData&) override {
    auto local = std::make_unique<ColumnAndTypeScopeData>();
    local->in_function_call = true;
    return local;
  }

  absl::StatusOr<std::unique_ptr<const ResolvedNode>>
  PostVisitResolvedFunctionCall(
      std::unique_ptr<const ResolvedFunctionCall> node,
      ColumnAndTypeScopeData& data,
      std::unique_ptr<ColumnAndTypeScopeData> local_data) override {
    if (local_data == nullptr) {
      return absl::InternalError("expected non-null local_data");
    }
    data.scoped_pre_columns += local_data->scoped_pre_columns;
    data.scoped_post_columns += local_data->scoped_post_columns;
    data.scoped_pre_types += local_data->scoped_pre_types;
    data.scoped_post_types += local_data->scoped_post_types;
    return node;
  }

 private:
  absl::Status PreVisitResolvedColumn(const ResolvedColumn&,
                                      ColumnAndTypeScopeData& data) override {
    if (data.in_function_call) {
      ++data.scoped_pre_columns;
    } else {
      ++data.root_pre_columns;
    }
    return absl::OkStatus();
  }

  absl::StatusOr<ResolvedColumn> PostVisitResolvedColumn(
      const ResolvedColumn& column, ColumnAndTypeScopeData& data) override {
    if (data.in_function_call) {
      ++data.scoped_post_columns;
    } else {
      ++data.root_post_columns;
    }
    return column;
  }

  absl::Status PreVisitAnnotatedType(const Type*,
                                     std::optional<const AnnotationMap*>,
                                     ColumnAndTypeScopeData& data) override {
    if (data.in_function_call) {
      ++data.scoped_pre_types;
    } else {
      ++data.root_pre_types;
    }
    return absl::OkStatus();
  }

  absl::StatusOr<AnnotatedType> PostVisitAnnotatedType(
      const Type* type, std::optional<const AnnotationMap*> annotation_map,
      ColumnAndTypeScopeData& data) override {
    if (data.in_function_call) {
      ++data.scoped_post_types;
    } else {
      ++data.root_post_types;
    }
    return AnnotatedType(type, annotation_map.value_or(nullptr));
  }
};

TEST_F(ResolvedASTDataVisitorTest,
       DataRewriteVisitorThreadsScopedDataToColumnAndTypeHooks) {
  const std::string input_sql =
      "SELECT 1, CONCAT(campaign_id, 'x') FROM campaign";
  std::unique_ptr<const AnalyzerOutput> analyzed;
  GOOGLESQL_ASSERT_OK(AnalyzeStatement(input_sql, options_, &catalog_, &type_factory_,
                             &analyzed));

  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<ResolvedNode> deep_copy,
      ResolvedASTDeepCopyVisitor::Copy(analyzed->resolved_statement()));

  ScopedColumnAndTypeDataRewriter rewriter;
  ColumnAndTypeScopeData stats;
  GOOGLESQL_ASSERT_OK(rewriter.VisitAll<ResolvedNode>(std::move(deep_copy), stats));
  EXPECT_GT(stats.root_pre_columns, 0);
  EXPECT_EQ(stats.root_post_columns, stats.root_pre_columns);
  EXPECT_GT(stats.scoped_pre_columns, 0);
  EXPECT_EQ(stats.scoped_post_columns, stats.scoped_pre_columns);
  EXPECT_GT(stats.root_pre_types, 0);
  EXPECT_EQ(stats.root_post_types, stats.root_pre_types);
  EXPECT_GT(stats.scoped_pre_types, 0);
  EXPECT_EQ(stats.scoped_post_types, stats.scoped_pre_types);
}

class ConditionalErrorDataRewriter
    : public ResolvedASTDataRewriteVisitor<ScopedDepthData> {
 public:
  void set_fail_on_pre_visit_literal(bool fail) {
    fail_on_pre_visit_literal_ = fail;
  }
  void set_fail_on_post_visit_function_call(bool fail) {
    fail_on_post_visit_function_call_ = fail;
  }

 protected:
  absl::StatusOr<std::unique_ptr<ScopedDepthData>> PreVisitResolvedFunctionCall(
      const ResolvedFunctionCall&, ScopedDepthData& data) override {
    auto local_data = std::make_unique<ScopedDepthData>();
    local_data->depth = data.depth + 1;
    local_data->max_depth = local_data->depth;
    return local_data;
  }

  absl::StatusOr<std::unique_ptr<ScopedDepthData>> PreVisitResolvedLiteral(
      const ResolvedLiteral&, ScopedDepthData&) override {
    if (fail_on_pre_visit_literal_) {
      return absl::CancelledError("pre visit error");
    }
    return nullptr;
  }

  absl::StatusOr<std::unique_ptr<const ResolvedNode>>
  PostVisitResolvedFunctionCall(
      std::unique_ptr<const ResolvedFunctionCall> node, ScopedDepthData& data,
      std::unique_ptr<ScopedDepthData> local_data) override {
    if (fail_on_post_visit_function_call_) {
      return absl::CancelledError("post visit error");
    }
    if (local_data == nullptr) {
      return absl::InternalError("expected non-null local_data");
    }
    if (local_data->max_depth > data.max_depth) {
      data.max_depth = local_data->max_depth;
    }
    return node;
  }

 private:
  bool fail_on_pre_visit_literal_ = false;
  bool fail_on_post_visit_function_call_ = false;
};

TEST_F(ResolvedASTDataVisitorTest,
       DataRewriteVisitorPropagatesErrorsAndRestoresCurrentData) {
  const std::string input_sql = "SELECT 1 + 2";
  std::unique_ptr<const AnalyzerOutput> analyzed;
  GOOGLESQL_ASSERT_OK(AnalyzeStatement(input_sql, options_, &catalog_, &type_factory_,
                             &analyzed));

  ConditionalErrorDataRewriter rewriter;

  // Fail during PreVisit inside a pushed ResolvedFunctionCall layer.
  rewriter.set_fail_on_pre_visit_literal(true);
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<ResolvedNode> copy1,
      ResolvedASTDeepCopyVisitor::Copy(analyzed->resolved_statement()));
  ScopedDepthData data1;
  EXPECT_THAT(rewriter.VisitAll<ResolvedNode>(std::move(copy1), data1),
              StatusIs(absl::StatusCode::kCancelled, "pre visit error"));

  // Reuse the same visitor and fail during PostVisit of the pushed layer.
  rewriter.set_fail_on_pre_visit_literal(false);
  rewriter.set_fail_on_post_visit_function_call(true);
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<ResolvedNode> copy2,
      ResolvedASTDeepCopyVisitor::Copy(analyzed->resolved_statement()));
  ScopedDepthData data2;
  EXPECT_THAT(rewriter.VisitAll<ResolvedNode>(std::move(copy2), data2),
              StatusIs(absl::StatusCode::kCancelled, "post visit error"));

  // Reuse the same visitor without errors; current_data_ must be restored so
  // root depth starts at 0 and max_depth is 1.
  rewriter.set_fail_on_post_visit_function_call(false);
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<ResolvedNode> copy3,
      ResolvedASTDeepCopyVisitor::Copy(analyzed->resolved_statement()));
  ScopedDepthData data3;
  GOOGLESQL_ASSERT_OK(rewriter.VisitAll<ResolvedNode>(std::move(copy3), data3));
  EXPECT_EQ(data3.depth, 0);
  EXPECT_EQ(data3.max_depth, 1);
}

struct CorrelationScopeState {
  int depth = 0;
  int max_depth = 0;
  int outer_literals = 0;
  int inner_literals = 0;
  int exit_calls = 0;
};

class CorrelationScopeDataVisitor
    : public ResolvedASTDataVisitor<CorrelationScopeState> {
 public:
  void set_fail_in_inner_literal(bool fail) { fail_in_inner_literal_ = fail; }

  absl::StatusOr<std::unique_ptr<CorrelationScopeState>> EnterCorrelationScope(
      absl::Span<const std::unique_ptr<const ResolvedColumnRef>> parameter_list,
      CorrelationScopeState& data) override {
    enter_param_count_ += parameter_list.size();
    auto local_data = std::make_unique<CorrelationScopeState>();
    local_data->depth = data.depth + 1;
    local_data->max_depth = local_data->depth;
    return local_data;
  }

  absl::Status ExitCorrelationScope(
      absl::Span<const std::unique_ptr<const ResolvedColumnRef>>,
      CorrelationScopeState& data,
      std::unique_ptr<CorrelationScopeState> local_data) override {
    if (local_data == nullptr) {
      return absl::InternalError("expected non-null local_data");
    }
    if (local_data->max_depth > data.max_depth) {
      data.max_depth = local_data->max_depth;
    }
    data.inner_literals += local_data->inner_literals;
    data.exit_calls += local_data->exit_calls + 1;
    return absl::OkStatus();
  }

  absl::Status VisitResolvedLiteral(const ResolvedLiteral* node,
                                    CorrelationScopeState& data) override {
    if (data.depth > 0 && fail_in_inner_literal_) {
      return absl::CancelledError("inner literal error");
    }
    if (data.depth == 0) {
      ++data.outer_literals;
    } else {
      ++data.inner_literals;
    }
    return DefaultVisit(node, data);
  }

  int enter_param_count() const { return enter_param_count_; }

 private:
  bool fail_in_inner_literal_ = false;
  int enter_param_count_ = 0;
};

class CorrelationScopeDataRewriter
    : public ResolvedASTDataRewriteVisitor<CorrelationScopeState> {
 public:
  void set_fail_in_inner_literal(bool fail) { fail_in_inner_literal_ = fail; }

 protected:
  absl::StatusOr<std::unique_ptr<CorrelationScopeState>> EnterCorrelationScope(
      absl::Span<const std::unique_ptr<const ResolvedColumnRef>>,
      CorrelationScopeState& data) override {
    auto local_data = std::make_unique<CorrelationScopeState>();
    local_data->depth = data.depth + 1;
    local_data->max_depth = local_data->depth;
    return local_data;
  }

  absl::Status ExitCorrelationScope(
      std::vector<std::unique_ptr<const ResolvedColumnRef>>&,
      CorrelationScopeState& data,
      std::unique_ptr<CorrelationScopeState> local_data) override {
    if (local_data == nullptr) {
      return absl::InternalError("expected non-null local_data");
    }
    if (local_data->max_depth > data.max_depth) {
      data.max_depth = local_data->max_depth;
    }
    data.inner_literals += local_data->inner_literals;
    data.exit_calls += local_data->exit_calls + 1;
    return absl::OkStatus();
  }

  absl::StatusOr<std::unique_ptr<const ResolvedNode>> PostVisitResolvedLiteral(
      std::unique_ptr<const ResolvedLiteral> node, CorrelationScopeState& data,
      std::unique_ptr<CorrelationScopeState> local_data) override {
    EXPECT_EQ(local_data, nullptr);
    if (data.depth > 0 && fail_in_inner_literal_) {
      return absl::CancelledError("inner literal error");
    }
    if (data.depth == 0) {
      ++data.outer_literals;
    } else {
      ++data.inner_literals;
    }
    return node;
  }

 private:
  bool fail_in_inner_literal_ = false;
};

TEST_F(ResolvedASTDataVisitorTest,
       DataVisitorCorrelationScopePushesAndPopsLayers) {
  // Literal `1` is in `in_expr` (depth 0); `2` is inside the subquery
  // (depth 1); `3` is inside the nested scalar subquery (depth 2).
  const std::string input_sql = "SELECT 1 IN (SELECT 2 + (SELECT 3))";
  std::unique_ptr<const AnalyzerOutput> analyzed;
  GOOGLESQL_ASSERT_OK(AnalyzeStatement(input_sql, options_, &catalog_, &type_factory_,
                             &analyzed));

  CorrelationScopeDataVisitor visitor;
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(std::unique_ptr<CorrelationScopeState> state,
                       visitor.VisitAll(analyzed->resolved_statement()));
  EXPECT_EQ(state->depth, 0);
  EXPECT_EQ(state->max_depth, 2);
  EXPECT_EQ(state->outer_literals, 1);
  EXPECT_EQ(state->inner_literals, 2);
  EXPECT_EQ(state->exit_calls, 2);
}

TEST_F(ResolvedASTDataVisitorTest,
       DataRewriteVisitorCorrelationScopePushesAndPopsLayers) {
  const std::string input_sql = "SELECT 1 IN (SELECT 2 + (SELECT 3))";
  std::unique_ptr<const AnalyzerOutput> analyzed;
  GOOGLESQL_ASSERT_OK(AnalyzeStatement(input_sql, options_, &catalog_, &type_factory_,
                             &analyzed));

  CorrelationScopeDataRewriter rewriter;
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<ResolvedNode> copy1,
      ResolvedASTDeepCopyVisitor::Copy(analyzed->resolved_statement()));
  CorrelationScopeState state;
  GOOGLESQL_ASSERT_OK(rewriter.VisitAll<ResolvedNode>(std::move(copy1), state));
  EXPECT_EQ(state.depth, 0);
  EXPECT_EQ(state.max_depth, 2);
  EXPECT_EQ(state.outer_literals, 1);
  EXPECT_EQ(state.inner_literals, 2);
  EXPECT_EQ(state.exit_calls, 2);

  // Error inside correlation scope skips ExitCorrelationScope and restores
  // current_data_ for subsequent runs.
  rewriter.set_fail_in_inner_literal(true);
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<ResolvedNode> copy2,
      ResolvedASTDeepCopyVisitor::Copy(analyzed->resolved_statement()));
  CorrelationScopeState failed_state;
  EXPECT_THAT(rewriter.VisitAll<ResolvedNode>(std::move(copy2), failed_state),
              StatusIs(absl::StatusCode::kCancelled, "inner literal error"));
  EXPECT_EQ(failed_state.exit_calls, 0);

  rewriter.set_fail_in_inner_literal(false);
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<ResolvedNode> copy3,
      ResolvedASTDeepCopyVisitor::Copy(analyzed->resolved_statement()));
  CorrelationScopeState recovered_state;
  GOOGLESQL_ASSERT_OK(rewriter.VisitAll<ResolvedNode>(std::move(copy3), recovered_state));
  EXPECT_EQ(recovered_state.depth, 0);
  EXPECT_EQ(recovered_state.max_depth, 2);
  EXPECT_EQ(recovered_state.exit_calls, 2);
}

TEST_F(ResolvedASTDataVisitorTest,
       DataVisitorLateralJoinCorrelationScopeLeavesFieldsUntracked) {
  const ResolvedColumn col1(1, IdString::MakeGlobal("t"),
                            IdString::MakeGlobal("c1"), types::Int64Type());
  auto make_join = [&](bool is_lateral)
      -> absl::StatusOr<std::unique_ptr<const ResolvedJoinScan>> {
    std::vector<std::unique_ptr<const ResolvedColumnRef>> params;
    if (is_lateral) {
      params.push_back(MakeResolvedColumnRef(types::Int64Type(), col1,
                                             /*is_correlated=*/false));
    }
    return ResolvedJoinScanBuilder()
        .set_join_type(ResolvedJoinScan::INNER)
        .set_left_scan(MakeResolvedFilterScan(
            /*column_list=*/{}, MakeResolvedSingleRowScan(),
            MakeResolvedLiteral(Value::Int64(1))))
        .set_right_scan(MakeResolvedFilterScan(
            /*column_list=*/{}, MakeResolvedSingleRowScan(),
            MakeResolvedLiteral(Value::Int64(2))))
        .set_is_lateral(is_lateral)
        .set_parameter_list(std::move(params))
        .Build();
  };

  GOOGLESQL_ASSERT_OK_AND_ASSIGN(std::unique_ptr<const ResolvedJoinScan> lateral_join,
                       make_join(/*is_lateral=*/true));
  CorrelationScopeDataVisitor lateral_visitor;
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(std::unique_ptr<CorrelationScopeState> lateral_state,
                       lateral_visitor.VisitAll(lateral_join.get()));
  EXPECT_EQ(lateral_state->max_depth, 1);
  EXPECT_EQ(lateral_state->outer_literals, 1);
  EXPECT_EQ(lateral_state->inner_literals, 1);
  EXPECT_EQ(lateral_state->exit_calls, 1);
  EXPECT_EQ(lateral_visitor.enter_param_count(), 1);
  GOOGLESQL_EXPECT_OK(lateral_join->CheckNoFieldsAccessed());

  GOOGLESQL_ASSERT_OK_AND_ASSIGN(std::unique_ptr<const ResolvedJoinScan> non_lateral_join,
                       make_join(/*is_lateral=*/false));
  CorrelationScopeDataVisitor non_lateral_visitor;
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(std::unique_ptr<CorrelationScopeState> non_lateral_state,
                       non_lateral_visitor.VisitAll(non_lateral_join.get()));
  EXPECT_EQ(non_lateral_state->max_depth, 0);
  EXPECT_EQ(non_lateral_state->outer_literals, 2);
  EXPECT_EQ(non_lateral_state->inner_literals, 0);
  EXPECT_EQ(non_lateral_state->exit_calls, 0);
  EXPECT_EQ(non_lateral_visitor.enter_param_count(), 0);
  GOOGLESQL_EXPECT_OK(non_lateral_join->CheckNoFieldsAccessed());
}

TEST_F(ResolvedASTDataVisitorTest,
       DataVisitorErrorInCorrelationScopeSkipsExit) {
  const std::string input_sql = "SELECT 1 IN (SELECT 2)";
  std::unique_ptr<const AnalyzerOutput> analyzed;
  GOOGLESQL_ASSERT_OK(AnalyzeStatement(input_sql, options_, &catalog_, &type_factory_,
                             &analyzed));

  CorrelationScopeDataVisitor visitor;
  visitor.set_fail_in_inner_literal(true);
  CorrelationScopeState state;
  EXPECT_THAT(visitor.VisitAll(analyzed->resolved_statement(), state),
              StatusIs(absl::StatusCode::kCancelled, "inner literal error"));
  EXPECT_EQ(state.exit_calls, 0);
  EXPECT_EQ(visitor.correlation_scope_depth(), 0);
}

TEST_F(ResolvedASTDataVisitorTest, DataVisitorCorrelationScopeDepthAndOptions) {
  struct DepthEvents {
    std::vector<std::string> events;
  };
  class DepthDataVisitor : public ResolvedASTDataVisitor<DepthEvents> {
   public:
    using ResolvedASTDataVisitor<DepthEvents>::ResolvedASTDataVisitor;

    absl::StatusOr<std::unique_ptr<DepthEvents>> EnterCorrelationScope(
        absl::Span<const std::unique_ptr<const ResolvedColumnRef>>,
        DepthEvents& parent_data) override {
      parent_data.events.push_back(
          absl::StrCat("enter:", correlation_scope_depth()));
      return nullptr;
    }

    absl::Status ExitCorrelationScope(
        absl::Span<const std::unique_ptr<const ResolvedColumnRef>>,
        DepthEvents& parent_data, std::unique_ptr<DepthEvents>) override {
      parent_data.events.push_back(
          absl::StrCat("exit:", correlation_scope_depth()));
      return absl::OkStatus();
    }

    absl::Status VisitResolvedLiteral(const ResolvedLiteral* node,
                                      DepthEvents& data) override {
      data.events.push_back(absl::StrCat("lit:", node->value().DebugString(),
                                         "@", correlation_scope_depth()));
      return DefaultVisit(node, data);
    }
  };

  const std::string input_sql = "SELECT 1 IN (SELECT 2 + (SELECT 3))";
  std::unique_ptr<const AnalyzerOutput> analyzed;
  GOOGLESQL_ASSERT_OK(AnalyzeStatement(input_sql, options_, &catalog_, &type_factory_,
                             &analyzed));

  // Default options descend into correlation scopes and track depth accurately.
  DepthDataVisitor default_visitor;
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<DepthEvents> default_events,
      default_visitor.VisitAll(analyzed->resolved_statement()));
  EXPECT_EQ(default_visitor.correlation_scope_depth(), 0);
  EXPECT_THAT(default_events->events,
              ElementsAre("lit:1@0", "enter:1", "lit:2@1", "enter:2", "lit:3@2",
                          "exit:2", "exit:1"));

  // Shallow traversal (`visit_correlation_children = false`) visits outer
  // siblings (`in_expr`) and skips correlation children and hooks.
  DepthDataVisitor shallow_visitor({.visit_correlation_children = false});
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<DepthEvents> shallow_events,
      shallow_visitor.VisitAll(analyzed->resolved_statement()));
  EXPECT_EQ(shallow_visitor.correlation_scope_depth(), 0);
  EXPECT_THAT(shallow_events->events, ElementsAre("lit:1@0"));
}

TEST_F(ResolvedASTDataVisitorTest,
       DataRewriteVisitorExitCorrelationScopeMutatesParameterList) {
  struct ParamScopeState {
    int depth = 0;
    std::vector<int> outer_column_ref_ids;
  };
  class MutatingParamDataRewriter
      : public ResolvedASTDataRewriteVisitor<ParamScopeState> {
   public:
    explicit MutatingParamDataRewriter(ResolvedColumn extra_col)
        : extra_col_(extra_col) {}

   protected:
    absl::StatusOr<std::unique_ptr<ParamScopeState>> EnterCorrelationScope(
        absl::Span<const std::unique_ptr<const ResolvedColumnRef>>,
        ParamScopeState& parent_data) override {
      auto local = std::make_unique<ParamScopeState>();
      local->depth = parent_data.depth + 1;
      return local;
    }

    absl::Status ExitCorrelationScope(
        std::vector<std::unique_ptr<const ResolvedColumnRef>>& parameter_list,
        ParamScopeState&, std::unique_ptr<ParamScopeState>) override {
      parameter_list.push_back(MakeResolvedColumnRef(
          extra_col_.type(), extra_col_, /*is_correlated=*/false));
      return absl::OkStatus();
    }

    absl::StatusOr<std::unique_ptr<const ResolvedNode>>
    PostVisitResolvedColumnRef(std::unique_ptr<const ResolvedColumnRef> node,
                               ParamScopeState& parent_data,
                               std::unique_ptr<ParamScopeState>) override {
      if (parent_data.depth == 0) {
        parent_data.outer_column_ref_ids.push_back(node->column().column_id());
      }
      return node;
    }

   private:
    ResolvedColumn extra_col_;
  };

  const ResolvedColumn col1(1, IdString::MakeGlobal("t"),
                            IdString::MakeGlobal("c1"), types::Int64Type());
  const ResolvedColumn col2(2, IdString::MakeGlobal("t"),
                            IdString::MakeGlobal("c2"), types::Int64Type());
  const ResolvedColumn out1(3, IdString::MakeGlobal("p"),
                            IdString::MakeGlobal("o1"), types::Int64Type());
  const ResolvedColumn out2(4, IdString::MakeGlobal("p"),
                            IdString::MakeGlobal("o2"), types::Int64Type());
  std::vector<std::unique_ptr<const ResolvedComputedColumn>> expr_list;
  expr_list.push_back(MakeResolvedComputedColumn(
      out1, MakeResolvedColumnRef(types::Int64Type(), col1,
                                  /*is_correlated=*/true)));
  expr_list.push_back(MakeResolvedComputedColumn(
      out2, MakeResolvedColumnRef(types::Int64Type(), col2,
                                  /*is_correlated=*/true)));
  std::vector<std::unique_ptr<const ResolvedColumnRef>> params;
  params.push_back(MakeResolvedColumnRef(types::Int64Type(), col1,
                                         /*is_correlated=*/false));
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<const ResolvedJoinScan> join_scan,
      ResolvedJoinScanBuilder()
          .set_join_type(ResolvedJoinScan::INNER)
          .set_left_scan(MakeResolvedSingleRowScan())
          .set_right_scan(MakeResolvedProjectScan(
              /*column_list=*/{out1, out2}, std::move(expr_list),
              MakeResolvedSingleRowScan()))
          .set_is_lateral(true)
          .set_parameter_list(std::move(params))
          .Build());

  MutatingParamDataRewriter rewriter(col2);
  ParamScopeState state;
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<const ResolvedJoinScan> rewritten,
      rewriter.VisitAll<ResolvedJoinScan>(std::move(join_scan), state));
  EXPECT_EQ(rewritten->parameter_list_size(), 2);
  EXPECT_THAT(state.outer_column_ref_ids, ElementsAre(1, 2));
}

TEST_F(ResolvedASTDataVisitorTest,
       DataRewriteVisitorColumnErrorStopsTraversalImmediately) {
  struct StopState {
    int literals_visited = 0;
  };
  class FailingColumnRewriter
      : public ResolvedASTDataRewriteVisitor<StopState> {
   protected:
    absl::Status PreVisitResolvedColumn(const ResolvedColumn&,
                                        StopState&) override {
      return absl::CancelledError("column error");
    }

    absl::StatusOr<std::unique_ptr<const ResolvedNode>>
    PostVisitResolvedLiteral(std::unique_ptr<const ResolvedLiteral> node,
                             StopState& parent_data,
                             std::unique_ptr<StopState>) override {
      ++parent_data.literals_visited;
      return node;
    }
  };

  const ResolvedColumn col(1, IdString::MakeGlobal("t"),
                           IdString::MakeGlobal("c"), types::Int64Type());
  std::unique_ptr<const ResolvedComputedColumn> computed =
      MakeResolvedComputedColumn(col, MakeResolvedLiteral(Value::Int64(42)));

  FailingColumnRewriter rewriter;
  StopState state;
  EXPECT_THAT(
      rewriter.VisitAll<ResolvedComputedColumn>(std::move(computed), state),
      StatusIs(absl::StatusCode::kCancelled, "column error"));
  EXPECT_EQ(state.literals_visited, 0);
}

TEST_F(ResolvedASTDataVisitorTest,
       DataRewriteVisitorPreVisitAndCorrelationScopePushIndependentLayers) {
  struct LayerState {
    std::string tag = "root";
    std::vector<std::string> events;
  };
  class LayeredSubqueryRewriter
      : public ResolvedASTDataRewriteVisitor<LayerState> {
   protected:
    absl::StatusOr<std::unique_ptr<LayerState>> PreVisitResolvedSubqueryExpr(
        const ResolvedSubqueryExpr&, LayerState& parent_data) override {
      parent_data.events.push_back(
          absl::StrCat("pre_subquery:", parent_data.tag));
      auto local = std::make_unique<LayerState>();
      local->tag = "pre_subquery";
      return local;
    }

    absl::StatusOr<std::unique_ptr<LayerState>> EnterCorrelationScope(
        absl::Span<const std::unique_ptr<const ResolvedColumnRef>>,
        LayerState& parent_data) override {
      parent_data.events.push_back(
          absl::StrCat("enter_corr:", parent_data.tag));
      auto local = std::make_unique<LayerState>();
      local->tag = "inner_corr";
      return local;
    }

    absl::Status ExitCorrelationScope(
        std::vector<std::unique_ptr<const ResolvedColumnRef>>&,
        LayerState& parent_data,
        std::unique_ptr<LayerState> local_data) override {
      if (local_data == nullptr) {
        return absl::InternalError("expected non-null local_data");
      }
      parent_data.events.insert(parent_data.events.end(),
                                local_data->events.begin(),
                                local_data->events.end());
      parent_data.events.push_back(
          absl::StrCat("exit_corr:", parent_data.tag, "/", local_data->tag));
      return absl::OkStatus();
    }

    absl::StatusOr<std::unique_ptr<const ResolvedNode>>
    PostVisitResolvedSubqueryExpr(
        std::unique_ptr<const ResolvedSubqueryExpr> node,
        LayerState& parent_data,
        std::unique_ptr<LayerState> local_data) override {
      if (local_data == nullptr) {
        return absl::InternalError("expected non-null local_data");
      }
      parent_data.events.insert(parent_data.events.end(),
                                local_data->events.begin(),
                                local_data->events.end());
      parent_data.events.push_back(absl::StrCat(
          "post_subquery:", parent_data.tag, "/", local_data->tag));
      return node;
    }

    absl::StatusOr<std::unique_ptr<const ResolvedNode>>
    PostVisitResolvedLiteral(std::unique_ptr<const ResolvedLiteral> node,
                             LayerState& parent_data,
                             std::unique_ptr<LayerState>) override {
      parent_data.events.push_back(absl::StrCat(
          "lit:", node->value().DebugString(), "@", parent_data.tag));
      return node;
    }

    absl::StatusOr<std::unique_ptr<const ResolvedNode>>
    PostVisitResolvedColumnRef(std::unique_ptr<const ResolvedColumnRef> node,
                               LayerState& parent_data,
                               std::unique_ptr<LayerState>) override {
      parent_data.events.push_back(absl::StrCat(
          node->is_correlated() ? "corr_ref@" : "param_ref@", parent_data.tag));
      return node;
    }
  };

  const ResolvedColumn col(1, IdString::MakeGlobal("t"),
                           IdString::MakeGlobal("c"), types::Int64Type());
  std::vector<std::unique_ptr<const ResolvedColumnRef>> params;
  params.push_back(MakeResolvedColumnRef(types::Int64Type(), col,
                                         /*is_correlated=*/false));
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<const ResolvedSubqueryExpr> subquery_expr,
      ResolvedSubqueryExprBuilder()
          .set_type(types::BoolType())
          .set_subquery_type(ResolvedSubqueryExpr::IN)
          .set_in_expr(MakeResolvedLiteral(Value::Int64(1)))
          .set_parameter_list(std::move(params))
          .set_subquery(MakeResolvedFilterScan(
              /*column_list=*/{}, MakeResolvedSingleRowScan(),
              MakeResolvedColumnRef(types::Int64Type(), col,
                                    /*is_correlated=*/true)))
          .Build());

  LayeredSubqueryRewriter rewriter;
  LayerState root_state;
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(std::unique_ptr<const ResolvedSubqueryExpr> rewritten,
                       rewriter.VisitAll<ResolvedSubqueryExpr>(
                           std::move(subquery_expr), root_state));
  EXPECT_EQ(rewritten->parameter_list_size(), 1);
  // Outer sibling (`in_expr`) and deferred `parameter_list` observe
  // PreVisit's `local_data` (`pre_subquery`), while the inner `subquery`
  // observes EnterCorrelationScope's `local_data` (`inner_corr`).
  EXPECT_THAT(
      root_state.events,
      ElementsAre("pre_subquery:root", "lit:1@pre_subquery",
                  "enter_corr:pre_subquery", "corr_ref@inner_corr",
                  "exit_corr:pre_subquery/inner_corr", "param_ref@pre_subquery",
                  "post_subquery:root/pre_subquery"));
}

TEST_F(ResolvedASTDataVisitorTest,
       DataRewriteVisitorCorrelationScopeDepthAndPruning) {
  struct DepthLog {
    std::vector<std::string> depths;
  };
  class DepthAndPruneRewriter : public ResolvedASTDataRewriteVisitor<DepthLog> {
   protected:
    absl::StatusOr<std::unique_ptr<DepthLog>> EnterCorrelationScope(
        absl::Span<const std::unique_ptr<const ResolvedColumnRef>>,
        DepthLog& parent_data) override {
      parent_data.depths.push_back(
          absl::StrCat("enter:", correlation_scope_depth()));
      return nullptr;
    }

    absl::Status ExitCorrelationScope(
        std::vector<std::unique_ptr<const ResolvedColumnRef>>&,
        DepthLog& parent_data, std::unique_ptr<DepthLog>) override {
      parent_data.depths.push_back(
          absl::StrCat("exit:", correlation_scope_depth()));
      return absl::OkStatus();
    }

    absl::StatusOr<std::unique_ptr<const ResolvedNode>>
    PostVisitResolvedColumnRef(std::unique_ptr<const ResolvedColumnRef> node,
                               DepthLog& parent_data,
                               std::unique_ptr<DepthLog>) override {
      parent_data.depths.push_back(
          absl::StrCat("ref:", correlation_scope_depth()));
      return node;
    }
  };

  const ResolvedColumn col(1, IdString::MakeGlobal("t"),
                           IdString::MakeGlobal("c"), types::Int64Type());
  auto make_join_with_unused_param =
      [&]() -> absl::StatusOr<std::unique_ptr<const ResolvedJoinScan>> {
    std::vector<std::unique_ptr<const ResolvedColumnRef>> params;
    params.push_back(MakeResolvedColumnRef(types::Int64Type(), col,
                                           /*is_correlated=*/false));
    return ResolvedJoinScanBuilder()
        .set_join_type(ResolvedJoinScan::INNER)
        .set_left_scan(MakeResolvedSingleRowScan())
        .set_right_scan(MakeResolvedSingleRowScan())
        .set_is_lateral(true)
        .set_parameter_list(std::move(params))
        .Build();
  };

  // Unused correlated parameters are automatically pruned, and
  // correlation_scope_depth() reports 1 inside Enter/ExitCorrelationScope and
  // 0 when visiting parameter_list.
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(std::unique_ptr<const ResolvedJoinScan> join,
                       make_join_with_unused_param());
  DepthAndPruneRewriter rewriter;
  DepthLog log;
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<const ResolvedJoinScan> rewritten,
      rewriter.VisitAll<ResolvedJoinScan>(std::move(join), log));
  EXPECT_EQ(rewritten->parameter_list_size(), 0);
  EXPECT_THAT(log.depths, ElementsAre("enter:1", "exit:1", "ref:0"));
}

TEST_F(ResolvedASTDataVisitorTest,
       DataRewriteVisitorCorrelationChildTypeMismatchSkipsExit) {
  auto make_lateral_join =
      [&]() -> absl::StatusOr<std::unique_ptr<const ResolvedJoinScan>> {
    return ResolvedJoinScanBuilder()
        .set_join_type(ResolvedJoinScan::INNER)
        .set_left_scan(MakeResolvedSingleRowScan())
        .set_right_scan(MakeResolvedFilterScan(
            /*column_list=*/{}, MakeResolvedSingleRowScan(),
            MakeResolvedLiteral(Value::Int64(1))))
        .set_is_lateral(true)
        .Build();
  };

  struct ExitTracker {
    int exit_calls = 0;
  };
  class BadChildDataRewriter
      : public ResolvedASTDataRewriteVisitor<ExitTracker> {
   public:
    explicit BadChildDataRewriter(bool return_null)
        : return_null_(return_null) {}

   protected:
    absl::StatusOr<std::unique_ptr<const ResolvedNode>>
    PostVisitResolvedFilterScan(std::unique_ptr<const ResolvedFilterScan>,
                                ExitTracker&,
                                std::unique_ptr<ExitTracker>) override {
      if (return_null_) {
        return std::unique_ptr<const ResolvedNode>(nullptr);
      }
      // Return a ResolvedExpr instead of a ResolvedScan.
      return MakeResolvedLiteral(Value::Int64(99));
    }

    absl::Status ExitCorrelationScope(
        std::vector<std::unique_ptr<const ResolvedColumnRef>>&,
        ExitTracker& parent_data, std::unique_ptr<ExitTracker>) override {
      ++parent_data.exit_calls;
      return absl::OkStatus();
    }

   private:
    bool return_null_;
  };

  for (bool return_null : {true, false}) {
    GOOGLESQL_ASSERT_OK_AND_ASSIGN(std::unique_ptr<const ResolvedJoinScan> join,
                         make_lateral_join());
    BadChildDataRewriter rewriter(return_null);
    ExitTracker tracker;
    EXPECT_THAT(rewriter.VisitAll<ResolvedJoinScan>(std::move(join), tracker),
                StatusIs(absl::StatusCode::kInternal));
    EXPECT_EQ(tracker.exit_calls, 0);
  }

  class BadChildVoidRewriter : public ResolvedASTRewriteVisitor {
   public:
    int exit_calls() const { return exit_calls_; }

   protected:
    absl::StatusOr<std::unique_ptr<const ResolvedNode>>
    PostVisitResolvedFilterScan(
        std::unique_ptr<const ResolvedFilterScan>) override {
      return std::unique_ptr<const ResolvedNode>(nullptr);
    }

    absl::Status ExitCorrelationScope(
        std::vector<std::unique_ptr<const ResolvedColumnRef>>&) override {
      ++exit_calls_;
      return absl::OkStatus();
    }

   private:
    int exit_calls_ = 0;
  };

  GOOGLESQL_ASSERT_OK_AND_ASSIGN(std::unique_ptr<const ResolvedJoinScan> join,
                       make_lateral_join());
  BadChildVoidRewriter void_rewriter;
  EXPECT_THAT(void_rewriter.VisitAll<ResolvedJoinScan>(std::move(join)),
              StatusIs(absl::StatusCode::kInternal));
  EXPECT_EQ(void_rewriter.exit_calls(), 0);
}

}  // namespace
}  // namespace googlesql

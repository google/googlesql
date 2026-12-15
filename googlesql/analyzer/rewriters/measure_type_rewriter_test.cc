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

#include "googlesql/analyzer/rewriters/measure_type_rewriter.h"

#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "googlesql/base/atomic_sequence_num.h"
#include "googlesql/common/measure_analysis_utils.h"
#include "googlesql/public/analyzer.h"
#include "googlesql/public/analyzer_options.h"
#include "googlesql/public/analyzer_output.h"
#include "googlesql/public/analyzer_output_properties.h"
#include "googlesql/public/builtin_function_options.h"
#include "googlesql/public/function.h"
#include "googlesql/public/function_signature.h"
#include "googlesql/public/id_string.h"
#include "googlesql/public/language_options.h"
#include "googlesql/public/options.pb.h"
#include "googlesql/public/rewriter_interface.h"
#include "googlesql/public/simple_catalog.h"
#include "googlesql/public/table_valued_function.h"
#include "googlesql/public/types/row_type.h"
#include "googlesql/public/types/type.h"
#include "googlesql/public/types/type_factory.h"
#include "googlesql/resolved_ast/resolved_ast.h"
#include "googlesql/resolved_ast/resolved_ast_deep_copy_visitor.h"
#include "googlesql/resolved_ast/resolved_column.h"
#include "googlesql/resolved_ast/resolved_node.h"
#include "googlesql/resolved_ast/validator.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "googlesql/base/check.h"
#include "absl/status/status.h"
#include "googlesql/base/status_macros.h"
#include "googlesql/base/testing/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/string_view.h"

namespace googlesql {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::StatusIs;
using ::testing::AllOf;
using ::testing::Contains;
using ::testing::Each;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::IsNull;
using ::testing::Not;
using ::testing::Property;
using ::testing::SizeIs;

template <typename NodeT>
std::vector<const NodeT*> CollectNodes(const ResolvedNode& root) {
  std::vector<const ResolvedNode*> nodes;
  root.GetDescendantsSatisfying(&ResolvedNode::Is<NodeT>, &nodes);
  std::vector<const NodeT*> typed_nodes;
  typed_nodes.reserve(nodes.size());
  for (const ResolvedNode* node : nodes) {
    typed_nodes.push_back(node->GetAs<NodeT>());
  }
  return typed_nodes;
}

std::vector<const ResolvedAggregateFunctionCall*> CollectAggregateCalls(
    const ResolvedNode& root) {
  return CollectNodes<ResolvedAggregateFunctionCall>(root);
}

std::vector<std::string> CollectReferencedComputedColumnDebugStrings(
    const ResolvedNode& root, const ResolvedNode& referencing_subtree) {
  std::vector<const ResolvedColumnRef*> refs =
      CollectNodes<ResolvedColumnRef>(referencing_subtree);
  std::vector<std::string> exprs;
  for (const ResolvedComputedColumn* col :
       CollectNodes<ResolvedComputedColumn>(root)) {
    for (const ResolvedColumnRef* ref : refs) {
      if (col->column() == ref->column()) {
        exprs.push_back(col->expr()->DebugString());
        break;
      }
    }
  }
  return exprs;
}

LanguageOptions MakeBaseMeasureLanguageOptions() {
  LanguageOptions language_options;
  language_options.EnableLanguageFeature(FEATURE_ENABLE_MEASURES);
  language_options.EnableLanguageFeature(FEATURE_MULTILEVEL_AGGREGATION);
  language_options.EnableLanguageFeature(FEATURE_GROUP_BY_STRUCT);
  return language_options;
}

class MeasureRewriterTestContext {
 public:
  MeasureRewriterTestContext()
      : catalog_("measure_rewriter_test_catalog", &type_factory_),
        id_string_pool_(std::make_shared<IdStringPool>()) {
    LanguageOptions analysis_language_options =
        MakeBaseMeasureLanguageOptions();
    analysis_language_options.EnableLanguageFeature(
        FEATURE_AGGREGATE_FILTERING);
    analysis_language_options.EnableLanguageFeature(FEATURE_MEASURE_FILTER);
    analysis_language_options.EnableLanguageFeature(FEATURE_MEASURES_IN_STRUCT);
    analysis_language_options.EnableLanguageFeature(FEATURE_ROW_TYPE);
    analysis_language_options.EnableLanguageFeature(
        FEATURE_TABLE_VALUED_FUNCTIONS);
    analysis_language_options.EnableLanguageFeature(FEATURE_WITH_EXPRESSION);

    catalog_.AddBuiltinFunctions(
        BuiltinFunctionOptions(analysis_language_options));

    auto table = std::make_unique<SimpleTable>(
        "T", std::vector<SimpleTable::NameAndType>{
                 {"key", type_factory_.get_int64()},
                 {"value", type_factory_.get_int64()}});
    GOOGLESQL_CHECK_OK(table->SetRowIdentityColumns({0}));

    AnalyzerOptions measure_options(analysis_language_options);
    absl::StatusOr<std::vector<std::unique_ptr<const AnalyzerOutput>>>
        measure_outputs = AddMeasureColumnsToTable(
            *table,
            {MeasureColumnDef{.name = "sum_value", .expression = "SUM(value)"},
             MeasureColumnDef{.name = "literal_one", .expression = "1"}},
            type_factory_, catalog_, std::move(measure_options));
    GOOGLESQL_CHECK_OK(measure_outputs);
    measure_analyzer_outputs_ = *std::move(measure_outputs);

    const SimpleTable* table_ptr = table.get();
    catalog_.AddOwnedTable(std::move(table));

    const RowType* row_type = nullptr;
    GOOGLESQL_CHECK_OK(
        type_factory_.MakeRowType(table_ptr, table_ptr->FullName(), &row_type));
    TVFRelation tvf_schema({TVFSchemaColumn("key", type_factory_.get_int64()),
                            TVFSchemaColumn("row_col", row_type)});
    FunctionSignature tvf_sig(
        FunctionArgumentType::RelationWithSchema(
            tvf_schema, /*extra_relation_input_columns_allowed=*/false),
        FunctionArgumentTypeList{}, /*context_id=*/-1);
    catalog_.AddOwnedTableValuedFunction(std::make_unique<FixedOutputSchemaTVF>(
        std::vector<std::string>{"tvf_row"},
        std::vector<FunctionSignature>{tvf_sig}, tvf_schema));
  }

  // Analyzes `sql` with measure filtering enabled and `REWRITE_MEASURE_TYPE`
  // disabled, invokes `GetMeasureTypeRewriter()->Rewrite()` using
  // `rewrite_language_options`, and validates the rewritten statement with
  // `Validator(rewrite_language_options)`.
  absl::StatusOr<std::unique_ptr<const ResolvedNode>> AnalyzeAndRewrite(
      absl::string_view sql, const LanguageOptions& rewrite_language_options) {
    LanguageOptions analysis_language_options =
        MakeBaseMeasureLanguageOptions();
    analysis_language_options.EnableLanguageFeature(
        FEATURE_AGGREGATE_FILTERING);
    analysis_language_options.EnableLanguageFeature(FEATURE_MEASURE_FILTER);
    analysis_language_options.EnableLanguageFeature(FEATURE_MEASURES_IN_STRUCT);
    analysis_language_options.EnableLanguageFeature(FEATURE_ROW_TYPE);
    analysis_language_options.EnableLanguageFeature(
        FEATURE_TABLE_VALUED_FUNCTIONS);
    analysis_language_options.EnableLanguageFeature(FEATURE_WITH_EXPRESSION);

    AnalyzerOptions analysis_options(analysis_language_options);
    analysis_options.set_enabled_rewrites({});
    analysis_options.set_id_string_pool(id_string_pool_);
    analysis_options.set_column_id_sequence_number(&sequence_number_);

    std::unique_ptr<const AnalyzerOutput> analysis_output;
    GOOGLESQL_RETURN_IF_ERROR(AnalyzeStatement(sql, analysis_options, &catalog_,
                                     &type_factory_, &analysis_output));

    GOOGLESQL_ASSIGN_OR_RETURN(std::unique_ptr<const ResolvedNode> resolved_stmt_copy,
                     ResolvedASTDeepCopyVisitor::Copy(
                         analysis_output->resolved_statement()));
    analysis_outputs_.push_back(std::move(analysis_output));

    AnalyzerOptions rewrite_options(rewrite_language_options);
    rewrite_options.set_id_string_pool(id_string_pool_);
    rewrite_options.set_column_id_sequence_number(&sequence_number_);
    AnalyzerOutputProperties output_properties;

    GOOGLESQL_ASSIGN_OR_RETURN(std::unique_ptr<const ResolvedNode> rewritten,
                     GetMeasureTypeRewriter()->Rewrite(
                         rewrite_options, std::move(resolved_stmt_copy),
                         catalog_, type_factory_, output_properties));
    if (!rewritten->Is<ResolvedStatement>()) {
      return absl::InternalError(
          "Expected measure type rewriter to return a ResolvedStatement");
    }
    Validator validator(rewrite_language_options);
    GOOGLESQL_RETURN_IF_ERROR(validator.ValidateResolvedStatement(
        rewritten->GetAs<ResolvedStatement>()));
    return rewritten;
  }

 private:
  TypeFactory type_factory_;
  SimpleCatalog catalog_;
  std::shared_ptr<IdStringPool> id_string_pool_;
  googlesql_base::SequenceNumber sequence_number_;
  std::vector<std::unique_ptr<const AnalyzerOutput>> measure_analyzer_outputs_;
  std::vector<std::unique_ptr<const AnalyzerOutput>> analysis_outputs_;
};

TEST(MeasureTypeRewriterTest,
     AggWithoutWhereSucceedsWhenMeasureFilterEnabledWithoutAggregateFiltering) {
  MeasureRewriterTestContext context;
  LanguageOptions rewrite_language_options = MakeBaseMeasureLanguageOptions();
  rewrite_language_options.EnableLanguageFeature(FEATURE_MEASURE_FILTER);

  absl::StatusOr<std::unique_ptr<const ResolvedNode>> rewritten =
      context.AnalyzeAndRewrite("SELECT AGG(sum_value) FROM T",
                                rewrite_language_options);
  ASSERT_THAT(rewritten, IsOk());
  std::vector<const ResolvedAggregateFunctionCall*> agg_calls =
      CollectAggregateCalls(**rewritten);
  EXPECT_THAT(agg_calls, Not(IsEmpty()));
  EXPECT_THAT(
      agg_calls,
      Each(Property(&ResolvedAggregateFunctionCall::where_expr, IsNull())));
}

TEST(MeasureTypeRewriterTest,
     MeasureFilterRequiresAggregateFilteringWithWhere) {
  MeasureRewriterTestContext context;
  LanguageOptions rewrite_language_options = MakeBaseMeasureLanguageOptions();
  rewrite_language_options.EnableLanguageFeature(FEATURE_MEASURE_FILTER);

  EXPECT_THAT(
      context.AnalyzeAndRewrite("SELECT AGG(sum_value WHERE key != 0) FROM T",
                                rewrite_language_options),
      StatusIs(absl::StatusCode::kUnimplemented,
               HasSubstr("FEATURE_AGGREGATE_FILTERING")));
}

TEST(MeasureTypeRewriterTest,
     AggWithWhereOnLiteralMeasureRejectedWhenAggregateFilteringDisabled) {
  MeasureRewriterTestContext context;
  LanguageOptions rewrite_language_options = MakeBaseMeasureLanguageOptions();
  rewrite_language_options.EnableLanguageFeature(FEATURE_MEASURE_FILTER);

  EXPECT_THAT(
      context.AnalyzeAndRewrite("SELECT AGG(literal_one WHERE key != 0) FROM T",
                                rewrite_language_options),
      StatusIs(absl::StatusCode::kUnimplemented,
               HasSubstr("FEATURE_AGGREGATE_FILTERING")));
}

TEST(MeasureTypeRewriterTest, AggWithWhereRejectedWhenMeasureFilterDisabled) {
  MeasureRewriterTestContext context;
  LanguageOptions rewrite_language_options = MakeBaseMeasureLanguageOptions();
  rewrite_language_options.EnableLanguageFeature(FEATURE_AGGREGATE_FILTERING);

  EXPECT_THAT(
      context.AnalyzeAndRewrite("SELECT AGG(sum_value WHERE key != 0) FROM T",
                                rewrite_language_options),
      StatusIs(absl::StatusCode::kUnimplemented,
               HasSubstr("FEATURE_MEASURE_FILTER")));
}

TEST(MeasureTypeRewriterTest,
     AggWithWhereOnLiteralMeasureRejectedWhenMeasureFilterDisabled) {
  MeasureRewriterTestContext context;
  LanguageOptions rewrite_language_options = MakeBaseMeasureLanguageOptions();
  rewrite_language_options.EnableLanguageFeature(FEATURE_AGGREGATE_FILTERING);

  EXPECT_THAT(
      context.AnalyzeAndRewrite("SELECT AGG(literal_one WHERE key != 0) FROM T",
                                rewrite_language_options),
      StatusIs(absl::StatusCode::kUnimplemented,
               HasSubstr("FEATURE_MEASURE_FILTER")));
}

TEST(MeasureTypeRewriterTest,
     AggWithWhereSucceedsWhenMeasureFilterAndAggregateFilteringEnabled) {
  MeasureRewriterTestContext context;
  LanguageOptions rewrite_language_options = MakeBaseMeasureLanguageOptions();
  rewrite_language_options.EnableLanguageFeature(FEATURE_AGGREGATE_FILTERING);
  rewrite_language_options.EnableLanguageFeature(FEATURE_MEASURE_FILTER);

  absl::StatusOr<std::unique_ptr<const ResolvedNode>> rewritten =
      context.AnalyzeAndRewrite("SELECT AGG(sum_value WHERE key != 0) FROM T",
                                rewrite_language_options);
  ASSERT_THAT(rewritten, IsOk());
  std::vector<const ResolvedAggregateFunctionCall*> agg_calls =
      CollectAggregateCalls(**rewritten);
  std::vector<const ResolvedAggregateFunctionCall*> filtered_calls;
  for (const ResolvedAggregateFunctionCall* call : agg_calls) {
    if (call->where_expr() != nullptr) {
      filtered_calls.push_back(call);
    }
  }
  ASSERT_THAT(filtered_calls, SizeIs(1));
  EXPECT_THAT(filtered_calls[0]->group_by_aggregate_list(), Not(IsEmpty()));
  EXPECT_THAT(filtered_calls[0]->where_expr()->DebugString(),
              AllOf(HasSubstr("GoogleSQL:$and"), HasSubstr("GoogleSQL:$not"),
                    HasSubstr("GoogleSQL:$is_null")));
  EXPECT_THAT(CollectReferencedComputedColumnDebugStrings(
                  **rewritten, *filtered_calls[0]->where_expr()),
              Contains(HasSubstr("GoogleSQL:$not_equal")).Times(1));
}

TEST(MeasureTypeRewriterTest,
     AggWithoutWhereSucceedsWhenFilteringFeaturesDisabled) {
  MeasureRewriterTestContext context;
  LanguageOptions rewrite_language_options = MakeBaseMeasureLanguageOptions();

  absl::StatusOr<std::unique_ptr<const ResolvedNode>> rewritten =
      context.AnalyzeAndRewrite("SELECT AGG(sum_value) FROM T",
                                rewrite_language_options);
  ASSERT_THAT(rewritten, IsOk());
  std::vector<const ResolvedAggregateFunctionCall*> agg_calls =
      CollectAggregateCalls(**rewritten);
  EXPECT_THAT(agg_calls, Not(IsEmpty()));
  EXPECT_THAT(
      agg_calls,
      Each(Property(&ResolvedAggregateFunctionCall::where_expr, IsNull())));
}

// TODO: Support nested AGG calls or reject them cleanly instead
// of hitting a GOOGLESQL_RET_CHECK.
TEST(MeasureTypeRewriterTest, NestedAggInWhereFailsWithRetCheck) {
  MeasureRewriterTestContext context;
  LanguageOptions rewrite_language_options = MakeBaseMeasureLanguageOptions();
  rewrite_language_options.EnableLanguageFeature(FEATURE_AGGREGATE_FILTERING);
  rewrite_language_options.EnableLanguageFeature(FEATURE_MEASURE_FILTER);

  EXPECT_THAT(
      context.AnalyzeAndRewrite(
          "SELECT AGG(sum_value WHERE (SELECT AGG(sum_value) FROM T) > 0) "
          "FROM T",
          rewrite_language_options),
      StatusIs(absl::StatusCode::kInternal, HasSubstr("RET_CHECK")));
}

// TODO: Guard hoisted non-column-ref AGG arguments on
// `where_filter_ref` instead of rejecting computed arguments with
// UnimplementedError.
TEST(MeasureTypeRewriterTest, AggWithWhereRejectsComputedStructFieldArgument) {
  MeasureRewriterTestContext context;
  LanguageOptions rewrite_language_options = MakeBaseMeasureLanguageOptions();
  rewrite_language_options.EnableLanguageFeature(FEATURE_AGGREGATE_FILTERING);
  rewrite_language_options.EnableLanguageFeature(FEATURE_MEASURE_FILTER);
  rewrite_language_options.EnableLanguageFeature(FEATURE_MEASURES_IN_STRUCT);

  EXPECT_THAT(
      context.AnalyzeAndRewrite(
          "SELECT AGG(STRUCT(1 / (key - 1) AS x, sum_value AS m).m WHERE "
          "FALSE) FROM T",
          rewrite_language_options),
      StatusIs(absl::StatusCode::kUnimplemented,
               HasSubstr("computed measure expressions")));
}

TEST(MeasureTypeRewriterTest, AggWithWhereAllowsPureStructFieldAccess) {
  MeasureRewriterTestContext context;
  LanguageOptions rewrite_language_options = MakeBaseMeasureLanguageOptions();
  rewrite_language_options.EnableLanguageFeature(FEATURE_AGGREGATE_FILTERING);
  rewrite_language_options.EnableLanguageFeature(FEATURE_MEASURE_FILTER);
  rewrite_language_options.EnableLanguageFeature(FEATURE_MEASURES_IN_STRUCT);

  absl::StatusOr<std::unique_ptr<const ResolvedNode>> rewritten =
      context.AnalyzeAndRewrite(
          "SELECT AGG(s.nested.m WHERE key != 0) "
          "FROM (SELECT key, STRUCT(STRUCT(sum_value AS m) AS nested) AS s "
          "FROM T)",
          rewrite_language_options);
  ASSERT_THAT(rewritten, IsOk());
  std::vector<const ResolvedAggregateFunctionCall*> filtered_calls;
  for (const ResolvedAggregateFunctionCall* call :
       CollectAggregateCalls(**rewritten)) {
    if (call->where_expr() != nullptr) {
      filtered_calls.push_back(call);
    }
  }
  ASSERT_THAT(filtered_calls, SizeIs(1));
  EXPECT_THAT(filtered_calls[0]->where_expr()->DebugString(),
              AllOf(HasSubstr("GoogleSQL:$and"), HasSubstr("GoogleSQL:$not"),
                    HasSubstr("GoogleSQL:$is_null")));
  EXPECT_THAT(CollectReferencedComputedColumnDebugStrings(
                  **rewritten, *filtered_calls[0]->where_expr()),
              AllOf(Contains(HasSubstr("GoogleSQL:$not_equal")).Times(1),
                    Contains(HasSubstr("GetStructField")).Times(1)));
}

TEST(MeasureTypeRewriterTest, AggWithWhereAllowsPureRowFieldAccess) {
  MeasureRewriterTestContext context;
  LanguageOptions rewrite_language_options = MakeBaseMeasureLanguageOptions();
  rewrite_language_options.EnableLanguageFeature(FEATURE_AGGREGATE_FILTERING);
  rewrite_language_options.EnableLanguageFeature(FEATURE_MEASURE_FILTER);
  rewrite_language_options.EnableLanguageFeature(FEATURE_ROW_TYPE);
  rewrite_language_options.EnableLanguageFeature(
      FEATURE_TABLE_VALUED_FUNCTIONS);

  absl::StatusOr<std::unique_ptr<const ResolvedNode>> rewritten =
      context.AnalyzeAndRewrite(
          "SELECT AGG(row_col.sum_value WHERE key != 0) FROM tvf_row()",
          rewrite_language_options);
  ASSERT_THAT(rewritten, IsOk());
  std::vector<const ResolvedAggregateFunctionCall*> filtered_calls;
  for (const ResolvedAggregateFunctionCall* call :
       CollectAggregateCalls(**rewritten)) {
    if (call->where_expr() != nullptr) {
      filtered_calls.push_back(call);
    }
  }
  ASSERT_THAT(filtered_calls, SizeIs(1));
  EXPECT_THAT(filtered_calls[0]->where_expr()->DebugString(),
              AllOf(HasSubstr("GoogleSQL:$and"), HasSubstr("GoogleSQL:$not"),
                    HasSubstr("GoogleSQL:$is_null")));
  EXPECT_THAT(CollectReferencedComputedColumnDebugStrings(
                  **rewritten, *filtered_calls[0]->where_expr()),
              AllOf(Contains(HasSubstr("GoogleSQL:$not_equal")).Times(1),
                    Contains(HasSubstr("GoogleSQL:if")).Times(1)));
}

TEST(MeasureTypeRewriterTest, AggWithWhereRejectsComputedRowFieldArgument) {
  MeasureRewriterTestContext context;
  LanguageOptions rewrite_language_options = MakeBaseMeasureLanguageOptions();
  rewrite_language_options.EnableLanguageFeature(FEATURE_AGGREGATE_FILTERING);
  rewrite_language_options.EnableLanguageFeature(FEATURE_MEASURE_FILTER);
  rewrite_language_options.EnableLanguageFeature(FEATURE_ROW_TYPE);
  rewrite_language_options.EnableLanguageFeature(
      FEATURE_TABLE_VALUED_FUNCTIONS);
  rewrite_language_options.EnableLanguageFeature(FEATURE_WITH_EXPRESSION);

  EXPECT_THAT(
      context.AnalyzeAndRewrite(
          "SELECT AGG(WITH(x AS 1 / (key - 1), row_col).sum_value WHERE FALSE) "
          "FROM tvf_row()",
          rewrite_language_options),
      StatusIs(absl::StatusCode::kUnimplemented,
               HasSubstr("computed measure expressions")));
}

}  // namespace
}  // namespace googlesql

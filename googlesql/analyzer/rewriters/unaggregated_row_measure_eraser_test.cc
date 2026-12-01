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

#include "googlesql/analyzer/rewriters/unaggregated_row_measure_eraser.h"

#include <memory>
#include <utility>
#include <vector>

#include "googlesql/base/testing/status_matchers.h"  
#include "googlesql/public/builtin_function.pb.h"
#include "googlesql/public/function.h"
#include "googlesql/public/function.pb.h"
#include "googlesql/public/function_signature.h"
#include "googlesql/public/id_string.h"
#include "googlesql/public/simple_catalog.h"
#include "googlesql/public/types/row_type.h"
#include "googlesql/public/types/type.h"
#include "googlesql/public/types/type_factory.h"
#include "googlesql/resolved_ast/resolved_ast.h"
#include "googlesql/resolved_ast/resolved_ast_builder.h"
#include "googlesql/resolved_ast/resolved_column.h"
#include "googlesql/resolved_ast/resolved_node.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "absl/status/status.h"

namespace googlesql {
namespace {

using ::testing::HasSubstr;
using ::absl_testing::StatusIs;

// Builds a GoogleSQL builtin `AGG` function and concrete signature for
// `measure_type`.
Function MakeBuiltinAggFunction(const Type* measure_type) {
  return Function(
      "agg", Function::kGoogleSQLFunctionGroupName, Function::AGGREGATE,
      {FunctionSignature(FunctionArgumentType(types::Int64Type()),
                         {FunctionArgumentType(measure_type)}, FN_AGG)});
}

// Verifies that `EraseRowMeasures` rejects a directly aggregated
// row-sourced measure (`AGG(row.m)`) via `GOOGLESQL_RET_CHECK`.
TEST(UnaggregatedRowMeasureEraserTest, FailsOnDirectlyAggregatedRowMeasure) {
  TypeFactory catalog_type_factory;
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      const Type* row_measure_type,
      catalog_type_factory.MakeMeasureType(types::Int64Type()));

  SimpleTable table("T", {{"m", row_measure_type}});

  TypeFactory query_type_factory;
  const RowType* row_type = nullptr;
  GOOGLESQL_ASSERT_OK(
      query_type_factory.MakeRowType(&table, table.FullName(), &row_type));

  IdStringPool pool;
  ResolvedColumn row_col(1, pool.Make("src"), pool.Make("row_col"), row_type);
  ResolvedColumn agg_col(2, pool.Make("$aggregate"), pool.Make("$agg1"),
                         types::Int64Type());

  Function agg_fn = MakeBuiltinAggFunction(row_measure_type);

  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<const ResolvedAggregateFunctionCall> agg_call,
      ResolvedAggregateFunctionCallBuilder()
          .set_type(types::Int64Type())
          .set_function(&agg_fn)
          .set_signature(agg_fn.signatures()[0])
          .add_argument_list(MakeResolvedGetRowField(
              row_measure_type,
              MakeResolvedColumnRef(row_type, row_col, /*is_correlated=*/false),
              table.GetColumn(0)))
          .Build());

  GOOGLESQL_ASSERT_OK_AND_ASSIGN(std::unique_ptr<const ResolvedScan> scan,
                       ResolvedAggregateScanBuilder()
                           .add_column_list(agg_col)
                           .set_input_scan(MakeResolvedSingleRowScan({row_col}))
                           .add_aggregate_list(MakeResolvedComputedColumn(
                               agg_col, std::move(agg_call)))
                           .Build());

  EXPECT_THAT(
      EraseRowMeasures(std::move(scan), query_type_factory),
      StatusIs(absl::StatusCode::kInternal,
               HasSubstr("Cannot erase aggregated row-sourced measure")));
}

// Verifies that `EraseRowMeasures` rejects an aggregated
// row-sourced measure propagated through a computed column (`m := row.m`,
// `AGG(m)`) via `GOOGLESQL_RET_CHECK`.
TEST(UnaggregatedRowMeasureEraserTest, FailsOnPropagatedAggregatedRowMeasure) {
  TypeFactory catalog_type_factory;
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      const Type* row_measure_type,
      catalog_type_factory.MakeMeasureType(types::Int64Type()));

  SimpleTable table("T", {{"m", row_measure_type}});

  TypeFactory query_type_factory;
  const RowType* row_type = nullptr;
  GOOGLESQL_ASSERT_OK(
      query_type_factory.MakeRowType(&table, table.FullName(), &row_type));

  IdStringPool pool;
  ResolvedColumn row_col(1, pool.Make("src"), pool.Make("row_col"), row_type);
  ResolvedColumn proj_measure_col(2, pool.Make("subq"), pool.Make("m"),
                                  row_measure_type);
  ResolvedColumn agg_col(3, pool.Make("$aggregate"), pool.Make("$agg1"),
                         types::Int64Type());

  Function agg_fn = MakeBuiltinAggFunction(row_measure_type);

  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<const ResolvedScan> project_scan,
      ResolvedProjectScanBuilder()
          .add_column_list(proj_measure_col)
          .add_expr_list(MakeResolvedComputedColumn(
              proj_measure_col,
              MakeResolvedGetRowField(
                  row_measure_type,
                  MakeResolvedColumnRef(row_type, row_col,
                                        /*is_correlated=*/false),
                  table.GetColumn(0))))
          .set_input_scan(MakeResolvedSingleRowScan({row_col}))
          .Build());

  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<const ResolvedAggregateFunctionCall> agg_call,
      ResolvedAggregateFunctionCallBuilder()
          .set_type(types::Int64Type())
          .set_function(&agg_fn)
          .set_signature(agg_fn.signatures()[0])
          .add_argument_list(MakeResolvedColumnRef(
              row_measure_type, proj_measure_col, /*is_correlated=*/false))
          .Build());

  GOOGLESQL_ASSERT_OK_AND_ASSIGN(std::unique_ptr<const ResolvedScan> agg_scan,
                       ResolvedAggregateScanBuilder()
                           .add_column_list(agg_col)
                           .set_input_scan(std::move(project_scan))
                           .add_aggregate_list(MakeResolvedComputedColumn(
                               agg_col, std::move(agg_call)))
                           .Build());

  EXPECT_THAT(
      EraseRowMeasures(std::move(agg_scan), query_type_factory),
      StatusIs(absl::StatusCode::kInternal,
               HasSubstr("Cannot erase aggregated row-sourced measure")));
}

// Verifies that an aggregated scan-projected measure (which has a distinct
// `MeasureType*`) does not block erasing an unaggregated row-sourced measure,
// and the scan-projected measure is left untouched.
TEST(UnaggregatedRowMeasureEraserTest,
     ErasesUnaggregatedRowMeasureWhenScanMeasureIsAggregated) {
  TypeFactory catalog_type_factory;
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      const Type* row_measure_type,
      catalog_type_factory.MakeMeasureType(types::Int64Type()));

  SimpleTable table("T", {{"m", row_measure_type}});

  TypeFactory query_type_factory;
  const RowType* row_type = nullptr;
  GOOGLESQL_ASSERT_OK(
      query_type_factory.MakeRowType(&table, table.FullName(), &row_type));
  // Scan-projected measures receive fresh `MeasureType` pointers distinct from
  // the catalog column's `MeasureType*`.
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(const Type* scan_measure_type,
                       query_type_factory.MakeMeasureType(types::Int64Type()));

  IdStringPool pool;
  ResolvedColumn row_col(1, pool.Make("src"), pool.Make("row_col"), row_type);
  ResolvedColumn scan_measure_col(2, pool.Make("src"), pool.Make("scan_m"),
                                  scan_measure_type);
  ResolvedColumn row_measure_col(3, pool.Make("subq"), pool.Make("row_m"),
                                 row_measure_type);
  ResolvedColumn agg_col(4, pool.Make("$aggregate"), pool.Make("$agg1"),
                         types::Int64Type());

  Function agg_fn = MakeBuiltinAggFunction(scan_measure_type);

  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<const ResolvedScan> project_scan,
      ResolvedProjectScanBuilder()
          .add_column_list(scan_measure_col)
          .add_column_list(row_measure_col)
          .add_expr_list(MakeResolvedComputedColumn(
              row_measure_col,
              MakeResolvedGetRowField(
                  row_measure_type,
                  MakeResolvedColumnRef(row_type, row_col,
                                        /*is_correlated=*/false),
                  table.GetColumn(0))))
          .set_input_scan(
              MakeResolvedSingleRowScan({row_col, scan_measure_col}))
          .Build());

  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<const ResolvedAggregateFunctionCall> agg_call,
      ResolvedAggregateFunctionCallBuilder()
          .set_type(types::Int64Type())
          .set_function(&agg_fn)
          .set_signature(agg_fn.signatures()[0])
          .add_argument_list(MakeResolvedColumnRef(
              scan_measure_type, scan_measure_col, /*is_correlated=*/false))
          .Build());

  GOOGLESQL_ASSERT_OK_AND_ASSIGN(std::unique_ptr<const ResolvedScan> agg_scan,
                       ResolvedAggregateScanBuilder()
                           .add_column_list(agg_col)
                           .set_input_scan(std::move(project_scan))
                           .add_aggregate_list(MakeResolvedComputedColumn(
                               agg_col, std::move(agg_call)))
                           .Build());

  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<const ResolvedNode> rewritten,
      EraseRowMeasures(std::move(agg_scan), query_type_factory));

  const auto* rewritten_agg = rewritten->GetAs<ResolvedAggregateScan>();
  ASSERT_NE(rewritten_agg, nullptr);
  const auto* rewritten_proj =
      rewritten_agg->input_scan()->GetAs<ResolvedProjectScan>();
  ASSERT_NE(rewritten_proj, nullptr);
  ASSERT_EQ(rewritten_proj->column_list_size(), 2);
  // Scan-projected measure column keeps its original `MeasureType`.
  EXPECT_TRUE(rewritten_proj->column_list(0).type()->Equals(scan_measure_type));
  // Unaggregated row-sourced measure column is rewritten to `STRUCT<>`.
  EXPECT_TRUE(
      rewritten_proj->column_list(1).type()->Equals(types::EmptyStructType()));
  ASSERT_EQ(rewritten_proj->expr_list_size(), 1);
  EXPECT_TRUE(rewritten_proj->expr_list(0)->expr()->Is<ResolvedLiteral>());
}

}  // namespace
}  // namespace googlesql

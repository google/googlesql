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

#include "googlesql/analyzer/column_lineage_analyzer.h"

#include <memory>
#include <optional>
#include <utility>
#include <variant>
#include <vector>

#include "googlesql/analyzer/column_lineage_test_util.h"
#include "googlesql/public/catalog.h"
#include "googlesql/public/id_string.h"
#include "googlesql/public/table_valued_function.h"
#include "googlesql/public/types/type.h"
#include "googlesql/resolved_ast/resolved_ast.h"
#include "googlesql/resolved_ast/resolved_ast_builder.h"
#include "googlesql/resolved_ast/resolved_ast_deep_copy_visitor.h"
#include "googlesql/resolved_ast/resolved_column.h"
#include "googlesql/resolved_ast/resolved_node.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/string_view.h"

namespace googlesql {
namespace {

using ::testing::ElementsAre;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;

using Lineage = ColumnLineageAnalyzer::Lineage;
using RootColumn = ColumnLineageAnalyzer::RootColumn;
using TvfOutputColumn = ColumnLineageAnalyzer::TvfOutputColumn;

constexpr absl::string_view kT = "MeasureTable_SingleKey";

class ColumnLineageAnalyzerTest : public ColumnLineageTestBase {
 protected:
  // Returns the lineage of `instance`, which must be known.
  Lineage KnownLineage(const ColumnLineageAnalyzer::ColumnInstance& instance) {
    absl::StatusOr<std::optional<Lineage>> lineage =
        analyzer().GetLineage(instance);
    GOOGLESQL_EXPECT_OK(lineage);
    if (!lineage.ok() || !lineage->has_value()) {
      ADD_FAILURE() << "Unknown lineage in:\n" << statement()->DebugString();
      return Lineage();
    }
    return **lineage;
  }

  // Expects the lineage of `instance` to be unknown.
  void ExpectUnknown(const ColumnLineageAnalyzer::ColumnInstance& instance) {
    EXPECT_THAT(analyzer().GetLineage(instance), IsOkAndHolds(std::nullopt));
  }

  // Returns the sole argument of the `occurrence`-th unary aggregate function
  // call (e.g., `AGG(m)`).
  const ResolvedExpr* AggArg(int occurrence = 0) {
    const auto* call = Find<ResolvedAggregateFunctionCall>(occurrence);
    EXPECT_NE(call, nullptr);
    if (call == nullptr) {
      return nullptr;
    }
    EXPECT_EQ(call->argument_list_size(), 1);
    if (call->argument_list_size() != 1) {
      return nullptr;
    }
    return call->argument_list(0);
  }
};

// Output column of a `ResolvedTableScan` traces back to the scan and column.
TEST_F(ColumnLineageAnalyzerTest, TableScanColumn) {
  GOOGLESQL_ASSERT_OK(Analyze("SELECT key FROM MeasureTable_SingleKey"));
  const auto* scan = Find<ResolvedTableScan>();
  ASSERT_NE(scan, nullptr);
  Lineage lineage = KnownLineage(OutputColumn(0));
  EXPECT_THAT(lineage.scan_history, ElementsAre(scan));
  EXPECT_EQ(lineage.schema_column,
            SchemaColumnFromPath(scan->table()->GetColumn(0)));
  EXPECT_EQ(lineage.schema_column, SchemaColumnFromTablePath(kT, "key"));
}

// A pruned `ResolvedTableScan` maps through `column_index_list`, not position.
TEST_F(ColumnLineageAnalyzerTest, PrunedTableScanUsesColumnIndexList) {
  GOOGLESQL_ASSERT_OK(Analyze("SELECT price FROM MeasureTable_SingleKey"));
  const auto* scan = Find<ResolvedTableScan>();
  ASSERT_NE(scan, nullptr);
  ASSERT_THAT(scan->column_index_list(), ElementsAre(3));
  EXPECT_EQ(KnownLineage(OutputColumn(0)).schema_column,
            SchemaColumnFromPath(scan->table()->GetColumn(3)));
  EXPECT_EQ(scan->table()->GetColumn(3)->Name(), "price");
}

// A `ResolvedColumn` and a `ResolvedColumnRef` referencing it share lineage.
TEST_F(ColumnLineageAnalyzerTest, ColumnAndColumnRefAreSame) {
  GOOGLESQL_ASSERT_OK(Analyze("SELECT key FROM MeasureTable_SingleKey WHERE key > 0"));
  const ResolvedColumnRef* ref = Find<ResolvedColumnRef>();
  ASSERT_NE(ref, nullptr);
  EXPECT_EQ(KnownLineage(ref), KnownLineage(OutputColumn(0)));
}

// Two scans of the same table have equal schema paths but distinct scans.
TEST_F(ColumnLineageAnalyzerTest, SelfJoinColumnsDiffer) {
  GOOGLESQL_ASSERT_OK(
      Analyze("SELECT a.key, b.key FROM MeasureTable_SingleKey a "
              "CROSS JOIN MeasureTable_SingleKey b"));
  Lineage a = KnownLineage(OutputColumn(0));
  Lineage b = KnownLineage(OutputColumn(1));
  EXPECT_EQ(a.schema_column, b.schema_column);
  ASSERT_EQ(a.scan_history.size(), 1);
  ASSERT_EQ(b.scan_history.size(), 1);
  EXPECT_NE(a.scan_history[0], b.scan_history[0]);
  EXPECT_NE(a, b);
}

// Distinct columns of one table scan have different lineages.
TEST_F(ColumnLineageAnalyzerTest, DifferentColumnsOfOneScan) {
  GOOGLESQL_ASSERT_OK(Analyze("SELECT key, country FROM MeasureTable_SingleKey"));
  EXPECT_NE(KnownLineage(OutputColumn(0)).schema_column,
            KnownLineage(OutputColumn(1)).schema_column);
  EXPECT_NE(KnownLineage(OutputColumn(0)), KnownLineage(OutputColumn(1)));
}

// Columns from different catalog tables have distinct schema paths.
TEST_F(ColumnLineageAnalyzerTest, SameNameDifferentTables) {
  GOOGLESQL_ASSERT_OK(
      Analyze("SELECT a.key, b.KEY1 FROM MeasureTable_SingleKey a "
              "CROSS JOIN MeasureTable_TwoKeys b"));
  EXPECT_NE(KnownLineage(OutputColumn(0)).schema_column,
            KnownLineage(OutputColumn(1)).schema_column);
  EXPECT_NE(KnownLineage(OutputColumn(0)), KnownLineage(OutputColumn(1)));
}

// Measure columns trace directly to the catalog measure `Column*`.
TEST_F(ColumnLineageAnalyzerTest, MeasureColumn) {
  GOOGLESQL_ASSERT_OK(
      Analyze("SELECT AGG(measure_sum_quantity) FROM MeasureTable_SingleKey"));
  EXPECT_EQ(KnownLineage(AggArg()).schema_column,
            SchemaColumnFromTablePath(kT, "measure_sum_quantity"));
}

// Pseudo-columns trace back to their table pseudo-column `Column*`.
TEST_F(ColumnLineageAnalyzerTest, PseudoColumn) {
  GOOGLESQL_ASSERT_OK(Analyze("SELECT Filename FROM EnumTable"));
  EXPECT_EQ(KnownLineage(OutputColumn(0)).schema_column,
            SchemaColumnFromTablePath("EnumTable", "Filename"));
}

// Value-table column and sibling key keep lineage; struct field access drops
// to unknown lineage.
TEST_F(ColumnLineageAnalyzerTest, ValueTableWithMeasures) {
  GOOGLESQL_ASSERT_OK(Analyze("SELECT t, t.e, key FROM StructValueTable_WithMeasures t"));
  EXPECT_EQ(
      KnownLineage(OutputColumn(0)).schema_column,
      SchemaColumnFromTablePath("StructValueTable_WithMeasures", "value"));
  ExpectUnknown(OutputColumn(1));
  EXPECT_EQ(KnownLineage(OutputColumn(2)).schema_column,
            SchemaColumnFromTablePath("StructValueTable_WithMeasures", "key"));
}

// `ResolvedGetRowField` appends the referenced field's `Column*` to a
// `ROW`-typed table column's `SchemaColumn::row_fields()`, and yields unknown
// lineage when the base column is unknown. Built directly because the resolver
// rejects scanning tables that declare `ROW`-typed columns.
TEST_F(ColumnLineageAnalyzerTest, TableScanRowField) {
  GOOGLESQL_ASSERT_OK(Analyze("SELECT 1"));
  const Table* nested_table = FindTable("MeasureTable_NestedRow");
  const Table* inner_table = FindTable(kT);
  ASSERT_NE(nested_table, nullptr);
  ASSERT_NE(inner_table, nullptr);
  const Column* inner_row_col = nested_table->GetColumn(1);
  ASSERT_EQ(inner_row_col->Name(), "inner_row_col");
  const Column* key_col = inner_table->FindColumnByName("key");
  ASSERT_NE(key_col, nullptr);
  const Column* measure_col =
      inner_table->FindColumnByName("measure_sum_quantity");
  ASSERT_NE(measure_col, nullptr);

  IdStringPool pool;
  ResolvedColumn row_col(1, pool.Make("MeasureTable_NestedRow"),
                         pool.Make("inner_row_col"), inner_row_col->GetType());
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(std::unique_ptr<const ResolvedTableScan> scan,
                       ResolvedTableScanBuilder()
                           .set_table(nested_table)
                           .add_column_list(row_col)
                           .add_column_index_list(1)
                           .Build());
  const ResolvedTableScan* scan_ptr = scan.get();
  std::unique_ptr<const ResolvedGetRowField> get_field =
      MakeResolvedGetRowField(key_col->GetType(),
                              MakeResolvedColumnRef(row_col.type(), row_col,
                                                    /*is_correlated=*/false),
                              key_col);
  const ResolvedGetRowField* get_field_ptr = get_field.get();
  ResolvedColumn out_col(2, pool.Make("$project"), pool.Make("key"),
                         key_col->GetType());
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(std::unique_ptr<const ResolvedProjectScan> project,
                       ResolvedProjectScanBuilder()
                           .add_column_list(out_col)
                           .add_expr_list(MakeResolvedComputedColumn(
                               out_col, std::move(get_field)))
                           .set_input_scan(std::move(scan))
                           .Build());

  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<const ColumnLineageAnalyzer> lineage_analyzer,
      ColumnLineageAnalyzer::Create(*project));
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(std::optional<Lineage> row_lineage,
                       lineage_analyzer->GetLineage(row_col));
  ASSERT_TRUE(row_lineage.has_value());
  EXPECT_THAT(row_lineage->scan_history, ElementsAre(scan_ptr));
  EXPECT_EQ(row_lineage->schema_column, SchemaColumnFromPath(inner_row_col));

  GOOGLESQL_ASSERT_OK_AND_ASSIGN(std::optional<Lineage> field_lineage,
                       lineage_analyzer->GetLineage(get_field_ptr));
  ASSERT_TRUE(field_lineage.has_value());
  EXPECT_THAT(field_lineage->scan_history, ElementsAre(scan_ptr));
  EXPECT_EQ(field_lineage->schema_column,
            SchemaColumnFromPath(inner_row_col, {key_col}));
  EXPECT_THAT(lineage_analyzer->GetLineage(out_col),
              IsOkAndHolds(field_lineage));

  std::unique_ptr<const ResolvedGetRowField> get_measure =
      MakeResolvedGetRowField(measure_col->GetType(),
                              MakeResolvedColumnRef(row_col.type(), row_col,
                                                    /*is_correlated=*/false),
                              measure_col);
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(std::optional<Lineage> measure_lineage,
                       lineage_analyzer->GetLineage(get_measure.get()));
  ASSERT_TRUE(measure_lineage.has_value());
  EXPECT_THAT(measure_lineage->scan_history, ElementsAre(scan_ptr));
  EXPECT_EQ(measure_lineage->schema_column,
            SchemaColumnFromPath(inner_row_col, {measure_col}));
  EXPECT_NE(*row_lineage, *field_lineage);
  EXPECT_NE(*field_lineage, *measure_lineage);

  ResolvedColumn unknown_row(3, pool.Make("MeasureTable_NestedRow"),
                             pool.Make("unknown_row"),
                             inner_row_col->GetType());
  std::unique_ptr<const ResolvedGetRowField> get_from_unknown =
      MakeResolvedGetRowField(
          key_col->GetType(),
          MakeResolvedColumnRef(unknown_row.type(), unknown_row,
                                /*is_correlated=*/false),
          key_col);
  EXPECT_THAT(lineage_analyzer->GetLineage(get_from_unknown.get()),
              IsOkAndHolds(std::nullopt));
}

// `table_column_list` and legacy empty-`column_index_list` scans are not
// supported and fail with an internal error.
TEST_F(ColumnLineageAnalyzerTest,
       UnsupportedTableScanModesReturnInternalError) {
  GOOGLESQL_ASSERT_OK(Analyze("SELECT 1"));
  const Table* table = FindTable(kT);
  ASSERT_NE(table, nullptr);
  const Column* key_col = table->GetColumn(0);
  ASSERT_NE(key_col, nullptr);

  IdStringPool pool;
  ResolvedColumn col(1, pool.Make(kT), pool.Make("key"), key_col->GetType());

  GOOGLESQL_ASSERT_OK_AND_ASSIGN(std::unique_ptr<const ResolvedTableScan> with_table_cols,
                       ResolvedTableScanBuilder()
                           .set_table(table)
                           .add_column_list(col)
                           .add_table_column_list(key_col)
                           .Build());
  EXPECT_THAT(ColumnLineageAnalyzer::Create(*with_table_cols),
              StatusIs(absl::StatusCode::kInternal));

  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<const ResolvedTableScan> legacy_scan,
      ResolvedTableScanBuilder().set_table(table).add_column_list(col).Build());
  EXPECT_THAT(ColumnLineageAnalyzer::Create(*legacy_scan),
              StatusIs(absl::StatusCode::kInternal));
}

// `read_as_row_type` scan emits a row column with an empty path, and
// `ResolvedGetRowField` appends one column step from it.
TEST_F(ColumnLineageAnalyzerTest, ReadAsRowType) {
  GOOGLESQL_ASSERT_OK(Analyze("FROM KeyValueLazy t |> SELECT t.Key AS k, t.Value AS v"));
  const auto* scan = Find<ResolvedTableScan>();
  ASSERT_NE(scan, nullptr);
  ASSERT_TRUE(scan->read_as_row_type());
  ASSERT_EQ(scan->column_list_size(), 1);
  const ResolvedColumn row = scan->column_list(0);

  // The row column itself carries an empty `SchemaColumn`.
  Lineage row_lineage = KnownLineage(row);
  EXPECT_THAT(row_lineage.scan_history, ElementsAre(scan));
  EXPECT_EQ(row_lineage.schema_column, SchemaColumnFromPath());

  // `t.Key` keeps `root() == std::nullopt` and appends `Key` to `row_fields()`.
  const ResolvedGetRowField* key = FindRowField({"Key"});
  ASSERT_NE(key, nullptr);
  Lineage key_lineage = KnownLineage(key);
  EXPECT_THAT(key_lineage.scan_history, ElementsAre(scan));
  EXPECT_EQ(key_lineage.schema_column,
            SchemaColumnFromPath(std::nullopt, {key->column()}));
  EXPECT_EQ(key_lineage.schema_column.root(), std::nullopt);
  EXPECT_THAT(key_lineage.schema_column.row_fields(),
              ElementsAre(key->column()));
  EXPECT_EQ(KnownLineage(OutputColumn(0)), key_lineage);

  EXPECT_NE(KnownLineage(OutputColumn(0)), KnownLineage(OutputColumn(1)));
  EXPECT_NE(row_lineage, key_lineage);
}

// Zero-column `read_as_row_type` scan is accepted cleanly.
TEST_F(ColumnLineageAnalyzerTest, ReadAsRowTypeWithoutColumns) {
  GOOGLESQL_ASSERT_OK(Analyze("FROM KeyValueLazy |> AGGREGATE COUNT(*)"));
  const auto* scan = Find<ResolvedTableScan>();
  ASSERT_NE(scan, nullptr);
  EXPECT_TRUE(scan->read_as_row_type());
  EXPECT_EQ(scan->column_list_size(), 0);
}

// Malformed `read_as_row_type` scans fail with an internal error.
TEST_F(ColumnLineageAnalyzerTest,
       InvalidReadAsRowTypeScansReturnInternalError) {
  GOOGLESQL_ASSERT_OK(Analyze("FROM KeyValueLazy t |> SELECT t.Key AS k"));
  const auto* valid_scan = Find<ResolvedTableScan>();
  ASSERT_NE(valid_scan, nullptr);
  const Table* lazy_table = valid_scan->table();
  const Type* row_type = valid_scan->column_list(0).type();
  const ResolvedGetRowField* key_field = FindRowField({"Key"});
  ASSERT_NE(key_field, nullptr);
  const Column* key_col = key_field->column();
  ASSERT_NE(key_col, nullptr);

  IdStringPool pool;
  ResolvedColumn row1(1, pool.Make("KeyValueLazy"), pool.Make("$row1"),
                      row_type);
  ResolvedColumn row2(2, pool.Make("KeyValueLazy"), pool.Make("$row2"),
                      row_type);
  ResolvedColumn scalar_col(3, pool.Make("KeyValueLazy"), pool.Make("Key"),
                            key_col->GetType());

  GOOGLESQL_ASSERT_OK_AND_ASSIGN(std::unique_ptr<const ResolvedTableScan> two_cols,
                       ResolvedTableScanBuilder()
                           .set_table(lazy_table)
                           .set_read_as_row_type(true)
                           .add_column_list(row1)
                           .add_column_list(row2)
                           .Build());
  EXPECT_THAT(ColumnLineageAnalyzer::Create(*two_cols),
              StatusIs(absl::StatusCode::kInternal));

  GOOGLESQL_ASSERT_OK_AND_ASSIGN(std::unique_ptr<const ResolvedTableScan> with_index,
                       ResolvedTableScanBuilder()
                           .set_table(lazy_table)
                           .set_read_as_row_type(true)
                           .add_column_list(row1)
                           .add_column_index_list(0)
                           .Build());
  EXPECT_THAT(ColumnLineageAnalyzer::Create(*with_index),
              StatusIs(absl::StatusCode::kInternal));

  GOOGLESQL_ASSERT_OK_AND_ASSIGN(std::unique_ptr<const ResolvedTableScan> with_table_cols,
                       ResolvedTableScanBuilder()
                           .set_table(lazy_table)
                           .set_read_as_row_type(true)
                           .add_column_list(row1)
                           .add_table_column_list(key_col)
                           .Build());
  EXPECT_THAT(ColumnLineageAnalyzer::Create(*with_table_cols),
              StatusIs(absl::StatusCode::kInternal));

  GOOGLESQL_ASSERT_OK_AND_ASSIGN(std::unique_ptr<const ResolvedTableScan> non_row,
                       ResolvedTableScanBuilder()
                           .set_table(lazy_table)
                           .set_read_as_row_type(true)
                           .add_column_list(scalar_col)
                           .Build());
  EXPECT_THAT(ColumnLineageAnalyzer::Create(*non_row),
              StatusIs(absl::StatusCode::kInternal));
}

// TVF output columns map through `column_index_list` to `TvfOutputColumn`.
TEST_F(ColumnLineageAnalyzerTest, TvfScanUsesColumnIndexList) {
  GOOGLESQL_ASSERT_OK(
      Analyze("SELECT key, AGG(measure_sum_quantity) "
              "FROM tvf_lookup_table('MeasureTable_SingleKey') GROUP BY key"));
  const auto* scan = Find<ResolvedTVFScan>();
  ASSERT_NE(scan, nullptr);
  ASSERT_THAT(scan->column_index_list(), ElementsAre(0, 8));
  Lineage lineage = KnownLineage(AggArg());
  EXPECT_THAT(lineage.scan_history, ElementsAre(scan));
  EXPECT_EQ(lineage.schema_column,
            SchemaColumnFromPath(TvfOutputColumn{.index = 8}));
}

// `ROW`-typed TVF output column and a `ResolvedGetRowField` read from it.
TEST_F(ColumnLineageAnalyzerTest, TvfRowColumn) {
  GOOGLESQL_ASSERT_OK(Analyze(
      "SELECT row_type_col.key, AGG(row_type_col.measure_sum_quantity) "
      "FROM tvf_returning_measure_row_type() GROUP BY row_type_col.key"));
  const auto* scan = Find<ResolvedTVFScan>();
  ASSERT_NE(scan, nullptr);
  ASSERT_THAT(scan->column_index_list(), ElementsAre(1));
  EXPECT_EQ(KnownLineage(scan->column_list(0)).schema_column,
            SchemaColumnFromPath(TvfOutputColumn{.index = 1}));

  const ResolvedGetRowField* key = FindRowField({"key"});
  ASSERT_NE(key, nullptr);
  EXPECT_EQ(KnownLineage(key).schema_column,
            SchemaColumnFromPath(TvfOutputColumn{.index = 1}, {key->column()}));
  EXPECT_EQ(key->column()->Name(), "key");
}

// Nested `ROW`-typed fields extend the TVF `SchemaColumn::row_fields()` in
// access order.
TEST_F(ColumnLineageAnalyzerTest, TvfNestedRowField) {
  GOOGLESQL_ASSERT_OK(
      Analyze("SELECT AGG(row_type_col.inner_row_col.measure_sum_quantity) "
              "FROM tvf_returning_nested_measure_row_type() "
              "GROUP BY row_type_col.inner_row_col.country"));
  const ResolvedGetRowField* country =
      FindRowField({"inner_row_col", "country"});
  ASSERT_NE(country, nullptr);
  ASSERT_TRUE(country->expr()->Is<ResolvedGetRowField>());
  const auto* inner = country->expr()->GetAs<ResolvedGetRowField>();
  EXPECT_EQ(KnownLineage(country).schema_column,
            SchemaColumnFromPath(TvfOutputColumn{.index = 0},
                                 {inner->column(), country->column()}));
}

// TVFs without `result_table_schema()` still receive indexed output lineage.
TEST_F(ColumnLineageAnalyzerTest, TvfWithoutTableSchema) {
  GOOGLESQL_ASSERT_OK(Analyze("SELECT * FROM tvf_no_args()"));
  const auto* scan = Find<ResolvedTVFScan>();
  ASSERT_NE(scan, nullptr);
  ASSERT_EQ(scan->signature()->result_table_schema(), nullptr);
  ASSERT_GE(scan->column_list_size(), 2);
  EXPECT_EQ(KnownLineage(OutputColumn(1)).schema_column,
            SchemaColumnFromPath(
                TvfOutputColumn{.index = scan->column_index_list(1)}));
}

// Value-table TVF indexes refer into `signature()->result_schema()`.
TEST_F(ColumnLineageAnalyzerTest, ValueTableTvf) {
  GOOGLESQL_ASSERT_OK(Analyze("SELECT pseudo_col FROM tvf_key_value_vt_with_pseudo()"));
  const auto* scan = Find<ResolvedTVFScan>();
  ASSERT_NE(scan, nullptr);
  Lineage lineage = KnownLineage(OutputColumn(0));
  ASSERT_TRUE(lineage.schema_column.root().has_value());
  EXPECT_TRUE(lineage.schema_column.row_fields().empty());
  const auto* tvf_column =
      std::get_if<TvfOutputColumn>(&*lineage.schema_column.root());
  ASSERT_NE(tvf_column, nullptr);
  EXPECT_EQ(scan->signature()->result_schema().column(tvf_column->index).name,
            "pseudo_col");
}

// `TvfOutputColumn` and `const Column*` are distinct variant alternatives.
TEST_F(ColumnLineageAnalyzerTest, TvfOutputColumnNeverEqualsColumn) {
  GOOGLESQL_ASSERT_OK(Analyze("SELECT 1"));
  const Table* table = FindTable(kT);
  ASSERT_NE(table, nullptr);
  EXPECT_NE(RootColumn(TvfOutputColumn{.index = 0}),
            RootColumn(table->GetColumn(0)));
}

// `SchemaColumn` builds from an empty whole-row root, a root plus row fields,
// or incremental `AppendRowField` calls.
TEST_F(ColumnLineageAnalyzerTest, SchemaColumnBuilders) {
  GOOGLESQL_ASSERT_OK(Analyze("SELECT 1"));
  const Table* table = FindTable(kT);
  ASSERT_NE(table, nullptr);
  const Column* key = table->GetColumn(0);
  const Column* country = table->GetColumn(1);

  ColumnLineageAnalyzer::SchemaColumn empty;
  EXPECT_EQ(empty.root(), std::nullopt);
  EXPECT_TRUE(empty.row_fields().empty());
  empty.AppendRowField(key);
  EXPECT_EQ(empty, ColumnLineageAnalyzer::SchemaColumn(std::nullopt, {key}));
  EXPECT_NE(empty, ColumnLineageAnalyzer::SchemaColumn(key));
  EXPECT_EQ(empty.root(), std::nullopt);
  EXPECT_THAT(empty.row_fields(), ElementsAre(key));

  ColumnLineageAnalyzer::SchemaColumn tvf_field(TvfOutputColumn{.index = 1});
  tvf_field.AppendRowField(key);
  tvf_field.AppendRowField(country);
  EXPECT_EQ(tvf_field, ColumnLineageAnalyzer::SchemaColumn(
                           TvfOutputColumn{.index = 1}, {key, country}));
  EXPECT_EQ(tvf_field.root(), RootColumn(TvfOutputColumn{.index = 1}));
  EXPECT_THAT(tvf_field.row_fields(), ElementsAre(key, country));
}

// Malformed `ResolvedTVFScan`s fail with an internal error.
TEST_F(ColumnLineageAnalyzerTest, InvalidTvfScansReturnInternalError) {
  GOOGLESQL_ASSERT_OK(Analyze("SELECT * FROM tvf_no_args()"));
  const auto* scan = Find<ResolvedTVFScan>();
  ASSERT_NE(scan, nullptr);
  ASSERT_GE(scan->column_list_size(), 2);
  const int num_columns = scan->signature()->result_schema().num_columns();

  // Mismatched `column_list` and `column_index_list` sizes.
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(std::unique_ptr<ResolvedTVFScan> copy,
                       ResolvedASTDeepCopyVisitor::Copy(scan));
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<const ResolvedTVFScan> empty_indices,
      ToBuilder(std::move(copy)).set_column_index_list({}).Build());
  EXPECT_THAT(ColumnLineageAnalyzer::Create(*empty_indices),
              StatusIs(absl::StatusCode::kInternal));

  // Missing `signature`.
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(copy, ResolvedASTDeepCopyVisitor::Copy(scan));
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<const ResolvedTVFScan> no_signature,
      ToBuilder(std::move(copy)).set_signature(nullptr).Build());
  EXPECT_THAT(ColumnLineageAnalyzer::Create(*no_signature),
              StatusIs(absl::StatusCode::kInternal));

  // Negative `column_index_list` entry.
  std::vector<int> negative_indices = scan->column_index_list();
  negative_indices[0] = -1;
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(copy, ResolvedASTDeepCopyVisitor::Copy(scan));
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<const ResolvedTVFScan> with_negative_index,
      ToBuilder(std::move(copy))
          .set_column_index_list(negative_indices)
          .Build());
  EXPECT_THAT(ColumnLineageAnalyzer::Create(*with_negative_index),
              StatusIs(absl::StatusCode::kInternal));

  // Out-of-bounds `column_index_list` entry (`>= num_columns`).
  std::vector<int> oob_indices = scan->column_index_list();
  oob_indices[0] = num_columns;
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(copy, ResolvedASTDeepCopyVisitor::Copy(scan));
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<const ResolvedTVFScan> with_oob_index,
      ToBuilder(std::move(copy)).set_column_index_list(oob_indices).Build());
  EXPECT_THAT(ColumnLineageAnalyzer::Create(*with_oob_index),
              StatusIs(absl::StatusCode::kInternal));
}

// Column lineage propagates through single and multi-level subquery renames.
TEST_F(ColumnLineageAnalyzerTest, RenamesThroughSubqueries) {
  GOOGLESQL_ASSERT_OK(
      Analyze("SELECT k FROM (SELECT key AS k FROM MeasureTable_SingleKey)"));
  const auto* scan = Find<ResolvedTableScan>();
  ASSERT_NE(scan, nullptr);
  ASSERT_EQ(scan->column_list_size(), 1);
  EXPECT_EQ(KnownLineage(OutputColumn(0)), KnownLineage(scan->column_list(0)));

  GOOGLESQL_ASSERT_OK(
      Analyze("SELECT c FROM (SELECT b AS c FROM (SELECT a AS b FROM "
              "(SELECT key AS a FROM MeasureTable_SingleKey)))"));
  scan = Find<ResolvedTableScan>();
  ASSERT_NE(scan, nullptr);
  ASSERT_EQ(scan->column_list_size(), 1);
  EXPECT_EQ(KnownLineage(OutputColumn(0)), KnownLineage(scan->column_list(0)));
}

// A `WITH` reference appends its `ResolvedWithRefScan` to `scan_history`.
TEST_F(ColumnLineageAnalyzerTest, WithReference) {
  GOOGLESQL_ASSERT_OK(Analyze(
      "WITH c AS (SELECT * FROM MeasureTable_SingleKey) SELECT key FROM c"));
  const auto* scan = Find<ResolvedTableScan>();
  const auto* ref = Find<ResolvedWithRefScan>();
  ASSERT_NE(scan, nullptr);
  ASSERT_NE(ref, nullptr);
  Lineage lineage = KnownLineage(OutputColumn(0));
  EXPECT_THAT(lineage.scan_history, ElementsAre(scan, ref));
  EXPECT_EQ(lineage.schema_column, SchemaColumnFromTablePath(kT, "key"));
}

}  // namespace
}  // namespace googlesql

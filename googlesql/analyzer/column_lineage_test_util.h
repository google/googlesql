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

#ifndef GOOGLESQL_ANALYZER_COLUMN_LINEAGE_TEST_UTIL_H_
#define GOOGLESQL_ANALYZER_COLUMN_LINEAGE_TEST_UTIL_H_

#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include "googlesql/analyzer/column_lineage_analyzer.h"
#include "googlesql/public/analyzer_options.h"
#include "googlesql/public/analyzer_output.h"
#include "googlesql/public/catalog.h"
#include "googlesql/public/types/type_factory.h"
#include "googlesql/resolved_ast/resolved_ast.h"
#include "googlesql/resolved_ast/resolved_column.h"
#include "googlesql/resolved_ast/resolved_node.h"
#include "googlesql/testdata/sample_catalog.h"
#include "gtest/gtest.h"
#include "absl/status/status.h"
#include "absl/strings/string_view.h"
#include "absl/types/span.h"

namespace googlesql {

// Test fixture for `ColumnLineageAnalyzer` and the context-shift validator.
//
// `Analyze` resolves a statement against `SampleCatalog`, with measures, ROW
// types, pipes, and the AT clause enabled and no rewriters, then builds a
// `ColumnLineageAnalyzer` for the resulting Resolved AST. All `Find*` helpers
// traverse the analyzed Resolved AST in pre-order (so "first" and `occurrence`
// refer to pre-order position).
class ColumnLineageTestBase : public ::testing::Test {
 protected:
  ColumnLineageTestBase();

  // Options used by the next `Analyze` call, e.g. to enable a rewriter.
  AnalyzerOptions& options() { return options_; }

  // Analyzes `sql`, replacing any previous statement. The catalog is created on
  // the first call and reused, so `Column` pointers stay stable across calls.
  absl::Status Analyze(absl::string_view sql);

  // Returns the most recently analyzed statement, or nullptr before `Analyze`.
  const ResolvedStatement* statement() const;

  // Returns the analyzer for the most recently analyzed statement.
  // Precondition: the latest `Analyze` call succeeded.
  const ColumnLineageAnalyzer& analyzer() const { return *analyzer_; }

  // Returns the `occurrence`-th node of type `T` in pre-order, or nullptr.
  template <typename T>
  const T* Find(int occurrence = 0) const {
    EXPECT_GE(occurrence, 0);
    for (const ResolvedNode* node : nodes_) {
      if (node->Is<T>() && occurrence-- == 0) {
        return node->GetAs<T>();
      }
    }
    return nullptr;
  }

  // Returns the first `ResolvedGetRowField` chain over a `ResolvedColumnRef`
  // that reads `field_names` in order, e.g. `{"inner_row_col", "key"}` for
  // `row_type_col.inner_row_col.key`, or nullptr if none matches. Names compare
  // case-insensitively.
  const ResolvedGetRowField* FindRowField(
      absl::Span<const absl::string_view> field_names) const;

  // Returns output column `index` of the analyzed query statement.
  // Precondition: the latest `Analyze` call produced a `ResolvedQueryStmt`
  // with at least `index + 1` output columns.
  ResolvedColumn OutputColumn(int index) const;

  // Returns the catalog table `table_name`, or nullptr if not found or before
  // `Analyze` is called.
  const Table* FindTable(absl::string_view table_name);

  // Returns an empty `SchemaColumn` (whole-row column of a `read_as_row_type`
  // `ResolvedTableScan`).
  static ColumnLineageAnalyzer::SchemaColumn SchemaColumnFromPath() {
    return ColumnLineageAnalyzer::SchemaColumn();
  }

  // Returns a `SchemaColumn` rooted at `root` (`std::nullopt` for a
  // `read_as_row_type` `ResolvedTableScan`) followed by `row_fields`.
  static ColumnLineageAnalyzer::SchemaColumn SchemaColumnFromPath(
      std::optional<ColumnLineageAnalyzer::RootColumn> root,
      absl::Span<const Column* const> row_fields = {}) {
    return ColumnLineageAnalyzer::SchemaColumn(std::move(root), row_fields);
  }

  // Returns the one-step path of `table_name.column_name`.
  ColumnLineageAnalyzer::SchemaColumn SchemaColumnFromTablePath(
      absl::string_view table_name, absl::string_view column_name);

 private:
  TypeFactory type_factory_;
  AnalyzerOptions options_;
  std::unique_ptr<SampleCatalog> catalog_;
  std::unique_ptr<const AnalyzerOutput> output_;
  std::unique_ptr<const ColumnLineageAnalyzer> analyzer_;
  // Every node of the analyzed Resolved AST, in pre-order.
  std::vector<const ResolvedNode*> nodes_;
};

}  // namespace googlesql

#endif  // GOOGLESQL_ANALYZER_COLUMN_LINEAGE_TEST_UTIL_H_

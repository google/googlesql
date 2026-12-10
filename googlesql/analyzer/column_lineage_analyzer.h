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

#ifndef GOOGLESQL_ANALYZER_COLUMN_LINEAGE_ANALYZER_H_
#define GOOGLESQL_ANALYZER_COLUMN_LINEAGE_ANALYZER_H_

#include <memory>
#include <optional>
#include <utility>
#include <variant>
#include <vector>

#include "googlesql/public/catalog.h"
#include "googlesql/resolved_ast/resolved_ast.h"
#include "googlesql/resolved_ast/resolved_column.h"
#include "googlesql/resolved_ast/resolved_node.h"
#include "absl/container/flat_hash_map.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"

namespace googlesql {

// In a Resolved AST, a logical column can appear in several forms: a
// `ResolvedColumn`, a `ResolvedColumnRef`, or a `ResolvedGetRowField` chain
// over one. We refer to any of these as a `ColumnInstance`.
//
// `ColumnLineageAnalyzer` tracks the `Lineage` of a `ColumnInstance` back to
// its originating scan and schema column, so callers can tell where a column
// comes from and whether two instances read the same value.
//
// Core concepts:
//
// - `SchemaColumn`: Identifies a column (or nested `ROW` field) in the source
//   schema as a path of field accesses: `[T.key]` for column `key` of table
//   `T`, or `[T.r, R.key]` when `T.r` has type `ROW<R>` and `R` has column
//   `key`. As a special case, the whole-row column of a `read_as_row_type`
//   `ResolvedTableScan` has an empty path `[]`.
//
// - `Lineage`: Uniquely identifies the origin of a column's value, so multiple
//   `ColumnInstance`s referring to the same underlying column (such as aliases
//   or references) share an equal `Lineage` and hold the same value in every
//   row. It consists of:
//   - `scan_history`: The originating `ResolvedTableScan`, followed by each
//     `ResolvedWithRefScan` that re-emits the column (innermost to outermost).
//   - `schema_column`: The `SchemaColumn` identifying which column (or `ROW`
//     field path) is read from that source.
//
// Examples (where table `T` has column `key` and `ROW<R>` column `r`):
//
//   SELECT key AS k
//   FROM T
//   // `k`: scan_history = [TableScan(T)], schema_column = [T.key]
//
//   WITH c AS (
//     SELECT * FROM T
//   )
//   SELECT r.key
//   FROM c
//   // `r.key`: scan_history = [TableScan(T), WithRefScan(c)],
//   //          schema_column = [T.r, R.key]
//
// The following grammar specifies the `ColumnInstance` forms whose lineage is
// tracked:
//
//   ColumnInstance := ResolvedColumn | ResolvedExpr
//
//   ResolvedColumn :=
//     # Tracked base scan source:
//     | ResolvedTableScan::column_list[i]
//
//     # Output column `i` maps to column `i` of the referenced
//     # `ResolvedWithEntry` subquery:
//     | ResolvedWithRefScan::column_list[i]
//
//     # Tracks the defining expression (`ResolvedComputedColumnBase::expr`):
//     | ResolvedComputedColumnBase::column
//
//   ResolvedExpr :=
//     | ResolvedColumnRef(ResolvedColumn)
//     | ResolvedGetRowField(ResolvedExpr, Column)
//
// Any other `ColumnInstance` (set operations, aggregates, `UNNEST`, scalar
// subqueries, function calls, recursive `WITH`, `STRUCT` fields, ...) has
// unknown lineage (`std::nullopt`).
//
// Usage:
//   GOOGLESQL_ASSIGN_OR_RETURN(std::unique_ptr<const ColumnLineageAnalyzer> analyzer,
//                    ColumnLineageAnalyzer::Create(*statement));
//   GOOGLESQL_ASSIGN_OR_RETURN(std::optional<ColumnLineageAnalyzer::Lineage> lineage,
//                    analyzer->GetLineage(column_expr));
//
// Stores pointers into the Resolved AST passed to `Create`; that Resolved AST
// must outlive the analyzer. Not thread-safe: lookups update an internal
// memoization table.
class ColumnLineageAnalyzer {
 public:
  // A column instance: either a `ResolvedColumn`, or a `ResolvedExpr` that
  // reads one (a `ResolvedColumnRef` or a chain of `ResolvedGetRowField` over
  // one). Any other expression has unknown lineage. The expression pointer must
  // not be null.
  using ColumnInstance = std::variant<ResolvedColumn, const ResolvedExpr*>;

  // Identifies a column (or nested `ROW` field) in the source schema.
  //
  // A `SchemaColumn` is relative to a single source scan; compare full
  // `Lineage` values to check whether two instances read the same column.
  struct SchemaColumn {
    // Sequence of non-null catalog columns from the base table column down
    // through any `ResolvedGetRowField` dereferences (empty only for the
    // whole-row column of a `read_as_row_type` `ResolvedTableScan`):
    // - A regular table column `T.key` has a 1-element path `[T.key]`.
    // - Nested `ROW` field accesses append one step per `ResolvedGetRowField`,
    //   e.g. `T.r1.r2.key` (where `T.r1` is `ROW<R1>` and `R1.r2` is `ROW<R2>`)
    //   has path `[T.r1, R1.r2, R2.key]`.
    // - Storing the full path rather than only the leaf `Column*` distinguishes
    //   sibling `ROW<R>` columns on the same table (e.g. `T.r1.key` vs.
    //   `T.r2.key`), which share the leaf `R.key` pointer but hold different
    //   values.
    std::vector<const Column*> path;

    friend bool operator==(const SchemaColumn&, const SchemaColumn&) = default;
    template <typename H>
    friend H AbslHashValue(H h, const SchemaColumn& c) {
      return H::combine(std::move(h), c.path);
    }
  };

  // The lineage of a column instance. Two instances with equal lineages are
  // guaranteed to hold the same value in every row.
  struct Lineage {
    // The originating `ResolvedTableScan`, followed by each
    // `ResolvedWithRefScan` that re-emits the column (innermost to outermost).
    // Including `ResolvedWithRefScan` distinguishes multiple references to the
    // same `WITH` query (e.g., `[TableScan(T), WithRef(x)]` vs.
    // `[TableScan(T), WithRef(y)]`).
    std::vector<const ResolvedScan*> scan_history;
    // The column (or `ROW` field path) read from `scan_history[0]`.
    SchemaColumn schema_column;

    friend bool operator==(const Lineage&, const Lineage&) = default;
    template <typename H>
    friend H AbslHashValue(H h, const Lineage& l) {
      return H::combine(std::move(h), l.scan_history, l.schema_column);
    }
  };

  ColumnLineageAnalyzer(const ColumnLineageAnalyzer&) = delete;
  ColumnLineageAnalyzer& operator=(const ColumnLineageAnalyzer&) = delete;

  // Builds the lineage tables for every tracked column under `root`.
  //
  // Input:
  // - `root`: The Resolved AST subtree to analyze. Must outlive the returned
  //   analyzer. Any `ResolvedWithRefScan` whose `ResolvedWithEntry` lies
  //   outside `root` produces unknown lineage.
  //
  // Returns:
  // - The analyzer.
  // - A non-OK status only for internal errors, e.g. a `ResolvedTableScan`
  //   whose column lists do not match 1:1.
  static absl::StatusOr<std::unique_ptr<const ColumnLineageAnalyzer>> Create(
      const ResolvedNode& root);

  // Returns the lineage of `instance`.
  //
  // Returns:
  // - The lineage, if `instance` matches the grammar in the class comment.
  // - `std::nullopt` otherwise, e.g. for a column computed by a function call,
  //   a column of a set operation, or a column of a recursive WITH query.
  // - A non-OK status only for internal errors.
  absl::StatusOr<std::optional<Lineage>> GetLineage(
      const ColumnInstance& instance) const;

 private:
  // `ResolvedASTVisitor` (defined in the `.cc` file) that walks the Resolved
  // AST passed to `Create` and populates `cols_`. Nested here for access to the
  // private `ColumnDefinition` types below.
  class ColumnDefinitionCollector;

  // How a `ResolvedColumn` is defined. Columns without an entry in `cols_`
  // have unknown lineage.

  // An output column of a `ResolvedTableScan`.
  struct BaseColumn {
    // Non-owning pointer to the originating scan in the analyzed Resolved AST.
    const ResolvedScan* scan;
    // The first path element; `std::nullopt` for the row column of a
    // `read_as_row_type` `ResolvedTableScan`. See `SchemaColumn`.
    std::optional<const Column*> first_step;
  };
  // Output column `i` of `with_ref_scan`, mapped from column `i` of the
  // referenced `ResolvedWithEntry`'s subquery.
  struct WithRefColumn {
    // Non-owning pointer to the `ResolvedWithRefScan` that emits this column.
    const ResolvedWithRefScan* with_ref_scan;
    // Corresponding column in
    // `ResolvedWithEntry::with_subquery()->column_list()`.
    ResolvedColumn with_subquery_column;
  };
  // A column defined by a `ResolvedComputedColumnBase`.
  struct ComputedColumn {
    // Non-owning pointer to the defining expression (`node->expr()`).
    const ResolvedExpr* expr;
  };
  using ColumnDefinition =
      std::variant<BaseColumn, WithRefColumn, ComputedColumn>;

  ColumnLineageAnalyzer() = default;

  // Populates `cols_` by collecting WITH entries and scanning `root`.
  absl::Status Init(const ResolvedNode& root);

  // Returns the lineage of `column` by following its definition in `cols_`.
  // Results, including unknown ones, are memoized in `memo_`.
  absl::StatusOr<std::optional<Lineage>> ColumnLineage(
      const ResolvedColumn& column) const;

  // Cache-miss helper for `ColumnLineage`.
  absl::StatusOr<std::optional<Lineage>> ComputeColumnLineage(
      const ResolvedColumn& column) const;

  // Returns the lineage of non-null `expr`.
  absl::StatusOr<std::optional<Lineage>> ExprLineage(
      const ResolvedExpr* expr) const;

  // Maps each tracked `ResolvedColumn` under `root` to its single-step
  // `ColumnDefinition`. Columns absent from this map have unknown lineage.
  absl::flat_hash_map<ResolvedColumn, ColumnDefinition> cols_;

  // Memoized results of `ColumnLineage`, including `std::nullopt`.
  mutable absl::flat_hash_map<ResolvedColumn, std::optional<Lineage>> memo_;
};

}  // namespace googlesql

#endif  // GOOGLESQL_ANALYZER_COLUMN_LINEAGE_ANALYZER_H_

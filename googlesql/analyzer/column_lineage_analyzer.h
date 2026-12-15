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
#include "absl/types/span.h"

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
//   schema as an optional root column on the source scan plus any
//   `ResolvedGetRowField` accesses: root `T.key` with no row fields for column
//   `key` of table `T`, or root `T.r` with row field `[R.key]` when `T.r` has
//   type `ROW<R>` and `R` has column `key`. For a `read_as_row_type`
//   `ResolvedTableScan`, the root is `std::nullopt` (the scan's whole-row
//   column) and any accessed fields appear in `row_fields()` (see
//   `SchemaColumn` for TVF roots).
//
// - `Lineage`: Uniquely identifies the origin of a column's value, so multiple
//   `ColumnInstance`s referring to the same underlying column (such as aliases
//   or references) share an equal `Lineage` and hold the same value in every
//   row. It consists of:
//   - `scan_history`: The originating `ResolvedTableScan` or `ResolvedTVFScan`,
//     followed by each `ResolvedWithRefScan` that re-emits the column
//     (innermost to outermost).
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
//     # Tracked base scan sources:
//     | ResolvedTableScan::column_list[i]
//     | ResolvedTVFScan::column_list[i]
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
//
// TODO: b/595742353 - Consider keying lineage roots by base-scan
// `ResolvedColumn` instead of catalog/scan-specific column encodings.
class ColumnLineageAnalyzer {
 public:
  // A column instance: either a `ResolvedColumn`, or a `ResolvedExpr` that
  // reads one (a `ResolvedColumnRef` or a chain of `ResolvedGetRowField` over
  // one). Any other expression has unknown lineage. The expression pointer must
  // not be null.
  using ColumnInstance = std::variant<ResolvedColumn, const ResolvedExpr*>;

  // Identifies a column of a `ResolvedTVFScan`'s output relation:
  // `ResolvedTVFScan::signature()->result_schema().column(index)`.
  //
  // TVF output schemas are resolved per call at query compile time rather than
  // coming from a fixed catalog `Table`: most TVFs have no
  // `result_table_schema()`, and value-table TVFs reorder columns relative to
  // their underlying table.
  struct TvfOutputColumn {
    // 0-based index into `ResolvedTVFScan::signature()->result_schema()`.
    int index;

    friend bool operator==(const TvfOutputColumn&,
                           const TvfOutputColumn&) = default;
    template <typename H>
    friend H AbslHashValue(H h, const TvfOutputColumn& c) {
      return H::combine(std::move(h), c.index);
    }
  };

  // A catalog table column or a `ResolvedTVFScan` output column.
  using RootColumn = std::variant<const Column*, TvfOutputColumn>;

  // Identifies a column (or nested `ROW` field) relative to a single source
  // scan.
  //
  // Structure: an optional `root()` column identifying the projected output
  // column of the source scan, followed by any `ResolvedGetRowField` steps in
  // `row_fields()` in access order (e.g., `T.r1.r2.key` has root `T.r1` and
  // row fields `[R1.r2, R2.key]`, which distinguishes sibling `ROW<R>` columns
  // like `T.r1.key` vs. `T.r2.key`).
  //
  // Possible forms of `root()`:
  // - `const Column*`: a catalog table column from a regular
  //   `ResolvedTableScan`.
  // - `TvfOutputColumn`: a `ResolvedTVFScan` output column.
  // - `std::nullopt`: the whole-row column of a `read_as_row_type`
  //   `ResolvedTableScan` (`row_fields()` is empty for the whole row itself, or
  //   holds the accessed fields starting from the table's top-level column).
  //
  // Every `const Column*` in `root()` or `row_fields()` is non-null. Compare
  // full `Lineage` values to check whether two instances read the same column.
  class SchemaColumn {
   public:
    // Constructs a `SchemaColumn` for the whole-row column of a
    // `read_as_row_type` `ResolvedTableScan` (`root() == std::nullopt` and
    // empty `row_fields()`).
    SchemaColumn() = default;

    // Constructs a `SchemaColumn` rooted at `root` (`std::nullopt` for a
    // `read_as_row_type` `ResolvedTableScan`) followed by `row_fields`. Any
    // `const Column*` pointer must not be null.
    explicit SchemaColumn(std::optional<RootColumn> root,
                          absl::Span<const Column* const> row_fields = {});

    // Appends a `ResolvedGetRowField` catalog column step (`column` must not be
    // null) to `row_fields()`.
    void AppendRowField(const Column* column);

    // Returns the root column on the source scan. The root column is
    // `std::nullopt` when the source scan is a `read_as_row_type`
    // `ResolvedTableScan`.
    const std::optional<RootColumn>& root() const { return root_; }

    // Returns the `ResolvedGetRowField` catalog columns accessed beneath
    // `root()`, in access order. Every element is non-null.
    absl::Span<const Column* const> row_fields() const { return row_fields_; }

    friend bool operator==(const SchemaColumn&, const SchemaColumn&) = default;
    template <typename H>
    friend H AbslHashValue(H h, const SchemaColumn& c) {
      return H::combine(std::move(h), c.root_, c.row_fields_);
    }

   private:
    std::optional<RootColumn> root_;
    std::vector<const Column*> row_fields_;
  };

  // The lineage of a column instance. Two instances with equal lineages are
  // guaranteed to hold the same value in every row.
  struct Lineage {
    // The originating `ResolvedTableScan` or `ResolvedTVFScan`, followed by
    // each `ResolvedWithRefScan` that re-emits the column (innermost to
    // outermost). Including `ResolvedWithRefScan` distinguishes multiple
    // references to the same `WITH` query (e.g., `[TableScan(T), WithRef(x)]`
    // vs. `[TableScan(T), WithRef(y)]`).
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
  // - A non-OK status only for internal errors, e.g. a `ResolvedTableScan` or
  //   `ResolvedTVFScan` whose column lists do not match 1:1.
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

  // An output column of a `ResolvedTableScan` or `ResolvedTVFScan`.
  struct BaseColumn {
    // Non-owning pointer to the originating scan in the analyzed Resolved AST.
    const ResolvedScan* scan;
    // The root column; `std::nullopt` for the whole-row column of a
    // `read_as_row_type` `ResolvedTableScan`. See `SchemaColumn`.
    std::optional<RootColumn> root;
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

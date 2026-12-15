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
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "googlesql/public/catalog.h"
#include "googlesql/public/table_valued_function.h"
#include "googlesql/public/types/type.h"
#include "googlesql/resolved_ast/resolved_ast.h"
#include "googlesql/resolved_ast/resolved_ast_visitor.h"
#include "googlesql/resolved_ast/resolved_column.h"
#include "googlesql/resolved_ast/resolved_node.h"
#include "googlesql/resolved_ast/resolved_node_kind.pb.h"
#include "absl/container/flat_hash_map.h"
#include "googlesql/base/check.h"
#include "absl/memory/memory.h"
#include "absl/status/status.h"
#include "googlesql/base/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/types/span.h"
#include "googlesql/base/ret_check.h"

namespace googlesql {

namespace {

// Collects every `ResolvedWithEntry` in a Resolved AST, keyed by
// `with_query_name`. WITH aliases are globally unique in the Resolved AST, so a
// flat map is enough (see the `ResolvedWithScan` comment in
// `gen_resolved_ast.py`).
class WithEntryCollector : public ResolvedASTVisitor {
 public:
  const absl::flat_hash_map<std::string, const ResolvedWithEntry*>& entries()
      const {
    return entries_;
  }

  absl::Status VisitResolvedWithEntry(const ResolvedWithEntry* node) override {
    GOOGLESQL_RET_CHECK(entries_.emplace(node->with_query_name(), node).second)
        << "Duplicate WITH alias: " << node->with_query_name();
    return DefaultVisit(node);
  }

 private:
  absl::flat_hash_map<std::string, const ResolvedWithEntry*> entries_;
};

}  // namespace

// Walks the Resolved AST and populates `cols_out_` with each tracked column's
// single-step definition:
// - `BaseColumn` (terminal): a `ResolvedTableScan` or `ResolvedTVFScan` output
//   column.
// - `WithRefColumn` (edge): links a `ResolvedWithRefScan` output column to the
//   corresponding `ResolvedColumn` of its `ResolvedWithEntry` subquery, labeled
//   with the `ResolvedWithRefScan*`.
// - `ComputedColumn` (edge): links a `ResolvedComputedColumnBase` column to its
//   defining `ResolvedExpr*`.
class ColumnLineageAnalyzer::ColumnDefinitionCollector
    : public ResolvedASTVisitor {
 public:
  ColumnDefinitionCollector(
      const absl::flat_hash_map<std::string, const ResolvedWithEntry*>&
          with_entries,
      absl::flat_hash_map<ResolvedColumn, ColumnDefinition>& cols_out)
      : with_entries_(with_entries), cols_out_(cols_out) {}

  absl::Status VisitResolvedTableScan(const ResolvedTableScan* node) override {
    GOOGLESQL_RET_CHECK(node->table() != nullptr);
    GOOGLESQL_RET_CHECK(node->table_column_list().empty())
        << "table_column_list is not supported";
    if (node->read_as_row_type()) {
      GOOGLESQL_RET_CHECK(node->column_index_list().empty());
      // `column_list` is empty when all columns are pruned (e.g., `COUNT(*)`).
      GOOGLESQL_RET_CHECK_LE(node->column_list_size(), 1);
      if (!node->column_list().empty()) {
        const ResolvedColumn& row_col = node->column_list(0);
        GOOGLESQL_RET_CHECK(row_col.type() != nullptr && row_col.type()->IsRowOrTable());
        GOOGLESQL_RETURN_IF_ERROR(
            Add(row_col, BaseColumn{.scan = node, .root = std::nullopt}));
      }
      return DefaultVisit(node);
    }
    GOOGLESQL_RET_CHECK_EQ(node->column_list_size(), node->column_index_list_size());
    for (int i = 0; i < node->column_list_size(); ++i) {
      const int index = node->column_index_list(i);
      GOOGLESQL_RET_CHECK_GE(index, 0);
      GOOGLESQL_RET_CHECK_LT(index, node->table()->NumColumns());
      const Column* column = node->table()->GetColumn(index);
      GOOGLESQL_RET_CHECK(column != nullptr);
      GOOGLESQL_RETURN_IF_ERROR(
          Add(node->column_list(i), BaseColumn{.scan = node, .root = column}));
    }
    return DefaultVisit(node);
  }

  absl::Status VisitResolvedTVFScan(const ResolvedTVFScan* node) override {
    GOOGLESQL_RET_CHECK(node->signature() != nullptr);
    GOOGLESQL_RET_CHECK_EQ(node->column_list_size(), node->column_index_list_size());
    const int num_columns = node->signature()->result_schema().num_columns();
    for (int i = 0; i < node->column_list_size(); ++i) {
      const int index = node->column_index_list(i);
      GOOGLESQL_RET_CHECK_GE(index, 0);
      GOOGLESQL_RET_CHECK_LT(index, num_columns);
      GOOGLESQL_RETURN_IF_ERROR(Add(
          node->column_list(i),
          BaseColumn{.scan = node, .root = TvfOutputColumn{.index = index}}));
    }
    return DefaultVisit(node);
  }

  absl::Status VisitResolvedWithRefScan(
      const ResolvedWithRefScan* node) override {
    auto it = with_entries_.find(node->with_query_name());
    // Without the entry, the columns of this reference have unknown lineage.
    if (it != with_entries_.end()) {
      GOOGLESQL_RET_CHECK(it->second->with_subquery() != nullptr);
      const std::vector<ResolvedColumn>& inner_columns =
          it->second->with_subquery()->column_list();
      GOOGLESQL_RET_CHECK_EQ(node->column_list_size(), inner_columns.size());
      for (int i = 0; i < node->column_list_size(); ++i) {
        GOOGLESQL_RETURN_IF_ERROR(
            Add(node->column_list(i),
                WithRefColumn{.with_ref_scan = node,
                              .with_subquery_column = inner_columns[i]}));
      }
    }
    return DefaultVisit(node);
  }

  absl::Status VisitResolvedComputedColumn(
      const ResolvedComputedColumn* node) override {
    GOOGLESQL_RETURN_IF_ERROR(Add(node->column(), ComputedColumn{.expr = node->expr()}));
    return DefaultVisit(node);
  }

  absl::Status VisitResolvedDeferredComputedColumn(
      const ResolvedDeferredComputedColumn* node) override {
    GOOGLESQL_RETURN_IF_ERROR(Add(node->column(), ComputedColumn{.expr = node->expr()}));
    return DefaultVisit(node);
  }

 private:
  absl::Status Add(const ResolvedColumn& column, ColumnDefinition definition) {
    GOOGLESQL_RET_CHECK(cols_out_.emplace(column, std::move(definition)).second)
        << "Column created more than once: " << column.DebugString();
    return absl::OkStatus();
  }

  const absl::flat_hash_map<std::string, const ResolvedWithEntry*>&
      with_entries_;
  absl::flat_hash_map<ResolvedColumn, ColumnDefinition>& cols_out_;
};

ColumnLineageAnalyzer::SchemaColumn::SchemaColumn(
    std::optional<RootColumn> root, absl::Span<const Column* const> row_fields)
    : root_(std::move(root)) {
  if (root_.has_value()) {
    if (const auto* const* col = std::get_if<const Column*>(&*root_)) {
      ABSL_DCHECK(*col != nullptr);
    }
  }
  row_fields_.reserve(row_fields.size());
  for (const Column* field : row_fields) {
    AppendRowField(field);
  }
}

void ColumnLineageAnalyzer::SchemaColumn::AppendRowField(const Column* column) {
  ABSL_DCHECK(column != nullptr);
  row_fields_.push_back(column);
}

absl::StatusOr<std::unique_ptr<const ColumnLineageAnalyzer>>
ColumnLineageAnalyzer::Create(const ResolvedNode& root) {
  auto analyzer = absl::WrapUnique(new ColumnLineageAnalyzer());
  GOOGLESQL_RETURN_IF_ERROR(analyzer->Init(root));
  return analyzer;
}

absl::Status ColumnLineageAnalyzer::Init(const ResolvedNode& root) {
  WithEntryCollector with_entry_collector;
  GOOGLESQL_RETURN_IF_ERROR(root.Accept(&with_entry_collector));
  ColumnDefinitionCollector collector(with_entry_collector.entries(), cols_);
  return root.Accept(&collector);
}

absl::StatusOr<std::optional<ColumnLineageAnalyzer::Lineage>>
ColumnLineageAnalyzer::GetLineage(const ColumnInstance& instance) const {
  if (const auto* column = std::get_if<ResolvedColumn>(&instance)) {
    return ColumnLineage(*column);
  }
  const ResolvedExpr* expr = std::get<const ResolvedExpr*>(instance);
  GOOGLESQL_RET_CHECK(expr != nullptr);
  return ExprLineage(expr);
}

absl::StatusOr<std::optional<ColumnLineageAnalyzer::Lineage>>
ColumnLineageAnalyzer::ColumnLineage(const ResolvedColumn& column) const {
  // `ComputeColumnLineage` may insert into `memo_`, which can rehash it, so no
  // iterator or reference into `memo_` is held across the call.
  if (auto it = memo_.find(column); it != memo_.end()) {
    return it->second;
  }
  GOOGLESQL_ASSIGN_OR_RETURN(std::optional<Lineage> lineage,
                   ComputeColumnLineage(column));
  memo_.insert_or_assign(column, lineage);
  return lineage;
}

absl::StatusOr<std::optional<ColumnLineageAnalyzer::Lineage>>
ColumnLineageAnalyzer::ComputeColumnLineage(
    const ResolvedColumn& column) const {
  auto it = cols_.find(column);
  if (it == cols_.end()) {
    return std::nullopt;
  }
  const ColumnDefinition& definition = it->second;
  if (const auto* base = std::get_if<BaseColumn>(&definition)) {
    return Lineage{.scan_history = {base->scan},
                   .schema_column = SchemaColumn(base->root)};
  }
  if (const auto* with_ref_column = std::get_if<WithRefColumn>(&definition)) {
    GOOGLESQL_ASSIGN_OR_RETURN(std::optional<Lineage> lineage,
                     ColumnLineage(with_ref_column->with_subquery_column));
    if (!lineage.has_value()) {
      return std::nullopt;
    }
    lineage->scan_history.push_back(with_ref_column->with_ref_scan);
    return lineage;
  }
  return ExprLineage(std::get<ComputedColumn>(definition).expr);
}

absl::StatusOr<std::optional<ColumnLineageAnalyzer::Lineage>>
ColumnLineageAnalyzer::ExprLineage(const ResolvedExpr* expr) const {
  GOOGLESQL_RET_CHECK(expr != nullptr);
  switch (expr->node_kind()) {
    case RESOLVED_COLUMN_REF:
      return ColumnLineage(expr->GetAs<ResolvedColumnRef>()->column());
    case RESOLVED_GET_ROW_FIELD: {
      const auto* get_field = expr->GetAs<ResolvedGetRowField>();
      GOOGLESQL_RET_CHECK(get_field->column() != nullptr);
      GOOGLESQL_ASSIGN_OR_RETURN(std::optional<Lineage> lineage,
                       ExprLineage(get_field->expr()));
      if (!lineage.has_value()) {
        return std::nullopt;
      }
      lineage->schema_column.AppendRowField(get_field->column());
      return lineage;
    }
    default:
      return std::nullopt;
  }
}

}  // namespace googlesql

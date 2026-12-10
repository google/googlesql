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

#include "googlesql/analyzer/rewriters/delete_with_join_rewriter.h"

#include <memory>
#include <string>
#include <utility>

#include "googlesql/public/analyzer_options.h"
#include "googlesql/public/analyzer_output_properties.h"
#include "googlesql/public/catalog.h"
#include "googlesql/public/rewriter_interface.h"
#include "googlesql/public/types/type_factory.h"
#include "googlesql/resolved_ast/resolved_ast.h"
#include "googlesql/resolved_ast/resolved_ast_builder.h"
#include "googlesql/resolved_ast/resolved_ast_rewrite_visitor.h"
#include "googlesql/resolved_ast/resolved_column.h"
#include "googlesql/resolved_ast/resolved_node.h"
#include "googlesql/resolved_ast/rewrite_utils.h"
#include "absl/base/no_destructor.h"
#include "absl/container/flat_hash_map.h"
#include "absl/status/status.h"
#include "googlesql/base/status_macros.h"
#include "absl/status/statusor.h"
#include "googlesql/base/ret_check.h"

namespace googlesql {
namespace {

// A visitor that rewrites a top-level `ResolvedDeleteStmt` with a `using_scan`
// into a `ResolvedDeleteStmt` with an `EXISTS` subquery in `where_expr`.
//
// Specifically, a query like:
//   DELETE FROM target_table
//   USING using_table
//   WHERE where_condition
//   [THEN RETURN ...]
//
// gets rewritten to:
//   DELETE FROM target_table
//   WHERE EXISTS (
//     SELECT NULL
//     FROM using_table
//     WHERE where_condition
//   )
//   [THEN RETURN ...]
//
// where any references to `target_table` columns inside `where_condition`
// become correlated column references in the `EXISTS` subquery.
class DeleteWithJoinRewriteVisitor : public ResolvedASTRewriteVisitor {
 public:
  DeleteWithJoinRewriteVisitor() = default;

  absl::Status CheckFinalState() const {
    GOOGLESQL_RET_CHECK_EQ(delete_scan_count_, 0);
    return absl::OkStatus();
  }

 private:
  absl::Status PreVisitResolvedDeleteScan(
      const ResolvedDeleteScan& node) override {
    ++delete_scan_count_;
    return absl::OkStatus();
  }

  absl::StatusOr<std::unique_ptr<const ResolvedNode>>
  PostVisitResolvedDeleteScan(
      std::unique_ptr<const ResolvedDeleteScan> node) override {
    GOOGLESQL_RET_CHECK_GE(delete_scan_count_, 1)
        << "Unbalanced PostVisitResolvedDeleteScan";
    --delete_scan_count_;
    return node;
  }

  absl::StatusOr<std::unique_ptr<const ResolvedNode>>
  PostVisitResolvedDeleteStmt(
      std::unique_ptr<const ResolvedDeleteStmt> node) override {
    // This rewrite only applies to top-level `DELETE` statements with a `USING`
    // clause (`using_scan != nullptr`). Skip statements without `using_scan` or
    // inside `ResolvedDeleteScan` operators.
    if (delete_scan_count_ > 0 || node->using_scan() == nullptr) {
      return node;
    }
    GOOGLESQL_RET_CHECK(node->table_scan() != nullptr)
        << "Expected non-null table_scan in ResolvedDeleteStmt";

    // 1. Identify target table columns.
    absl::flat_hash_map<ResolvedColumn, bool> target_columns;
    target_columns.reserve(
        node->table_scan()->column_list_size() +
        (node->timestamp_version_column() != nullptr ? 1 : 0));
    for (const ResolvedColumn& col : node->table_scan()->column_list()) {
      target_columns.emplace(col, /*is_already_correlated=*/false);
    }
    if (node->timestamp_version_column() != nullptr) {
      target_columns.emplace(node->timestamp_version_column()->column(),
                             /*is_already_correlated=*/false);
    }

    // 2. Wrap `using_scan` and `where_expr` in an `EXISTS` subquery, then
    // correlate references to target table columns and populate
    // `parameter_list`.
    ResolvedDeleteStmtBuilder delete_stmt_builder = ToBuilder(std::move(node));
    std::unique_ptr<const ResolvedExpr> where_expr =
        delete_stmt_builder.release_where_expr();
    GOOGLESQL_RET_CHECK(where_expr != nullptr)
        << "Expected non-null where_expr in ResolvedDeleteStmt";

    std::unique_ptr<const ResolvedScan> using_scan =
        delete_stmt_builder.release_using_scan();
    GOOGLESQL_ASSIGN_OR_RETURN(std::unique_ptr<const ResolvedFilterScan> filter_scan,
                     ResolvedFilterScanBuilder()
                         .set_column_list({})
                         .set_input_scan(std::move(using_scan))
                         .set_filter_expr(std::move(where_expr))
                         .Build());

    GOOGLESQL_ASSIGN_OR_RETURN(
        std::unique_ptr<const ResolvedSubqueryExpr> exists_subquery,
        ResolvedSubqueryExprBuilder()
            .set_type(types::BoolType())
            .set_subquery_type(ResolvedSubqueryExpr::EXISTS)
            .set_subquery(std::move(filter_scan))
            .Build());

    GOOGLESQL_ASSIGN_OR_RETURN(exists_subquery,
                     CorrelateOuterColumns(std::move(exists_subquery),
                                           std::move(target_columns)));

    // 3. Recreate `DeleteStmt` with new `where_expr` and `using_scan =
    // nullptr`.
    return std::move(delete_stmt_builder)
        .set_where_expr(std::move(exists_subquery))
        .set_using_scan(nullptr)
        .Build();
  }

  // Number of `ResolvedDeleteScan` ancestor nodes enclosing the node at the
  // current point in `ResolvedASTRewriteVisitor::VisitAll` (incremented in
  // `PreVisitResolvedDeleteScan` and decremented in
  // `PostVisitResolvedDeleteScan`).
  int delete_scan_count_ = 0;
};

class DeleteWithJoinRewriter : public Rewriter {
 public:
  std::string Name() const override { return "DeleteWithJoinRewriter"; }

  absl::StatusOr<std::unique_ptr<const ResolvedNode>> Rewrite(
      const AnalyzerOptions& options, std::unique_ptr<const ResolvedNode> input,
      Catalog& catalog, TypeFactory& type_factory,
      AnalyzerOutputProperties& output_properties) const override {
    GOOGLESQL_RET_CHECK(input != nullptr);
    DeleteWithJoinRewriteVisitor rewriter;
    GOOGLESQL_ASSIGN_OR_RETURN(std::unique_ptr<const ResolvedNode> result,
                     rewriter.VisitAll(std::move(input)));
    GOOGLESQL_RETURN_IF_ERROR(rewriter.CheckFinalState());
    return result;
  }
};

}  // namespace

const Rewriter* GetDeleteWithJoinRewriter() {
  static const absl::NoDestructor<DeleteWithJoinRewriter> kRewriter;
  return kRewriter.get();
}

}  // namespace googlesql

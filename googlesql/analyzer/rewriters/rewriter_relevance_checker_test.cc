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

#include "googlesql/analyzer/rewriters/rewriter_relevance_checker.h"

#include <memory>
#include <utility>

#include "googlesql/base/atomic_sequence_num.h"
#include "googlesql/base/testing/status_matchers.h"
#include "googlesql/public/id_string.h"
#include "googlesql/public/language_options.h"
#include "googlesql/public/options.pb.h"
#include "googlesql/public/simple_catalog.h"
#include "googlesql/public/types/type.h"
#include "googlesql/public/types/type_factory.h"
#include "googlesql/public/value.h"
#include "googlesql/resolved_ast/column_factory.h"
#include "googlesql/resolved_ast/make_node_vector.h"
#include "googlesql/resolved_ast/resolved_ast.h"
#include "googlesql/resolved_ast/resolved_ast_builder.h"
#include "googlesql/resolved_ast/resolved_ast_enums.pb.h"
#include "googlesql/resolved_ast/resolved_column.h"
#include "googlesql/resolved_ast/validator.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "googlesql/base/status_macros.h"
#include "absl/status/statusor.h"

namespace googlesql {
namespace {

using ::testing::IsEmpty;
using ::testing::UnorderedElementsAre;
using ::absl_testing::IsOkAndHolds;

LanguageOptions MakeLanguageOptions() {
  LanguageOptions options;
  options.EnableMaximumLanguageFeaturesForDevelopment();
  return options;
}

class RewriterRelevanceCheckerTest : public testing::Test {
 protected:
  RewriterRelevanceCheckerTest()
      : column_factory_(/*max_seen_col_id=*/0, id_string_pool_,
                        column_id_sequence_),
        target_table_("target", {{"id", types::Int64Type()}}),
        source_table_("source", {{"id", types::Int64Type()}}),
        validator_(MakeLanguageOptions()) {}

  absl::StatusOr<std::unique_ptr<const ResolvedDeleteStmt>> MakeDeleteStmt(
      const SimpleTable* table, std::unique_ptr<const ResolvedScan> using_scan,
      std::unique_ptr<const ResolvedExpr> where_expr) {
    ResolvedColumn target_col =
        column_factory_.MakeCol(table->Name(), "id", types::Int64Type());
    GOOGLESQL_ASSIGN_OR_RETURN(std::unique_ptr<const ResolvedTableScan> table_scan,
                     ResolvedTableScanBuilder()
                         .set_table(table)
                         .add_column_list(target_col)
                         .add_column_index_list(0)
                         .Build());
    if (where_expr == nullptr) {
      where_expr = MakeResolvedLiteral(Value::Bool(true));
    }
    return ResolvedDeleteStmtBuilder()
        .set_table_scan(std::move(table_scan))
        .add_column_access_list(ResolvedStatementEnums::READ)
        .set_using_scan(std::move(using_scan))
        .set_where_expr(std::move(where_expr))
        .Build();
  }

  absl::StatusOr<std::unique_ptr<const ResolvedTableScan>> MakeSourceScan() {
    return ResolvedTableScanBuilder()
        .set_table(&source_table_)
        .add_column_list(
            column_factory_.MakeCol("source", "id", types::Int64Type()))
        .add_column_index_list(0)
        .Build();
  }

  googlesql_base::SequenceNumber column_id_sequence_;
  IdStringPool id_string_pool_;
  ColumnFactory column_factory_;
  SimpleTable target_table_;
  SimpleTable source_table_;
  Validator validator_;
};

TEST_F(RewriterRelevanceCheckerTest,
       SkipsChainedDeleteScansForJoinAndGeneralizedQueryRewrites) {
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(std::unique_ptr<const ResolvedTableScan> input_scan,
                       MakeSourceScan());
  const ResolvedColumn input_col = input_scan->column_list(0);
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(std::unique_ptr<const ResolvedDeleteStmt> inner_stmt,
                       MakeDeleteStmt(&target_table_,
                                      /*using_scan=*/std::move(input_scan),
                                      /*where_expr=*/nullptr));
  std::unique_ptr<const ResolvedDeleteScan> inner_scan =
      MakeResolvedDeleteScan({input_col}, std::move(inner_stmt));
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(std::unique_ptr<const ResolvedDeleteStmt> outer_stmt,
                       MakeDeleteStmt(&target_table_,
                                      /*using_scan=*/std::move(inner_scan),
                                      /*where_expr=*/nullptr));
  std::unique_ptr<const ResolvedDeleteScan> outer_scan =
      MakeResolvedDeleteScan({input_col}, std::move(outer_stmt));

  std::unique_ptr<const ResolvedGeneralizedQueryStmt> query_stmt =
      MakeResolvedGeneralizedQueryStmt(
          MakeResolvedOutputSchema(
              MakeNodeVector(MakeResolvedOutputColumn("id", input_col)),
              /*is_value_table=*/false),
          std::move(outer_scan));
  GOOGLESQL_ASSERT_OK(validator_.ValidateResolvedStatement(query_stmt.get()));

  EXPECT_THAT(FindRelevantRewriters(query_stmt.get(),
                                    /*check_templated_function_calls=*/false),
              IsOkAndHolds(IsEmpty()));
}

TEST_F(RewriterRelevanceCheckerTest, DetectsNestedRewritesInsideDeleteScan) {
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(std::unique_ptr<const ResolvedTableScan> input_scan,
                       MakeSourceScan());
  const ResolvedColumn input_col = input_scan->column_list(0);

  // Embed a `ResolvedWithExpr` inside `where_expr` to verify child expressions
  // inside `ResolvedDeleteScan` are still visited for relevance checks.
  ResolvedColumn let_col =
      column_factory_.MakeCol("$with", "flag", types::BoolType());
  std::unique_ptr<const ResolvedWithExpr> with_expr = MakeResolvedWithExpr(
      types::BoolType(),
      MakeNodeVector(MakeResolvedComputedColumn(
          let_col, MakeResolvedLiteral(Value::Bool(true)))),
      MakeResolvedColumnRef(types::BoolType(), let_col,
                            /*is_correlated=*/false));

  GOOGLESQL_ASSERT_OK_AND_ASSIGN(std::unique_ptr<const ResolvedDeleteStmt> delete_stmt,
                       MakeDeleteStmt(&target_table_,
                                      /*using_scan=*/std::move(input_scan),
                                      /*where_expr=*/std::move(with_expr)));
  std::unique_ptr<const ResolvedDeleteScan> delete_scan =
      MakeResolvedDeleteScan({input_col}, std::move(delete_stmt));

  std::unique_ptr<const ResolvedGeneralizedQueryStmt> query_stmt =
      MakeResolvedGeneralizedQueryStmt(
          MakeResolvedOutputSchema(
              MakeNodeVector(MakeResolvedOutputColumn("id", input_col)),
              /*is_value_table=*/false),
          std::move(delete_scan));
  GOOGLESQL_ASSERT_OK(validator_.ValidateResolvedStatement(query_stmt.get()));

  EXPECT_THAT(FindRelevantRewriters(query_stmt.get(),
                                    /*check_templated_function_calls=*/false),
              IsOkAndHolds(UnorderedElementsAre(REWRITE_WITH_EXPR)));
}

TEST_F(RewriterRelevanceCheckerTest, DetectsTopLevelDeleteStmtWithUsingScan) {
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(std::unique_ptr<const ResolvedTableScan> using_scan,
                       MakeSourceScan());
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(std::unique_ptr<const ResolvedDeleteStmt> delete_stmt,
                       MakeDeleteStmt(&target_table_,
                                      /*using_scan=*/std::move(using_scan),
                                      /*where_expr=*/nullptr));
  GOOGLESQL_ASSERT_OK(validator_.ValidateResolvedStatement(delete_stmt.get()));

  EXPECT_THAT(FindRelevantRewriters(delete_stmt.get(),
                                    /*check_templated_function_calls=*/false),
              IsOkAndHolds(UnorderedElementsAre(REWRITE_DML_DELETE_WITH_JOIN)));
}

TEST_F(RewriterRelevanceCheckerTest, SkipsPlainDeleteStmtWithoutUsingScan) {
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(std::unique_ptr<const ResolvedDeleteStmt> delete_stmt,
                       MakeDeleteStmt(&target_table_, /*using_scan=*/nullptr,
                                      /*where_expr=*/nullptr));
  GOOGLESQL_ASSERT_OK(validator_.ValidateResolvedStatement(delete_stmt.get()));

  EXPECT_THAT(FindRelevantRewriters(delete_stmt.get(),
                                    /*check_templated_function_calls=*/false),
              IsOkAndHolds(IsEmpty()));
}

}  // namespace
}  // namespace googlesql

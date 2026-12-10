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

#include "googlesql/base/atomic_sequence_num.h"
#include "googlesql/base/testing/status_matchers.h"
#include "googlesql/public/analyzer_options.h"
#include "googlesql/public/analyzer_output_properties.h"
#include "googlesql/public/id_string.h"
#include "googlesql/public/language_options.h"
#include "googlesql/public/rewriter_interface.h"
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
#include "googlesql/resolved_ast/resolved_node.h"
#include "googlesql/resolved_ast/validator.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "googlesql/base/status_macros.h"
#include "absl/status/statusor.h"

namespace googlesql {
namespace {

using ::testing::NotNull;

LanguageOptions MakeLanguageOptions() {
  LanguageOptions options;
  options.EnableMaximumLanguageFeaturesForDevelopment();
  return options;
}

class DeleteWithJoinRewriterTest : public testing::Test {
 protected:
  DeleteWithJoinRewriterTest()
      : column_factory_(/*max_seen_col_id=*/0, id_string_pool_,
                        column_id_sequence_),
        catalog_("catalog", &type_factory_),
        target_table_("target", {{"id", types::Int64Type()}}),
        source_table_("source", {{"id", types::Int64Type()}}),
        validator_(MakeLanguageOptions()) {}

  absl::StatusOr<std::unique_ptr<const ResolvedTableScan>> MakeSourceScan() {
    return ResolvedTableScanBuilder()
        .set_table(&source_table_)
        .add_column_list(
            column_factory_.MakeCol("source", "id", types::Int64Type()))
        .add_column_index_list(0)
        .Build();
  }

  absl::StatusOr<std::unique_ptr<const ResolvedDeleteStmt>> MakeDeleteStmt(
      const SimpleTable* table,
      std::unique_ptr<const ResolvedScan> using_scan) {
    ResolvedColumn target_col =
        column_factory_.MakeCol(table->Name(), "id", types::Int64Type());
    GOOGLESQL_ASSIGN_OR_RETURN(std::unique_ptr<const ResolvedTableScan> table_scan,
                     ResolvedTableScanBuilder()
                         .set_table(table)
                         .add_column_list(target_col)
                         .add_column_index_list(0)
                         .Build());
    return ResolvedDeleteStmtBuilder()
        .set_table_scan(std::move(table_scan))
        .add_column_access_list(ResolvedStatementEnums::READ)
        .set_using_scan(std::move(using_scan))
        .set_where_expr(MakeResolvedLiteral(Value::Bool(true)))
        .Build();
  }

  // Builds a valid `ResolvedGeneralizedQueryStmt` containing two chained
  // `ResolvedDeleteScan`s (`outer_scan` reading from `inner_scan`).
  absl::StatusOr<std::unique_ptr<const ResolvedGeneralizedQueryStmt>>
  MakeChainedDeleteScanStmt() {
    GOOGLESQL_ASSIGN_OR_RETURN(std::unique_ptr<const ResolvedTableScan> input_scan,
                     MakeSourceScan());
    const ResolvedColumn input_col = input_scan->column_list(0);

    GOOGLESQL_ASSIGN_OR_RETURN(
        std::unique_ptr<const ResolvedDeleteStmt> inner_stmt,
        MakeDeleteStmt(&target_table_, /*using_scan=*/std::move(input_scan)));
    std::unique_ptr<const ResolvedDeleteScan> inner_scan =
        MakeResolvedDeleteScan({input_col}, std::move(inner_stmt));

    GOOGLESQL_ASSIGN_OR_RETURN(
        std::unique_ptr<const ResolvedDeleteStmt> outer_stmt,
        MakeDeleteStmt(&target_table_, /*using_scan=*/std::move(inner_scan)));
    std::unique_ptr<const ResolvedDeleteScan> outer_scan =
        MakeResolvedDeleteScan({input_col}, std::move(outer_stmt));

    return MakeResolvedGeneralizedQueryStmt(
        MakeResolvedOutputSchema(
            MakeNodeVector(MakeResolvedOutputColumn("id", input_col)),
            /*is_value_table=*/false),
        std::move(outer_scan));
  }

  googlesql_base::SequenceNumber column_id_sequence_;
  IdStringPool id_string_pool_;
  ColumnFactory column_factory_;
  TypeFactory type_factory_;
  SimpleCatalog catalog_;
  SimpleTable target_table_;
  SimpleTable source_table_;
  AnalyzerOptions analyzer_options_;
  AnalyzerOutputProperties output_properties_;
  Validator validator_;
};

TEST_F(DeleteWithJoinRewriterTest, SkipsChainedDeleteScans) {
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(std::unique_ptr<const ResolvedGeneralizedQueryStmt> stmt,
                       MakeChainedDeleteScanStmt());
  GOOGLESQL_ASSERT_OK(validator_.ValidateResolvedStatement(stmt.get()));
  const std::string expected_debug_string = stmt->DebugString();

  GOOGLESQL_ASSERT_OK_AND_ASSIGN(std::unique_ptr<const ResolvedNode> rewritten,
                       GetDeleteWithJoinRewriter()->Rewrite(
                           analyzer_options_, std::move(stmt), catalog_,
                           type_factory_, output_properties_));
  ASSERT_TRUE(rewritten->Is<ResolvedGeneralizedQueryStmt>());
  GOOGLESQL_EXPECT_OK(validator_.ValidateResolvedStatement(
      rewritten->GetAs<ResolvedGeneralizedQueryStmt>()));
  EXPECT_EQ(rewritten->DebugString(), expected_debug_string);
}

TEST_F(DeleteWithJoinRewriterTest, SkipsDeleteStmtWithoutUsingScan) {
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(std::unique_ptr<const ResolvedDeleteStmt> stmt,
                       MakeDeleteStmt(&target_table_, /*using_scan=*/nullptr));
  GOOGLESQL_ASSERT_OK(validator_.ValidateResolvedStatement(stmt.get()));
  const std::string expected_debug_string = stmt->DebugString();

  GOOGLESQL_ASSERT_OK_AND_ASSIGN(std::unique_ptr<const ResolvedNode> rewritten,
                       GetDeleteWithJoinRewriter()->Rewrite(
                           analyzer_options_, std::move(stmt), catalog_,
                           type_factory_, output_properties_));
  ASSERT_TRUE(rewritten->Is<ResolvedDeleteStmt>());
  GOOGLESQL_EXPECT_OK(validator_.ValidateResolvedStatement(
      rewritten->GetAs<ResolvedDeleteStmt>()));
  EXPECT_EQ(rewritten->DebugString(), expected_debug_string);
}

TEST_F(DeleteWithJoinRewriterTest, SkipsNestedDeleteInsideUpdateStmt) {
  const Type* array_type = nullptr;
  GOOGLESQL_ASSERT_OK(type_factory_.MakeArrayType(types::Int64Type(), &array_type));
  const SimpleTable array_table("array_target", {{"items", array_type}});
  const ResolvedColumn target_col =
      column_factory_.MakeCol("array_target", "items", array_type);
  const ResolvedColumn element_col =
      column_factory_.MakeCol("$element", "item", types::Int64Type());

  GOOGLESQL_ASSERT_OK_AND_ASSIGN(std::unique_ptr<const ResolvedTableScan> table_scan,
                       ResolvedTableScanBuilder()
                           .set_table(&array_table)
                           .add_column_list(target_col)
                           .add_column_index_list(0)
                           .Build());
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<const ResolvedDeleteStmt> nested_delete_stmt,
      ResolvedDeleteStmtBuilder()
          .set_where_expr(MakeResolvedLiteral(Value::Bool(true)))
          .Build());
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<const ResolvedUpdateItem> update_item,
      ResolvedUpdateItemBuilder()
          .set_target(MakeResolvedColumnRef(target_col.type(), target_col,
                                            /*is_correlated=*/false))
          .set_element_column(MakeResolvedColumnHolder(element_col))
          .add_delete_list(std::move(nested_delete_stmt))
          .Build());
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<const ResolvedUpdateStmt> update_stmt,
      ResolvedUpdateStmtBuilder()
          .set_table_scan(std::move(table_scan))
          .set_where_expr(MakeResolvedLiteral(Value::Bool(true)))
          .add_update_item_list(std::move(update_item))
          .add_column_access_list(ResolvedStatementEnums::WRITE)
          .Build());
  GOOGLESQL_ASSERT_OK(validator_.ValidateResolvedStatement(update_stmt.get()));
  const std::string expected_debug_string = update_stmt->DebugString();

  GOOGLESQL_ASSERT_OK_AND_ASSIGN(std::unique_ptr<const ResolvedNode> rewritten,
                       GetDeleteWithJoinRewriter()->Rewrite(
                           analyzer_options_, std::move(update_stmt), catalog_,
                           type_factory_, output_properties_));
  ASSERT_TRUE(rewritten->Is<ResolvedUpdateStmt>());
  GOOGLESQL_EXPECT_OK(validator_.ValidateResolvedStatement(
      rewritten->GetAs<ResolvedUpdateStmt>()));
  EXPECT_EQ(rewritten->DebugString(), expected_debug_string);
}

TEST_F(DeleteWithJoinRewriterTest, RewritesTopLevelDeleteWithUsing) {
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(std::unique_ptr<const ResolvedTableScan> using_scan,
                       MakeSourceScan());
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<const ResolvedDeleteStmt> delete_stmt,
      MakeDeleteStmt(&target_table_, /*using_scan=*/std::move(using_scan)));
  GOOGLESQL_ASSERT_OK(validator_.ValidateResolvedStatement(delete_stmt.get()));

  GOOGLESQL_ASSERT_OK_AND_ASSIGN(std::unique_ptr<const ResolvedNode> rewritten,
                       GetDeleteWithJoinRewriter()->Rewrite(
                           analyzer_options_, std::move(delete_stmt), catalog_,
                           type_factory_, output_properties_));
  ASSERT_TRUE(rewritten->Is<ResolvedDeleteStmt>());
  const auto* rewritten_delete = rewritten->GetAs<ResolvedDeleteStmt>();
  GOOGLESQL_EXPECT_OK(validator_.ValidateResolvedStatement(rewritten_delete));
  EXPECT_EQ(rewritten_delete->using_scan(), nullptr);
  ASSERT_THAT(rewritten_delete->where_expr(), NotNull());
  EXPECT_TRUE(rewritten_delete->where_expr()->Is<ResolvedSubqueryExpr>());
}

}  // namespace
}  // namespace googlesql

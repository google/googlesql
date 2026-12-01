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

#include "googlesql/common/sql_function_utils.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "googlesql/base/testing/status_matchers.h"  
#include "googlesql/public/analyzer.h"
#include "googlesql/public/analyzer_options.h"
#include "googlesql/public/analyzer_output.h"
#include "googlesql/public/annotation/default_annotation_spec.h"
#include "googlesql/public/builtin_function_options.h"
#include "googlesql/public/function.h"
#include "googlesql/public/function_signature.h"
#include "googlesql/public/id_string.h"
#include "googlesql/public/options.pb.h"
#include "googlesql/public/parse_resume_location.h"
#include "googlesql/public/simple_catalog.h"
#include "googlesql/public/sql_function.h"
#include "googlesql/public/templated_sql_function.h"
#include "googlesql/public/types/annotation.h"
#include "googlesql/public/types/simple_value.h"
#include "googlesql/public/types/type_factory.h"
#include "googlesql/public/value.h"
#include "googlesql/resolved_ast/resolved_ast.h"
#include "googlesql/resolved_ast/resolved_ast_builder.h"
#include "googlesql/resolved_ast/resolved_column.h"
#include "googlesql/resolved_ast/resolved_node.h"
#include "googlesql/resolved_ast/resolved_node_kind.pb.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "absl/status/status.h"
#include "absl/strings/string_view.h"

namespace googlesql {
namespace {

using ::testing::ElementsAre;
using ::testing::Eq;
using ::testing::FieldsAre;
using ::testing::HasSubstr;
using ::testing::Optional;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;

class FakeSQLFunctionInterface : public SQLFunctionInterface {
 public:
  FakeSQLFunctionInterface(absl::string_view name, Mode mode,
                           const ResolvedExpr* expr,
                           std::vector<std::string> arg_names,
                           const AggregateExpressionList* agg_exprs = nullptr)
      : SQLFunctionInterface(
            name, "fake_group", mode,
            {FunctionSignature(types::Int64Type(), {},
                               /*context_id=*/static_cast<int64_t>(0))},
            FunctionOptions()),
        expr_(expr),
        arg_names_(std::move(arg_names)),
        agg_exprs_(agg_exprs) {}

  const ResolvedExpr* FunctionExpression() const override { return expr_; }
  std::vector<std::string> GetArgumentNames() const override {
    return arg_names_;
  }
  const AggregateExpressionList* aggregate_expression_list() const override {
    return agg_exprs_;
  }

 private:
  const ResolvedExpr* expr_;
  std::vector<std::string> arg_names_;
  const AggregateExpressionList* agg_exprs_;
};

FunctionSignature MakeInt64Signature(int num_args) {
  FunctionArgumentTypeList arg_types;
  arg_types.reserve(num_args);
  for (int i = 0; i < num_args; ++i) {
    arg_types.emplace_back(types::Int64Type());
  }
  return FunctionSignature(types::Int64Type(), arg_types,
                           /*context_id=*/static_cast<int64_t>(0));
}

SQLFunctionInterface::AggregateExpressionList MakeSingleAggregateExprList(
    IdStringPool& pool, int64_t literal_value) {
  SQLFunctionInterface::AggregateExpressionList agg_list;
  ResolvedColumn col(1, pool.Make("$agg"), pool.Make("$agg1"),
                     types::Int64Type());
  agg_list.push_back(MakeResolvedComputedColumn(
      col, MakeResolvedLiteral(Value::Int64(literal_value))));
  return agg_list;
}

TEST(SqlFunctionUtilsTest, IsSqlDefined) {
  EXPECT_FALSE(IsSqlDefined(nullptr));

  Function non_sql_scalar("non_sql_scalar", "test_group", Function::SCALAR,
                          {MakeInt64Signature(0)}, FunctionOptions());
  Function non_sql_agg("non_sql_agg", "test_group", Function::AGGREGATE,
                       {MakeInt64Signature(0)}, FunctionOptions());
  EXPECT_FALSE(IsSqlDefined(&non_sql_scalar));
  EXPECT_FALSE(IsSqlDefined(&non_sql_agg));

  std::unique_ptr<const ResolvedExpr> decl_body =
      MakeResolvedLiteral(Value::Int64(1));
  IdStringPool pool;
  SQLFunctionInterface::AggregateExpressionList decl_agg_list =
      MakeSingleAggregateExprList(pool, 10);

  FakeSQLFunctionInterface custom_sql_fn("custom_sql", Function::SCALAR,
                                         decl_body.get(), {"a"});
  EXPECT_TRUE(IsSqlDefined(&custom_sql_fn));

  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<SQLFunction> scalar_sql_fn,
      SQLFunction::Create({"scalar_sql"}, Function::SCALAR,
                          MakeInt64Signature(1), FunctionOptions(),
                          decl_body.get(), {"x"}));
  EXPECT_TRUE(IsSqlDefined(scalar_sql_fn.get()));

  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<SQLFunction> agg_sql_fn,
      SQLFunction::Create({"agg_sql"}, Function::AGGREGATE,
                          MakeInt64Signature(1), FunctionOptions(),
                          decl_body.get(), {"x"}, &decl_agg_list));
  EXPECT_TRUE(IsSqlDefined(agg_sql_fn.get()));

  TemplatedSQLFunction templated_scalar(
      {"templated_scalar"}, MakeInt64Signature(1), {"x"},
      ParseResumeLocation::FromStringView("f", "x"), Function::SCALAR,
      FunctionOptions());
  TemplatedSQLFunction templated_agg(
      {"templated_agg"}, MakeInt64Signature(1), {"x"},
      ParseResumeLocation::FromStringView("f", "SUM(x)"), Function::AGGREGATE,
      FunctionOptions());
  EXPECT_TRUE(IsSqlDefined(&templated_scalar));
  EXPECT_TRUE(IsSqlDefined(&templated_agg));
}

TEST(SqlFunctionUtilsTest, GetSqlFunctionArgumentNames) {
  EXPECT_THAT(GetSqlFunctionArgumentNames(nullptr),
              StatusIs(absl::StatusCode::kInternal));

  Function non_sql("non_sql", "test_group", Function::SCALAR,
                   {MakeInt64Signature(1)}, FunctionOptions());
  EXPECT_THAT(GetSqlFunctionArgumentNames(&non_sql),
              StatusIs(absl::StatusCode::kInternal));

  std::unique_ptr<const ResolvedExpr> decl_body =
      MakeResolvedLiteral(Value::Int64(1));
  FakeSQLFunctionInterface custom_sql_fn("custom_sql", Function::SCALAR,
                                         decl_body.get(), {"arg1", "arg2"});
  EXPECT_THAT(GetSqlFunctionArgumentNames(&custom_sql_fn),
              IsOkAndHolds(ElementsAre("arg1", "arg2")));

  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<SQLFunction> sql_fn,
      SQLFunction::Create({"scalar_sql"}, Function::SCALAR,
                          MakeInt64Signature(2), FunctionOptions(),
                          decl_body.get(), {"a", "b"}));
  EXPECT_THAT(GetSqlFunctionArgumentNames(sql_fn.get()),
              IsOkAndHolds(ElementsAre("a", "b")));

  TemplatedSQLFunction templated_fn(
      {"templated_sql"}, MakeInt64Signature(2), {"p", "q"},
      ParseResumeLocation::FromStringView("f", "p + q"), Function::SCALAR,
      FunctionOptions());
  EXPECT_THAT(GetSqlFunctionArgumentNames(&templated_fn),
              IsOkAndHolds(ElementsAre("p", "q")));
}

TEST(SqlFunctionUtilsTest, ExtractSqlFunctionBodyInfoNonSqlOrNull) {
  EXPECT_THAT(ExtractSqlFunctionBodyInfo(/*function=*/nullptr,
                                         /*function_call_info=*/nullptr),
              IsOkAndHolds(Eq(std::nullopt)));

  FunctionSignature sig = MakeInt64Signature(0);
  Function non_sql_scalar("non_sql_scalar", "test_group", Function::SCALAR,
                          {sig}, FunctionOptions());
  Function non_sql_agg("non_sql_agg", "test_group", Function::AGGREGATE, {sig},
                       FunctionOptions());

  EXPECT_THAT(ExtractSqlFunctionBodyInfo(&non_sql_scalar,
                                         /*function_call_info=*/nullptr),
              IsOkAndHolds(Eq(std::nullopt)));

  GOOGLESQL_ASSERT_OK_AND_ASSIGN(std::unique_ptr<const ResolvedFunctionCall> scalar_call,
                       ResolvedFunctionCallBuilder()
                           .set_type(types::Int64Type())
                           .set_function(&non_sql_scalar)
                           .set_signature(sig)
                           .Build());
  EXPECT_THAT(ExtractSqlFunctionBodyInfo(*scalar_call),
              IsOkAndHolds(Eq(std::nullopt)));
  const ResolvedFunctionCallBase& scalar_base = *scalar_call;
  EXPECT_THAT(ExtractSqlFunctionBodyInfo(scalar_base),
              IsOkAndHolds(Eq(std::nullopt)));

  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<const ResolvedAggregateFunctionCall> agg_call,
      ResolvedAggregateFunctionCallBuilder()
          .set_type(types::Int64Type())
          .set_function(&non_sql_agg)
          .set_signature(sig)
          .Build());
  EXPECT_THAT(ExtractSqlFunctionBodyInfo(*agg_call),
              IsOkAndHolds(Eq(std::nullopt)));
  const ResolvedFunctionCallBase& agg_base = *agg_call;
  EXPECT_THAT(ExtractSqlFunctionBodyInfo(agg_base),
              IsOkAndHolds(Eq(std::nullopt)));

  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<const ResolvedAnalyticFunctionCall> analytic_call,
      ResolvedAnalyticFunctionCallBuilder()
          .set_type(types::Int64Type())
          .set_function(&non_sql_agg)
          .set_signature(sig)
          .set_window_frame(nullptr)
          .Build());
  const ResolvedFunctionCallBase& analytic_base = *analytic_call;
  EXPECT_THAT(ExtractSqlFunctionBodyInfo(analytic_base),
              IsOkAndHolds(Eq(std::nullopt)));
}

TEST(SqlFunctionUtilsTest, ExtractSqlFunctionBodyInfoCustomInterface) {
  std::unique_ptr<const ResolvedExpr> decl_body =
      MakeResolvedLiteral(Value::Int64(11));
  IdStringPool pool;
  SQLFunctionInterface::AggregateExpressionList decl_agg_list =
      MakeSingleAggregateExprList(pool, 110);
  FakeSQLFunctionInterface custom_sql_fn("custom_sql", Function::AGGREGATE,
                                         decl_body.get(), {"x"},
                                         &decl_agg_list);

  EXPECT_THAT(
      ExtractSqlFunctionBodyInfo(&custom_sql_fn,
                                 /*function_call_info=*/nullptr),
      IsOkAndHolds(Optional(FieldsAre(decl_body.get(), &decl_agg_list))));

  std::unique_ptr<const ResolvedExpr> re_resolved_body =
      MakeResolvedLiteral(Value::Int64(22));
  const ResolvedExpr* expected_body = re_resolved_body.get();
  auto call_info = std::make_shared<TemplatedSQLFunctionCall>(
      std::move(re_resolved_body), MakeSingleAggregateExprList(pool, 220));
  EXPECT_THAT(ExtractSqlFunctionBodyInfo(&custom_sql_fn, call_info.get()),
              IsOkAndHolds(Optional(FieldsAre(
                  expected_body, &call_info->aggregate_expression_list()))));
}

TEST(SqlFunctionUtilsTest, ExtractSqlFunctionBodyInfoConcreteScalar) {
  FunctionSignature sig = MakeInt64Signature(2);
  std::unique_ptr<const ResolvedExpr> decl_body =
      MakeResolvedLiteral(Value::Int64(42));
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<SQLFunction> sql_fn,
      SQLFunction::Create({"scalar_sql"}, Function::SCALAR, sig,
                          FunctionOptions(), decl_body.get(), {"x", "y"}));

  GOOGLESQL_ASSERT_OK_AND_ASSIGN(std::unique_ptr<const ResolvedFunctionCall> call,
                       ResolvedFunctionCallBuilder()
                           .set_type(types::Int64Type())
                           .set_function(sql_fn.get())
                           .set_signature(sig)
                           .Build());

  EXPECT_THAT(ExtractSqlFunctionBodyInfo(*call),
              IsOkAndHolds(Optional(FieldsAre(decl_body.get(), nullptr))));

  const ResolvedFunctionCallBase& base_call = *call;
  EXPECT_THAT(ExtractSqlFunctionBodyInfo(base_call),
              IsOkAndHolds(Optional(FieldsAre(decl_body.get(), nullptr))));
}

TEST(SqlFunctionUtilsTest, ExtractSqlFunctionBodyInfoConcreteAggregate) {
  FunctionSignature sig = MakeInt64Signature(1);
  std::unique_ptr<const ResolvedExpr> decl_body =
      MakeResolvedLiteral(Value::Int64(7));
  IdStringPool pool;
  SQLFunctionInterface::AggregateExpressionList decl_agg_list =
      MakeSingleAggregateExprList(pool, 70);
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<SQLFunction> sql_fn,
      SQLFunction::Create({"agg_sql"}, Function::AGGREGATE, sig,
                          FunctionOptions(), decl_body.get(), {"x"},
                          &decl_agg_list));

  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<const ResolvedAggregateFunctionCall> call,
      ResolvedAggregateFunctionCallBuilder()
          .set_type(types::Int64Type())
          .set_function(sql_fn.get())
          .set_signature(sig)
          .Build());

  EXPECT_THAT(
      ExtractSqlFunctionBodyInfo(*call),
      IsOkAndHolds(Optional(FieldsAre(decl_body.get(), &decl_agg_list))));

  const ResolvedFunctionCallBase& base_call = *call;
  EXPECT_THAT(
      ExtractSqlFunctionBodyInfo(base_call),
      IsOkAndHolds(Optional(FieldsAre(decl_body.get(), &decl_agg_list))));
}

TEST(SqlFunctionUtilsTest,
     ExtractSqlFunctionBodyInfoPrefersReResolvedScalarBody) {
  FunctionSignature sig = MakeInt64Signature(1);
  std::unique_ptr<const ResolvedExpr> decl_body =
      MakeResolvedLiteral(Value::Int64(1));
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<SQLFunction> sql_fn,
      SQLFunction::Create({"scalar_sql"}, Function::SCALAR, sig,
                          FunctionOptions(), decl_body.get(), {"x"}));

  std::unique_ptr<const ResolvedExpr> re_resolved_body =
      MakeResolvedLiteral(Value::Int64(99));
  const ResolvedExpr* expected_body = re_resolved_body.get();
  auto call_info = std::make_shared<TemplatedSQLFunctionCall>(
      std::move(re_resolved_body), /*aggregate_expr_list=*/
      SQLFunctionInterface::AggregateExpressionList());

  GOOGLESQL_ASSERT_OK_AND_ASSIGN(std::unique_ptr<const ResolvedFunctionCall> call,
                       ResolvedFunctionCallBuilder()
                           .set_type(types::Int64Type())
                           .set_function(sql_fn.get())
                           .set_signature(sig)
                           .set_function_call_info(call_info)
                           .Build());

  EXPECT_THAT(ExtractSqlFunctionBodyInfo(*call),
              IsOkAndHolds(Optional(FieldsAre(
                  expected_body, &call_info->aggregate_expression_list()))));
}

TEST(SqlFunctionUtilsTest,
     ExtractSqlFunctionBodyInfoPrefersReResolvedAggregateBody) {
  FunctionSignature sig = MakeInt64Signature(1);
  std::unique_ptr<const ResolvedExpr> decl_body =
      MakeResolvedLiteral(Value::Int64(1));
  IdStringPool pool;
  SQLFunctionInterface::AggregateExpressionList decl_agg_list =
      MakeSingleAggregateExprList(pool, 10);
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<SQLFunction> sql_fn,
      SQLFunction::Create({"agg_sql"}, Function::AGGREGATE, sig,
                          FunctionOptions(), decl_body.get(), {"x"},
                          &decl_agg_list));

  std::unique_ptr<const ResolvedExpr> re_resolved_body =
      MakeResolvedLiteral(Value::Int64(100));
  const ResolvedExpr* expected_body = re_resolved_body.get();
  auto call_info = std::make_shared<TemplatedSQLFunctionCall>(
      std::move(re_resolved_body), MakeSingleAggregateExprList(pool, 200));

  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<const ResolvedAggregateFunctionCall> call,
      ResolvedAggregateFunctionCallBuilder()
          .set_type(types::Int64Type())
          .set_function(sql_fn.get())
          .set_signature(sig)
          .set_function_call_info(call_info)
          .Build());

  EXPECT_THAT(ExtractSqlFunctionBodyInfo(*call),
              IsOkAndHolds(Optional(FieldsAre(
                  expected_body, &call_info->aggregate_expression_list()))));
}

class TestAnnotationSpec : public DefaultAnnotationSpec {
 public:
  static constexpr int kId =
      static_cast<int>(AnnotationKind::kSampleAnnotation);
  int Id() const override { return kId; }
};

TEST(SqlFunctionUtilsTest,
     ExtractSqlFunctionBodyInfoAnalyzedConcreteUdaUnannotatedAndAnnotated) {
  TypeFactory type_factory;
  TestAnnotationSpec annotation_spec;
  AnalyzerOptions options;
  options.mutable_language()->SetSupportsAllStatementKinds();
  options.mutable_language()->EnableMaximumLanguageFeatures();
  options.mutable_language()->EnableLanguageFeature(
      FEATURE_TYPE_ANNOTATIONS_ON_SQL_FUNCTION_ARGUMENTS);
  options.mutable_language()->EnableLanguageFeature(
      FEATURE_ALL_TYPE_ANNOTATIONS_ON_SQL_FUNCTION_ARGUMENTS);
  options.set_annotation_specs({&annotation_spec});
  // Keep SQL UDA calls un-inlined so we can inspect the resolved call nodes.
  options.set_enabled_rewrites({});

  SimpleCatalog catalog("test_catalog", &type_factory);
  catalog.AddBuiltinFunctions(BuiltinFunctionOptions(options.language()));

  std::unique_ptr<AnnotationMap> mutable_annotation_map =
      AnnotationMap::Create(types::Int64Type());
  mutable_annotation_map->SetAnnotation(TestAnnotationSpec::kId,
                                        SimpleValue::String("custom_tag"));
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      const AnnotationMap* annotation_map,
      type_factory.TakeOwnership(std::move(mutable_annotation_map)));

  SimpleTable table("t");
  GOOGLESQL_ASSERT_OK(table.AddColumn(
      std::make_unique<SimpleColumn>("t", "plain_col", types::Int64Type())));
  GOOGLESQL_ASSERT_OK(table.AddColumn(std::make_unique<SimpleColumn>(
      "t", "annotated_col",
      AnnotatedType(types::Int64Type(), annotation_map))));
  catalog.AddTable(&table);

  std::unique_ptr<const AnalyzerOutput> create_output;
  GOOGLESQL_ASSERT_OK(
      AnalyzeStatement("CREATE AGGREGATE FUNCTION my_uda(x INT64) AS (MAX(x))",
                       options, &catalog, &type_factory, &create_output));
  const auto* create_stmt =
      create_output->resolved_statement()->GetAs<ResolvedCreateFunctionStmt>();
  ASSERT_NE(create_stmt, nullptr);

  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<SQLFunction> sql_fn,
      SQLFunction::Create(
          create_stmt->name_path(), Function::AGGREGATE,
          create_stmt->signature(), FunctionOptions(),
          create_stmt->function_expression(), create_stmt->argument_name_list(),
          &create_stmt->aggregate_expression_list(),
          ParseResumeLocation::FromStringView("test", create_stmt->code())));
  // Verify the concrete UDA has both a pre-resolved body and aggregate list.
  ASSERT_NE(sql_fn->FunctionExpression(), nullptr);
  ASSERT_NE(sql_fn->aggregate_expression_list(), nullptr);
  ASSERT_FALSE(sql_fn->aggregate_expression_list()->empty());
  catalog.AddFunction(sql_fn.get());

  auto analyze_and_get_uda_call =
      [&](absl::string_view query,
          std::unique_ptr<const AnalyzerOutput>& output)
      -> const ResolvedAggregateFunctionCall* {
    GOOGLESQL_EXPECT_OK(
        AnalyzeStatement(query, options, &catalog, &type_factory, &output));
    if (output == nullptr || output->resolved_statement() == nullptr) {
      return nullptr;
    }
    std::vector<const ResolvedNode*> agg_calls;
    output->resolved_statement()->GetDescendantsWithKinds(
        {RESOLVED_AGGREGATE_FUNCTION_CALL}, &agg_calls);
    EXPECT_EQ(agg_calls.size(), 1);
    return agg_calls.empty()
               ? nullptr
               : agg_calls[0]->GetAs<ResolvedAggregateFunctionCall>();
  };

  // Call without annotated arguments uses the concrete declaration body.
  std::unique_ptr<const AnalyzerOutput> unannotated_output;
  const ResolvedAggregateFunctionCall* unannotated_call =
      analyze_and_get_uda_call("SELECT my_uda(plain_col) FROM t",
                               unannotated_output);
  ASSERT_NE(unannotated_call, nullptr);
  EXPECT_EQ(unannotated_call->function(), sql_fn.get());
  EXPECT_EQ(unannotated_call->function_call_info(), nullptr);
  EXPECT_THAT(
      ExtractSqlFunctionBodyInfo(*unannotated_call),
      IsOkAndHolds(Optional(FieldsAre(sql_fn->FunctionExpression(),
                                      sql_fn->aggregate_expression_list()))));

  // Call with an annotated argument triggers re-resolution and prefers the
  // attached TemplatedSQLFunctionCall body and aggregate expression list.
  std::unique_ptr<const AnalyzerOutput> annotated_output;
  const ResolvedAggregateFunctionCall* annotated_call =
      analyze_and_get_uda_call("SELECT my_uda(annotated_col) FROM t",
                               annotated_output);
  ASSERT_NE(annotated_call, nullptr);
  EXPECT_EQ(annotated_call->function(), sql_fn.get());
  ASSERT_NE(annotated_call->function_call_info(), nullptr);
  ASSERT_TRUE(
      annotated_call->function_call_info()->Is<TemplatedSQLFunctionCall>());
  const auto* templated_call =
      annotated_call->function_call_info()->GetAs<TemplatedSQLFunctionCall>();
  ASSERT_NE(templated_call->expr(), nullptr);
  EXPECT_NE(templated_call->expr(), sql_fn->FunctionExpression());
  EXPECT_NE(&templated_call->aggregate_expression_list(),
            sql_fn->aggregate_expression_list());
  ASSERT_FALSE(templated_call->aggregate_expression_list().empty());
  ASSERT_NE(templated_call->expr()->type_annotation_map(), nullptr);
  EXPECT_THAT(templated_call->expr()->type_annotation_map()->DebugString(),
              HasSubstr("custom_tag"));
  EXPECT_THAT(ExtractSqlFunctionBodyInfo(*annotated_call),
              IsOkAndHolds(Optional(
                  FieldsAre(templated_call->expr(),
                            &templated_call->aggregate_expression_list()))));
}

TEST(SqlFunctionUtilsTest, ExtractSqlFunctionBodyInfoTemplatedScalar) {
  FunctionSignature sig = MakeInt64Signature(2);
  TemplatedSQLFunction templated_fn(
      {"templated_scalar"}, sig, {"a", "b"},
      ParseResumeLocation::FromStringView("f", "a + b"), Function::SCALAR,
      FunctionOptions());

  std::unique_ptr<const ResolvedExpr> body =
      MakeResolvedLiteral(Value::Int64(5));
  const ResolvedExpr* expected_body = body.get();
  auto call_info = std::make_shared<TemplatedSQLFunctionCall>(
      std::move(body), SQLFunctionInterface::AggregateExpressionList());

  GOOGLESQL_ASSERT_OK_AND_ASSIGN(std::unique_ptr<const ResolvedFunctionCall> call,
                       ResolvedFunctionCallBuilder()
                           .set_type(types::Int64Type())
                           .set_function(&templated_fn)
                           .set_signature(sig)
                           .set_function_call_info(call_info)
                           .Build());

  EXPECT_THAT(ExtractSqlFunctionBodyInfo(*call),
              IsOkAndHolds(Optional(FieldsAre(
                  expected_body, &call_info->aggregate_expression_list()))));

  const ResolvedFunctionCallBase& base_call = *call;
  EXPECT_THAT(ExtractSqlFunctionBodyInfo(base_call),
              IsOkAndHolds(Optional(FieldsAre(
                  expected_body, &call_info->aggregate_expression_list()))));
}

TEST(SqlFunctionUtilsTest, ExtractSqlFunctionBodyInfoTemplatedAggregate) {
  FunctionSignature sig = MakeInt64Signature(1);
  TemplatedSQLFunction templated_fn(
      {"templated_agg"}, sig, {"x"},
      ParseResumeLocation::FromStringView("f", "SUM(x)"), Function::AGGREGATE,
      FunctionOptions());

  IdStringPool pool;
  std::unique_ptr<const ResolvedExpr> body =
      MakeResolvedLiteral(Value::Int64(8));
  const ResolvedExpr* expected_body = body.get();
  auto call_info = std::make_shared<TemplatedSQLFunctionCall>(
      std::move(body), MakeSingleAggregateExprList(pool, 80));

  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<const ResolvedAggregateFunctionCall> call,
      ResolvedAggregateFunctionCallBuilder()
          .set_type(types::Int64Type())
          .set_function(&templated_fn)
          .set_signature(sig)
          .set_function_call_info(call_info)
          .Build());

  EXPECT_THAT(ExtractSqlFunctionBodyInfo(*call),
              IsOkAndHolds(Optional(FieldsAre(
                  expected_body, &call_info->aggregate_expression_list()))));
}

TEST(SqlFunctionUtilsTest, ExtractSqlFunctionBodyInfoTemplatedMissingCallInfo) {
  FunctionSignature sig = MakeInt64Signature(1);
  TemplatedSQLFunction templated_fn(
      {"templated_scalar"}, sig, {"x"},
      ParseResumeLocation::FromStringView("f", "x"), Function::SCALAR,
      FunctionOptions());

  EXPECT_THAT(ExtractSqlFunctionBodyInfo(&templated_fn,
                                         /*function_call_info=*/nullptr),
              StatusIs(absl::StatusCode::kInternal));

  ResolvedFunctionCallInfo non_templated_info;
  EXPECT_THAT(ExtractSqlFunctionBodyInfo(&templated_fn, &non_templated_info),
              StatusIs(absl::StatusCode::kInternal));
}

TEST(SqlFunctionUtilsTest, ExtractSqlFunctionBodyInfoUnsupportedNodeKind) {
  FunctionSignature sig = MakeInt64Signature(1);
  std::unique_ptr<const ResolvedExpr> decl_body =
      MakeResolvedLiteral(Value::Int64(1));
  IdStringPool pool;
  SQLFunctionInterface::AggregateExpressionList decl_agg_list =
      MakeSingleAggregateExprList(pool, 10);
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<SQLFunction> agg_sql_fn,
      SQLFunction::Create({"agg_sql"}, Function::AGGREGATE, sig,
                          FunctionOptions(), decl_body.get(), {"x"},
                          &decl_agg_list));

  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<const ResolvedAnalyticFunctionCall> analytic_call,
      ResolvedAnalyticFunctionCallBuilder()
          .set_type(types::Int64Type())
          .set_function(agg_sql_fn.get())
          .set_signature(sig)
          .set_window_frame(nullptr)
          .Build());
  const ResolvedFunctionCallBase& base_call = *analytic_call;
  EXPECT_THAT(ExtractSqlFunctionBodyInfo(base_call),
              StatusIs(absl::StatusCode::kInternal));
}

}  // namespace
}  // namespace googlesql

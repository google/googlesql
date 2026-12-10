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

#include "googlesql/resolved_ast/resolved_ast_rewrite_visitor.h"

#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "googlesql/base/testing/status_matchers.h"
#include "googlesql/public/analyzer.h"
#include "googlesql/public/analyzer_output.h"
#include "googlesql/public/builtin_function.pb.h"
#include "googlesql/public/builtin_function_options.h"
#include "googlesql/public/function.h"
#include "googlesql/public/id_string.h"
#include "googlesql/public/language_options.h"
#include "googlesql/public/options.pb.h"
#include "googlesql/public/simple_catalog.h"
#include "googlesql/public/type.h"
#include "googlesql/public/types/annotation.h"
#include "googlesql/public/types/simple_value.h"
#include "googlesql/public/value.h"
#include "googlesql/resolved_ast/resolved_ast.h"
#include "googlesql/resolved_ast/resolved_ast_builder.h"
#include "googlesql/resolved_ast/resolved_ast_deep_copy_visitor.h"
#include "googlesql/resolved_ast/resolved_ast_visitor.h"
#include "googlesql/resolved_ast/resolved_column.h"
#include "googlesql/resolved_ast/resolved_node.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "googlesql/base/check.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/string_view.h"
#include "absl/types/span.h"
#include "googlesql/base/ret_check.h"
#include "googlesql/base/status.h"

namespace googlesql {

// This is a visitor that copies resolved ASTs and modifies the join type
// by incrementing the enum (e.g. INNER -> LEFT).
//
// This is an example of copy-then-mutate during a deep copy.
class ModifyJoinScanCopyVisitor : public ResolvedASTRewriteVisitor {
 private:
  absl::StatusOr<std::unique_ptr<const ResolvedNode>> PostVisitResolvedJoinScan(
      std::unique_ptr<const ResolvedJoinScan> node) override {
    ResolvedJoinScanBuilder builder = ToBuilder(std::move(node));

    ResolvedJoinScan::JoinType new_join_type =
        static_cast<ResolvedJoinScan::JoinType>((builder.join_type() + 1) % 4);

    return std::move(builder).set_join_type(new_join_type).Build();
  }
};

// This is a visitor that copies resolved ASTs and adds an explicit CAST
// around the WHERE clause.
//
// This is an example of the pop / recreate / push method of rewriting a node
// during copying.  The simpler method above is preferred.
class CastFilterScanCopyVisitor : public ResolvedASTRewriteVisitor {
 private:
  absl::StatusOr<std::unique_ptr<const ResolvedNode>>
  PostVisitResolvedFilterScan(
      std::unique_ptr<const ResolvedFilterScan> node) override {
    ResolvedFilterScanBuilder builder = ToBuilder(std::move(node));

    std::unique_ptr<const ResolvedExpr> filter_expr =
        builder.release_filter_expr();
    const Type* type = filter_expr->type();

    return std::move(builder)
        .set_filter_expr(ResolvedCastBuilder().set_type(type).set_expr(
            ResolvedCastBuilder()
                .set_type(types::StringType())
                .set_expr(std::move(filter_expr))))
        .Build();
  }
};

// This class will produce an error at the stated staged when
// it encounters a ResolvedLiteral of the given int value.
class ErrorCopyVisitor : public ResolvedASTRewriteVisitor {
 public:
  ErrorCopyVisitor(int pre_visit_error_value, int post_visit_error_value,
                   int wrong_type_error_value)
      : pre_visit_error_value_(pre_visit_error_value),
        post_visit_error_value_(post_visit_error_value),
        wrong_type_error_value_(wrong_type_error_value) {}

 private:
  absl::Status PreVisitResolvedLiteral(const ResolvedLiteral& node) override {
    if (node.value().type()->IsInteger() && !node.value().is_null() &&
        node.value().int64_value() == pre_visit_error_value_) {
      return absl::Status(absl::StatusCode::kCancelled, "pre visit error");
    }
    return absl::OkStatus();
  }
  absl::StatusOr<std::unique_ptr<const ResolvedNode>> PostVisitResolvedLiteral(
      std::unique_ptr<const ResolvedLiteral> node) override {
    if (node->value().type()->IsInteger() && !node->value().is_null() &&
        node->value().int64_value() == post_visit_error_value_) {
      return absl::Status(absl::StatusCode::kCancelled, "post visit error");
    }
    if (node->value().type()->IsInteger() && !node->value().is_null() &&
        node->value().int64_value() == wrong_type_error_value_) {
      // The actual type doesn't matter, but it doesn't share any class
      // hierarchy with ResolvedLiteral, so it's guaranteed to produce an
      // error when returned (except at top-level).
      return ResolvedObjectUnitBuilder().Build();
    }

    return node;
  }
  const int pre_visit_error_value_;
  const int post_visit_error_value_;
  const int wrong_type_error_value_;
};

class ResolvedASTRewriteVisitorTest : public ::testing::Test {
 protected:
  ResolvedASTRewriteVisitorTest() : catalog_("Test catalog", nullptr) {}

  void SetUp() override {
    // Must add GoogleSQL functions or the catalog will not be parsed properly.
    catalog_.AddBuiltinFunctions(
        BuiltinFunctionOptions::AllReleasedFunctions());

    // All tests will use this catalog, which defines the schema of the tables
    // that we are running SQL queries on. Set up a schema for all queries.

    // Add a table called adwords_impressions. Used for complex mock queries.
    catalog_.AddOwnedTable(new SimpleTable(
        "adwords_impressions",
        {
            {"campaign_id", type_factory_.get_string()},
            {"demographics_gender", type_factory_.get_string()},
            {"demographics_age_group", type_factory_.get_string()},
            {"company_id", type_factory_.get_string()},
            {"customer_id", type_factory_.get_string()},
        }));

    // Add a table called campaign. Used for complex mock queries.
    catalog_.AddOwnedTable(new SimpleTable(
        "campaign", {
                        {"campaign_id", type_factory_.get_string()},
                        {"campaign_name", type_factory_.get_string()},
                    }));

    // Add a table called gender. Used for complex mock queries.
    catalog_.AddOwnedTable(new SimpleTable(
        "gender", {
                      {"gender_id", type_factory_.get_string()},
                      {"gender_name", type_factory_.get_string()},
                  }));

    // Add a table called age_group. Used for complex mock queries.
    catalog_.AddOwnedTable(new SimpleTable(
        "age_group", {
                         {"age_group_id", type_factory_.get_string()},
                         {"age_group_name", type_factory_.get_string()},
                     }));

    // Add a table called Temp. Used for conversion test.
    catalog_.AddOwnedTable(new SimpleTable(
        "Temp", {
                    {"double_field", type_factory_.get_double()},
                    {"int32_field", type_factory_.get_int32()},
                }));

    // Must explicitly add analytic functions, or GoogleSQL parser will not
    // parse queries with analytics.
    options_.mutable_language()->EnableLanguageFeature(
        FEATURE_ANALYTIC_FUNCTIONS);
  }

  // Analyze <query> and then apply <visitor> to copy its resolved AST,
  // then return the copy.
  std::unique_ptr<const ResolvedNode> ApplyCopyVisitor(
      absl::string_view query, ResolvedASTRewriteVisitor* visitor);

  absl::StatusOr<std::unique_ptr<const ResolvedNode>> ApplyCopyVisitorImpl(
      absl::string_view query, ResolvedASTRewriteVisitor* visitor);

  // Create AST and deep copied AST for a given query. Verify that all
  // statuses work as expected and that the debug string matches.
  std::unique_ptr<const ResolvedNode> TestDeepCopyAST(absl::string_view query);
  std::unique_ptr<const ResolvedNode> TestModifyJoinScanCopyVisitor(
      absl::string_view query);
  std::unique_ptr<const ResolvedNode> TestCastFilterScanCopyVisitor(
      absl::string_view query);
  absl::Status TestErrorPropagationInVisitor(absl::string_view query,
                                             int pre_visit_error_value,
                                             int post_visit_error_value,
                                             int wrong_type_error_value);

  // Keeps the analyzer outputs from the tests alive without having to pass them
  // around. This is a vector because there are tests that analyze multiple
  // statements, and that need the outputs from those multiple analyses to
  // remain live at the same time.
  std::vector<std::unique_ptr<const AnalyzerOutput>> analyzer_outputs_;

  AnalyzerOptions options_;
  SimpleCatalog catalog_;
  TypeFactory type_factory_;
  IdStringPool id_string_pool_;
};

std::unique_ptr<const ResolvedNode>
ResolvedASTRewriteVisitorTest::TestDeepCopyAST(absl::string_view query) {
  // Parse query into AST.
  analyzer_outputs_.emplace_back();
  GOOGLESQL_EXPECT_OK(AnalyzeStatement(query, options_, &catalog_, &type_factory_,
                             &analyzer_outputs_.back()));

  const ResolvedNode* original = analyzer_outputs_.back()->resolved_statement();

  // Need to use deep copy visitor to get a mutable copy, since analyzer
  // output is const.
  absl::StatusOr<std::unique_ptr<ResolvedNode>> deep_copy =
      ResolvedASTDeepCopyVisitor::Copy(original);
  GOOGLESQL_CHECK_OK(deep_copy);

  // Create rewrite visitor.
  ResolvedASTRewriteVisitor visitor;
  // Accept the visitor on the resolved query.
  absl::StatusOr<std::unique_ptr<const ResolvedNode>> rewrite_copy =
      visitor.VisitAll<ResolvedNode>(std::move(deep_copy).value());
  GOOGLESQL_CHECK_OK(rewrite_copy);
  // Verify that the debug string matches.
  EXPECT_EQ(original->DebugString(), (*rewrite_copy)->DebugString());

  return std::move(rewrite_copy).value();
}

absl::StatusOr<std::unique_ptr<const ResolvedNode>>
ResolvedASTRewriteVisitorTest::ApplyCopyVisitorImpl(
    absl::string_view query, ResolvedASTRewriteVisitor* visitor) {
  // Parse query into AST.
  analyzer_outputs_.emplace_back();
  GOOGLESQL_EXPECT_OK(AnalyzeStatement(query, options_, &catalog_, &type_factory_,
                             &analyzer_outputs_.back()));

  const ResolvedNode* original = analyzer_outputs_.back()->resolved_statement();

  // Need to use deep copy visitor to get a mutable copy, since analyzer
  // output is const.
  absl::StatusOr<std::unique_ptr<ResolvedNode>> deep_copy =
      ResolvedASTDeepCopyVisitor::Copy(original);
  GOOGLESQL_CHECK_OK(deep_copy);

  // Accept the visitor on the resolved query.
  return visitor->VisitAll<ResolvedNode>(std::move(deep_copy).value());
}

std::unique_ptr<const ResolvedNode>
ResolvedASTRewriteVisitorTest::ApplyCopyVisitor(
    absl::string_view query, ResolvedASTRewriteVisitor* visitor) {
  absl::StatusOr<std::unique_ptr<const ResolvedNode>> rewrite_copy =
      ApplyCopyVisitorImpl(query, visitor);
  GOOGLESQL_CHECK_OK(rewrite_copy);

  // Return the copied tree.
  return std::move(rewrite_copy).value();
}

std::unique_ptr<const ResolvedNode>
ResolvedASTRewriteVisitorTest::TestModifyJoinScanCopyVisitor(
    absl::string_view query) {
  ModifyJoinScanCopyVisitor visitor;
  return ApplyCopyVisitor(query, &visitor);
}

std::unique_ptr<const ResolvedNode>
ResolvedASTRewriteVisitorTest::TestCastFilterScanCopyVisitor(
    absl::string_view query) {
  CastFilterScanCopyVisitor visitor;
  return ApplyCopyVisitor(query, &visitor);
}

absl::Status ResolvedASTRewriteVisitorTest::TestErrorPropagationInVisitor(
    absl::string_view query, int pre_visit_error_value,
    int post_visit_error_value, int wrong_type_error_value) {
  ErrorCopyVisitor visitor(pre_visit_error_value, post_visit_error_value,
                           wrong_type_error_value);
  return ApplyCopyVisitorImpl(query, &visitor).status();
}

TEST_F(ResolvedASTRewriteVisitorTest, DeepCopyASTTest) {
  // Test that we are able to perform deep copy of the AST with no errors
  // and a matching debug string.

  // Test query.
  const std::string input_sql = R"(
  SELECT adwords_impressions.company_id as aliased_company_id, gender_name,
         COUNT(gender_name)
  FROM gender
  JOIN adwords_impressions ON
       adwords_impressions.demographics_gender=gender.gender_id
  GROUP BY 1, 2
  HAVING COUNT(DISTINCT aliased_company_id) >= 50)";

  // Create AST deep copy and verify.
  TestDeepCopyAST(input_sql);
}

TEST_F(ResolvedASTRewriteVisitorTest, TestCopyASTTestComplex) {
  // Test that DeepCopy works for a more complex query.
  const std::string input_sql = R"(
      WITH companies AS (
      SELECT
        campaign_id,
        demographics_gender as gender_id,
        demographics_age_group as age_group_id,
        company_id,
        COUNT(*) AS imps
      FROM adwords_impressions
      WHERE customer_id = "999999"
      GROUP BY 1, 2, 3, 4
    ),
    campaign_totals AS (
      SELECT
        campaign_id,
        SUM(imps) AS campaign_impressions
      FROM companies
      GROUP BY 1
    ),
    report AS (
      SELECT
        campaign_id,
        gender_id,
        age_group_id,
        COUNT(*) AS companies,
        SUM(imps) AS impressions
      FROM companies
      GROUP BY 1, 2, 3
    )
    SELECT *, companies AS company_count
    FROM report
      LEFT JOIN campaign_totals USING (campaign_id)
      LEFT JOIN campaign USING (campaign_id)
      LEFT JOIN gender USING (gender_id)
      LEFT JOIN age_group  USING (age_group_id))";

  TestDeepCopyAST(input_sql);
}

TEST_F(ResolvedASTRewriteVisitorTest, TestCopyASTTestHint) {
  // Tests that it works for hints.
  const std::string input_sql = "select @{ key = 5 } 123";
  TestDeepCopyAST(input_sql);
}

TEST_F(ResolvedASTRewriteVisitorTest, TestModifyJoinScan) {
  // Tests that it updates the join type.
  const std::string input_sql =
      "SELECT a.double_field FROM Temp a JOIN Temp b USING (int32_field)";
  auto ast = TestModifyJoinScanCopyVisitor(input_sql);

  const std::string input_sql_modified =
      "SELECT a.double_field FROM Temp a LEFT JOIN Temp b USING (int32_field)";
  auto desired_ast = TestDeepCopyAST(input_sql_modified);

  ASSERT_EQ(ast->DebugString(), desired_ast->DebugString());
}

TEST_F(ResolvedASTRewriteVisitorTest, TestCastFilterScan) {
  // Tests that it updates the filter expression.
  const std::string input_sql =
      "SELECT double_field FROM Temp WHERE int32_field = 10";
  auto ast = TestCastFilterScanCopyVisitor(input_sql);

  const std::string input_sql_modified =
      "SELECT double_field FROM Temp WHERE "
      "CAST(CAST(int32_field = 10 AS STRING) AS BOOL)";
  auto desired_ast = TestDeepCopyAST(input_sql_modified);

  ASSERT_EQ(ast->DebugString(), desired_ast->DebugString());
}

TEST_F(ResolvedASTRewriteVisitorTest, TestErrorPropagation) {
  // Queries are expected to fail at specific stages.
  {
    const std::string input_sql = "SELECT 1";
    EXPECT_THAT(TestErrorPropagationInVisitor(input_sql, 1, 0, 0),
                absl_testing::StatusIs(absl::StatusCode::kCancelled,
                                          "pre visit error"));
    EXPECT_THAT(TestErrorPropagationInVisitor(input_sql, 0, 1, 0),
                absl_testing::StatusIs(absl::StatusCode::kCancelled,
                                          "post visit error"));
    EXPECT_THAT(TestErrorPropagationInVisitor(input_sql, 0, 0, 1),
                absl_testing::StatusIs(absl::StatusCode::kInternal));
  }
  {
    // Slightly more complicated.
    const std::string input_sql = "SELECT * from (select 5) where 1 + 1 = 1";
    EXPECT_THAT(TestErrorPropagationInVisitor(input_sql, 1, 0, 0),
                absl_testing::StatusIs(absl::StatusCode::kCancelled,
                                          "pre visit error"));
    EXPECT_THAT(TestErrorPropagationInVisitor(input_sql, 0, 1, 0),
                absl_testing::StatusIs(absl::StatusCode::kCancelled,
                                          "post visit error"));
    EXPECT_THAT(TestErrorPropagationInVisitor(input_sql, 0, 0, 1),
                absl_testing::StatusIs(absl::StatusCode::kInternal));
  }
}

TEST_F(ResolvedASTRewriteVisitorTest, TestOrderByNotRepropagated) {
  ResolvedColumn column;
  const SimpleTable t1{"t1"};

  auto scan = ResolvedLimitOffsetScanBuilder()
                  .add_column_list(column)
                  .set_offset(MakeResolvedLiteral(Value::Int64(1)))
                  .set_limit(MakeResolvedLiteral(Value::Int64(1)))
                  .set_input_scan(ResolvedTableScanBuilder()
                                      .add_column_list(column)
                                      .set_table(&t1)
                                      .set_is_ordered(true))
                  .Build()
                  .value();
  // Verify that the default behavior will be to propagate order from
  // the input scan.
  EXPECT_TRUE(scan->is_ordered());
  scan = ToBuilder(std::move(scan)).set_is_ordered(false).Build().value();
  // Now force it false.
  EXPECT_FALSE(scan->is_ordered());
  ResolvedASTRewriteVisitor identity_visitor;
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      auto new_scan,
      identity_visitor.VisitAll<ResolvedLimitOffsetScan>(std::move(scan)));

  EXPECT_FALSE(new_scan->is_ordered());
}

class VisitOrderInspectingVisitor : public ResolvedASTRewriteVisitor {
 public:
  absl::Status PreVisitResolvedFunctionCall(
      const ResolvedFunctionCall& call) override {
    GOOGLESQL_RET_CHECK_EQ(call.hint_list().size(), 1);

    full_hint_stack_.push_back(call.hint_list(0)->name());
    hint_stack_.push_back(call.hint_list(0)->name());
    return absl::OkStatus();
  }

  absl::StatusOr<std::unique_ptr<const ResolvedNode>>
  PostVisitResolvedFunctionCall(
      std::unique_ptr<const ResolvedFunctionCall> call) override {
    GOOGLESQL_RET_CHECK_EQ(call->hint_list().size(), 1);
    GOOGLESQL_RET_CHECK_EQ(call->hint_list(0)->name(), hint_stack_.back());
    hint_stack_.pop_back();

    return call;
  }

  std::vector<std::string> full_hint_stack_;
  std::vector<std::string> hint_stack_;
};

TEST_F(ResolvedASTRewriteVisitorTest, TestVisitOrder) {
  constexpr absl::string_view input_sql =
      R"(SELECT concat(
                  (select concat((select concat(1) @{C=1} )) @{B=1} )
                  ) @{A=1},
                concat(1) @{D=1})";
  std::unique_ptr<const AnalyzerOutput> analyzed;
  GOOGLESQL_ASSERT_OK(AnalyzeStatement(input_sql, options_, &catalog_, &type_factory_,
                             &analyzed));

  VisitOrderInspectingVisitor visitor;
  ApplyCopyVisitor(input_sql, &visitor);
  EXPECT_THAT(visitor.hint_stack_, testing::IsEmpty());
  EXPECT_THAT(visitor.full_hint_stack_,
              testing::ElementsAre("A", "B", "C", "D"));
}

// Extraction visitor that finds a ResolvedExpr and captures its
// type_annotation_map during traversal.
class AnnotationExtractorVisitor : public ResolvedASTVisitor {
 public:
  const AnnotationMap* type_annotation_map() const {
    return type_annotation_map_;
  }

 private:
  absl::Status DefaultVisit(const ResolvedNode* node) override {
    if (node->Is<ResolvedExpr>()) {
      const ResolvedExpr* expr = node->GetAs<ResolvedExpr>();
      if (expr->type_annotation_map() != nullptr) {
        type_annotation_map_ = expr->type_annotation_map();
      }
    }
    return ResolvedASTVisitor::DefaultVisit(node);
  }

  const AnnotationMap* type_annotation_map_ = nullptr;
};

// Verifies that a default identity copy visitor preserves the collation
// annotation map on ResolvedExpr nodes (such as literals).
TEST_F(ResolvedASTRewriteVisitorTest, PreservesCollationAnnotation) {
  options_.mutable_language()->EnableLanguageFeature(
      FEATURE_ANNOTATION_FRAMEWORK);
  options_.mutable_language()->EnableLanguageFeature(FEATURE_COLLATION_SUPPORT);
  const std::string input_sql = "SELECT COLLATE('test_string', 'und:ci')";

  SimpleCatalog local_catalog("Local", nullptr);
  local_catalog.AddBuiltinFunctions(
      BuiltinFunctionOptions(options_.language()));

  std::unique_ptr<const AnalyzerOutput> analyzed;
  GOOGLESQL_ASSERT_OK(AnalyzeStatement(input_sql, options_, &local_catalog,
                             &type_factory_, &analyzed));

  AnnotationExtractorVisitor original_extractor;
  GOOGLESQL_ASSERT_OK(analyzed->resolved_statement()->Accept(&original_extractor));
  ASSERT_NE(original_extractor.type_annotation_map(), nullptr);

  ResolvedASTRewriteVisitor identity_visitor;
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<ResolvedNode> deep_copy,
      ResolvedASTDeepCopyVisitor::Copy(analyzed->resolved_statement()));
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<const ResolvedNode> rewritten_copy,
      identity_visitor.VisitAll<ResolvedNode>(std::move(deep_copy)));

  AnnotationExtractorVisitor copy_extractor;
  GOOGLESQL_ASSERT_OK(rewritten_copy->Accept(&copy_extractor));
  ASSERT_NE(copy_extractor.type_annotation_map(), nullptr);
  EXPECT_TRUE(copy_extractor.type_annotation_map()->Equals(
      *original_extractor.type_annotation_map()));
}

// Visitor that overrides PostVisitAnnotatedType to modify the type annotation
// map on all string types.
class CollationRewriterVisitor : public ResolvedASTRewriteVisitor {
 public:
  explicit CollationRewriterVisitor(const AnnotationMap* target_annotation)
      : target_annotation_(target_annotation) {}

 private:
  absl::StatusOr<AnnotatedType> PostVisitAnnotatedType(
      const Type* type,
      std::optional<const AnnotationMap*> annotation_map) override {
    if (type->IsString() && annotation_map.has_value()) {
      return AnnotatedType(type, target_annotation_);
    }
    return AnnotatedType(type, annotation_map.value_or(nullptr));
  }

  const AnnotationMap* target_annotation_;
};

// Verifies that custom visitors can override PostVisitAnnotatedType to inject
// or modify type annotation maps.
TEST_F(ResolvedASTRewriteVisitorTest, RewritesCollationAnnotation) {
  options_.mutable_language()->EnableLanguageFeature(
      FEATURE_ANNOTATION_FRAMEWORK);
  options_.mutable_language()->EnableLanguageFeature(FEATURE_COLLATION_SUPPORT);
  const std::string input_sql = "SELECT 'test_string'";
  std::unique_ptr<const AnalyzerOutput> analyzed;
  GOOGLESQL_ASSERT_OK(AnalyzeStatement(input_sql, options_, &catalog_, &type_factory_,
                             &analyzed));

  std::unique_ptr<AnnotationMap> target_annotation =
      AnnotationMap::Create(types::StringType());
  target_annotation->SetAnnotation(static_cast<int>(AnnotationKind::kCollation),
                                   SimpleValue::String("und:ci"));

  CollationRewriterVisitor visitor(target_annotation.get());
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<ResolvedNode> deep_copy,
      ResolvedASTDeepCopyVisitor::Copy(analyzed->resolved_statement()));
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(std::unique_ptr<const ResolvedNode> rewritten_copy,
                       visitor.VisitAll<ResolvedNode>(std::move(deep_copy)));

  AnnotationExtractorVisitor copy_extractor;
  GOOGLESQL_ASSERT_OK(rewritten_copy->Accept(&copy_extractor));
  ASSERT_NE(copy_extractor.type_annotation_map(), nullptr);
  EXPECT_TRUE(copy_extractor.type_annotation_map()->Equals(*target_annotation));
}

// Visitor that overrides PostVisitAnnotatedType to return annotations
// even when they are not supported (i.e. annotation_map is nullopt).
class BadTypeRewriterVisitor : public ResolvedASTRewriteVisitor {
 public:
  explicit BadTypeRewriterVisitor(const AnnotationMap* target_annotation)
      : target_annotation_(target_annotation) {}

 private:
  absl::StatusOr<AnnotatedType> PostVisitAnnotatedType(
      const Type* type,
      std::optional<const AnnotationMap*> annotation_map) override {
    // Always return annotations.
    return AnnotatedType(type, target_annotation_);
  }

  const AnnotationMap* target_annotation_;
};

// Verifies that returning annotations in a Type-only context (like
// ResolvedColumnDefinition which doesn't have type_annotation_map field)
// triggers a GOOGLESQL_RET_CHECK failure.
TEST_F(ResolvedASTRewriteVisitorTest, TypeOnlyContextFailsOnAnnotations) {
  options_.mutable_language()->EnableLanguageFeature(
      FEATURE_ANNOTATION_FRAMEWORK);
  options_.mutable_language()->AddSupportedStatementKind(
      RESOLVED_CREATE_TABLE_STMT);
  const std::string input_sql = "CREATE TABLE T (x STRING)";
  std::unique_ptr<const AnalyzerOutput> analyzed;
  GOOGLESQL_ASSERT_OK(AnalyzeStatement(input_sql, options_, &catalog_, &type_factory_,
                             &analyzed));

  std::unique_ptr<AnnotationMap> target_annotation =
      AnnotationMap::Create(types::StringType());
  target_annotation->SetAnnotation(static_cast<int>(AnnotationKind::kCollation),
                                   SimpleValue::String("und:ci"));

  BadTypeRewriterVisitor visitor(target_annotation.get());
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<ResolvedNode> deep_copy,
      ResolvedASTDeepCopyVisitor::Copy(analyzed->resolved_statement()));

  absl::StatusOr<std::unique_ptr<const ResolvedNode>> result =
      visitor.VisitAll<ResolvedNode>(std::move(deep_copy));
  EXPECT_FALSE(result.ok());
  EXPECT_THAT(
      result.status().message(),
      testing::HasSubstr("new_annotated_type.annotation_map == nullptr"));
}

class TypeChangingVisitor : public ResolvedASTRewriteVisitor {
 private:
  absl::StatusOr<AnnotatedType> PostVisitAnnotatedType(
      const Type* type,
      std::optional<const AnnotationMap*> annotation_map) override {
    if (type->IsString()) {
      return AnnotatedType(types::BytesType(), nullptr);
    }
    return AnnotatedType(type, annotation_map.value_or(nullptr));
  }
};

// Verifies that a visitor can rewrite a Type in a type-only context (where
// annotations are not supported) without triggering a GOOGLESQL_RET_CHECK failure,
// as long as it does not attempt to add annotations.
TEST_F(ResolvedASTRewriteVisitorTest, TypeOnlyContextSucceeds) {
  options_.mutable_language()->EnableLanguageFeature(
      FEATURE_ANNOTATION_FRAMEWORK);
  options_.mutable_language()->AddSupportedStatementKind(
      RESOLVED_CREATE_TABLE_STMT);
  const std::string input_sql = "CREATE TABLE T (x STRING)";
  std::unique_ptr<const AnalyzerOutput> analyzed;
  GOOGLESQL_ASSERT_OK(AnalyzeStatement(input_sql, options_, &catalog_, &type_factory_,
                             &analyzed));

  TypeChangingVisitor visitor;
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<ResolvedNode> deep_copy,
      ResolvedASTDeepCopyVisitor::Copy(analyzed->resolved_statement()));

  GOOGLESQL_ASSERT_OK_AND_ASSIGN(std::unique_ptr<const ResolvedNode> rewritten_copy,
                       visitor.VisitAll<ResolvedNode>(std::move(deep_copy)));

  class ColumnDefinitionExtractor : public ResolvedASTVisitor {
   public:
    const ResolvedColumnDefinition* col_def_ = nullptr;

   private:
    absl::Status DefaultVisit(const ResolvedNode* node) override {
      if (node->Is<ResolvedColumnDefinition>()) {
        col_def_ = node->GetAs<ResolvedColumnDefinition>();
      }
      return ResolvedASTVisitor::DefaultVisit(node);
    }
  } extractor;

  GOOGLESQL_ASSERT_OK(rewritten_copy->Accept(&extractor));
  ASSERT_NE(extractor.col_def_, nullptr);
  EXPECT_TRUE(extractor.col_def_->type()->IsBytes());
}

// Verifies that a custom visitor can modify an existing type annotation map
// (e.g. changing collation from 'und:ci' to 'binary').
TEST_F(ResolvedASTRewriteVisitorTest, ModifiesExistingCollationAnnotation) {
  options_.mutable_language()->EnableLanguageFeature(
      FEATURE_ANNOTATION_FRAMEWORK);
  options_.mutable_language()->EnableLanguageFeature(FEATURE_COLLATION_SUPPORT);
  const std::string input_sql = "SELECT COLLATE('test_string', 'und:ci')";

  SimpleCatalog local_catalog("Local", nullptr);
  local_catalog.AddBuiltinFunctions(
      BuiltinFunctionOptions(options_.language()));

  std::unique_ptr<const AnalyzerOutput> analyzed;
  GOOGLESQL_ASSERT_OK(AnalyzeStatement(input_sql, options_, &local_catalog,
                             &type_factory_, &analyzed));

  std::unique_ptr<AnnotationMap> target_annotation =
      AnnotationMap::Create(types::StringType());
  target_annotation->SetAnnotation(static_cast<int>(AnnotationKind::kCollation),
                                   SimpleValue::String("binary"));

  CollationRewriterVisitor visitor(target_annotation.get());
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<ResolvedNode> deep_copy,
      ResolvedASTDeepCopyVisitor::Copy(analyzed->resolved_statement()));
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(std::unique_ptr<const ResolvedNode> rewritten_copy,
                       visitor.VisitAll<ResolvedNode>(std::move(deep_copy)));

  AnnotationExtractorVisitor copy_extractor;
  GOOGLESQL_ASSERT_OK(rewritten_copy->Accept(&copy_extractor));
  ASSERT_NE(copy_extractor.type_annotation_map(), nullptr);
  EXPECT_TRUE(copy_extractor.type_annotation_map()->Equals(*target_annotation));
}

class CollationRemovingVisitor : public ResolvedASTRewriteVisitor {
 private:
  absl::StatusOr<AnnotatedType> PostVisitAnnotatedType(
      const Type* type,
      std::optional<const AnnotationMap*> annotation_map) override {
    return AnnotatedType(type, nullptr);
  }
};

// Verifies that a custom visitor can remove an existing type annotation map
// by returning a nullptr annotation map in AnnotatedType.
TEST_F(ResolvedASTRewriteVisitorTest, RemovesCollationAnnotation) {
  options_.mutable_language()->EnableLanguageFeature(
      FEATURE_ANNOTATION_FRAMEWORK);
  options_.mutable_language()->EnableLanguageFeature(FEATURE_COLLATION_SUPPORT);
  const std::string input_sql = "SELECT COLLATE('test_string', 'und:ci')";

  SimpleCatalog local_catalog("Local", nullptr);
  local_catalog.AddBuiltinFunctions(
      BuiltinFunctionOptions(options_.language()));

  std::unique_ptr<const AnalyzerOutput> analyzed;
  GOOGLESQL_ASSERT_OK(AnalyzeStatement(input_sql, options_, &local_catalog,
                             &type_factory_, &analyzed));

  CollationRemovingVisitor visitor;
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<ResolvedNode> deep_copy,
      ResolvedASTDeepCopyVisitor::Copy(analyzed->resolved_statement()));
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(std::unique_ptr<const ResolvedNode> rewritten_copy,
                       visitor.VisitAll<ResolvedNode>(std::move(deep_copy)));

  AnnotationExtractorVisitor copy_extractor;
  GOOGLESQL_ASSERT_OK(rewritten_copy->Accept(&copy_extractor));
  EXPECT_EQ(copy_extractor.type_annotation_map(), nullptr);
}

// Tracks EnterCorrelationScope / ExitCorrelationScope nesting depth and records
// the depth at which selected nodes are pre-visited.
class CorrelationScopeTrackingVisitor : public ResolvedASTRewriteVisitor {
 public:
  int depth() const { return depth_; }
  int enter_count() const { return enter_count_; }
  int exit_count() const { return exit_count_; }
  const std::vector<std::pair<std::string, int>>& events() const {
    return events_;
  }

 protected:
  absl::Status EnterCorrelationScope(
      absl::Span<const std::unique_ptr<const ResolvedColumnRef>> parameter_list)
      override {
    ++depth_;
    ++enter_count_;
    events_.emplace_back("EnterCorrelationScope", depth_);
    return absl::OkStatus();
  }

  absl::Status ExitCorrelationScope(
      std::vector<std::unique_ptr<const ResolvedColumnRef>>& parameter_list)
      override {
    events_.emplace_back("ExitCorrelationScope", depth_);
    --depth_;
    ++exit_count_;
    return absl::OkStatus();
  }

  absl::Status PreVisitResolvedColumnRef(
      const ResolvedColumnRef& node) override {
    events_.emplace_back(
        absl::StrCat("ColumnRef:", node.column().name(),
                     node.is_correlated() ? "(correlated)" : ""),
        depth_);
    return absl::OkStatus();
  }

  absl::Status PreVisitResolvedTableScan(
      const ResolvedTableScan& node) override {
    events_.emplace_back(absl::StrCat("TableScan:", node.table()->Name()),
                         depth_);
    return absl::OkStatus();
  }

  absl::Status PreVisitResolvedOption(const ResolvedOption& node) override {
    events_.emplace_back(absl::StrCat("Option:", node.name()), depth_);
    return absl::OkStatus();
  }

  absl::Status PreVisitResolvedFunctionCall(
      const ResolvedFunctionCall& node) override {
    events_.emplace_back(absl::StrCat("FunctionCall:", node.function()->Name()),
                         depth_);
    return absl::OkStatus();
  }

  absl::Status PreVisitResolvedLiteral(const ResolvedLiteral& node) override {
    events_.emplace_back("Literal", depth_);
    return absl::OkStatus();
  }

  absl::Status PreVisitResolvedSingleRowScan(
      const ResolvedSingleRowScan& node) override {
    events_.emplace_back("SingleRowScan", depth_);
    return absl::OkStatus();
  }

  absl::Status PreVisitResolvedProjectScan(
      const ResolvedProjectScan& node) override {
    events_.emplace_back("ProjectScan", depth_);
    return absl::OkStatus();
  }

 private:
  int depth_ = 0;
  int enter_count_ = 0;
  int exit_count_ = 0;
  std::vector<std::pair<std::string, int>> events_;
};

TEST_F(ResolvedASTRewriteVisitorTest,
       CorrelationScopeHooksBracketSubqueryOnly) {
  const std::string input_sql =
      "SELECT a.campaign_id FROM adwords_impressions a "
      "WHERE a.campaign_id IN @{hint=1} ("
      "  SELECT c.campaign_id FROM campaign c "
      "  WHERE c.campaign_name = a.company_id"
      ")";
  std::unique_ptr<const AnalyzerOutput> analyzed;
  GOOGLESQL_ASSERT_OK(AnalyzeStatement(input_sql, options_, &catalog_, &type_factory_,
                             &analyzed));

  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<ResolvedNode> deep_copy,
      ResolvedASTDeepCopyVisitor::Copy(analyzed->resolved_statement()));

  CorrelationScopeTrackingVisitor visitor;
  GOOGLESQL_ASSERT_OK(visitor.VisitAll<ResolvedNode>(std::move(deep_copy)));
  EXPECT_EQ(visitor.depth(), 0);
  EXPECT_EQ(visitor.enter_count(), 1);
  EXPECT_EQ(visitor.exit_count(), 1);

  // Outer-scope siblings (parameter_list, in_expr, hint_list) are at depth 0;
  // inner subquery nodes are at depth 1.
  EXPECT_THAT(
      visitor.events(),
      testing::IsSupersetOf({
          std::make_pair(std::string("TableScan:adwords_impressions"), 0),
          std::make_pair(std::string("ColumnRef:company_id"), 0),
          std::make_pair(std::string("ColumnRef:campaign_id"), 0),
          std::make_pair(std::string("Option:hint"), 0),
          std::make_pair(std::string("EnterCorrelationScope"), 1),
          std::make_pair(std::string("TableScan:campaign"), 1),
          std::make_pair(std::string("ColumnRef:company_id(correlated)"), 1),
          std::make_pair(std::string("ExitCorrelationScope"), 1),
      }));
}

TEST_F(ResolvedASTRewriteVisitorTest,
       CorrelationScopeHooksBracketInlineLambdaBodyOnly) {
  options_.mutable_language()->EnableMaximumLanguageFeaturesForDevelopment();
  options_.set_enabled_rewrites({});
  SimpleCatalog local_catalog("Local", nullptr);
  local_catalog.AddBuiltinFunctions(
      BuiltinFunctionOptions(options_.language()));
  local_catalog.AddOwnedTable(std::make_unique<SimpleTable>(
      "T", std::vector<SimpleTable::NameAndType>{
               {"k", type_factory_.get_string()}}));

  const std::string input_sql =
      "SELECT ARRAY_FILTER(['a', 'b'], e -> e = T.k) FROM T";
  std::unique_ptr<const AnalyzerOutput> analyzed;
  GOOGLESQL_ASSERT_OK(AnalyzeStatement(input_sql, options_, &local_catalog,
                             &type_factory_, &analyzed));

  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<ResolvedNode> deep_copy,
      ResolvedASTDeepCopyVisitor::Copy(analyzed->resolved_statement()));

  CorrelationScopeTrackingVisitor visitor;
  GOOGLESQL_ASSERT_OK(visitor.VisitAll<ResolvedNode>(std::move(deep_copy)));
  EXPECT_EQ(visitor.depth(), 0);
  EXPECT_EQ(visitor.enter_count(), 1);
  EXPECT_EQ(visitor.exit_count(), 1);

  // parameter_list (T.k) is visited at depth 0; lambda body ($equal) at
  // depth 1.
  EXPECT_THAT(visitor.events(),
              testing::IsSupersetOf({
                  std::make_pair(std::string("TableScan:T"), 0),
                  std::make_pair(std::string("ColumnRef:k"), 0),
                  std::make_pair(std::string("EnterCorrelationScope"), 1),
                  std::make_pair(std::string("FunctionCall:$equal"), 1),
                  std::make_pair(std::string("ColumnRef:k(correlated)"), 1),
                  std::make_pair(std::string("ExitCorrelationScope"), 1),
              }));
}

TEST_F(ResolvedASTRewriteVisitorTest,
       CorrelationScopeHooksSkipNonLateralJoinScan) {
  const std::string input_sql =
      "SELECT a.campaign_id FROM adwords_impressions a "
      "JOIN campaign c ON a.campaign_id = c.campaign_id";
  std::unique_ptr<const AnalyzerOutput> analyzed;
  GOOGLESQL_ASSERT_OK(AnalyzeStatement(input_sql, options_, &catalog_, &type_factory_,
                             &analyzed));

  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<ResolvedNode> deep_copy,
      ResolvedASTDeepCopyVisitor::Copy(analyzed->resolved_statement()));

  CorrelationScopeTrackingVisitor visitor;
  GOOGLESQL_ASSERT_OK(visitor.VisitAll<ResolvedNode>(std::move(deep_copy)));
  EXPECT_EQ(visitor.depth(), 0);
  EXPECT_EQ(visitor.enter_count(), 0);
  EXPECT_EQ(visitor.exit_count(), 0);
  EXPECT_THAT(
      visitor.events(),
      testing::IsSupersetOf({
          std::make_pair(std::string("TableScan:adwords_impressions"), 0),
          std::make_pair(std::string("TableScan:campaign"), 0),
          std::make_pair(std::string("FunctionCall:$equal"), 0),
      }));
}

TEST_F(ResolvedASTRewriteVisitorTest,
       CorrelationScopeHooksBracketLateralJoinRightScanOnly) {
  IdStringPool pool;
  ResolvedColumn col(1, pool.Make("T"), pool.Make("x"), types::Int64Type());
  auto left_scan = ResolvedSingleRowScanBuilder();
  auto right_scan = ResolvedSingleRowScanBuilder();
  auto join_expr = ResolvedLiteralBuilder()
                       .set_value(Value::Bool(true))
                       .set_type(types::BoolType());
  auto param = ResolvedColumnRefBuilder()
                   .set_column(col)
                   .set_type(types::Int64Type())
                   .set_is_correlated(false);
  std::vector<std::unique_ptr<const ResolvedColumnRef>> params;
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(params.emplace_back(), std::move(param).Build());

  GOOGLESQL_ASSERT_OK_AND_ASSIGN(std::unique_ptr<const ResolvedJoinScan> join_scan,
                       ResolvedJoinScanBuilder()
                           .set_join_type(ResolvedJoinScan::INNER)
                           .set_left_scan(std::move(left_scan))
                           .set_right_scan(std::move(right_scan))
                           .set_join_expr(std::move(join_expr))
                           .set_is_lateral(true)
                           .set_parameter_list(std::move(params))
                           .Build());

  CorrelationScopeTrackingVisitor visitor;
  GOOGLESQL_ASSERT_OK(visitor.VisitAll<ResolvedNode>(std::move(join_scan)));
  EXPECT_EQ(visitor.depth(), 0);
  EXPECT_EQ(visitor.enter_count(), 1);
  EXPECT_EQ(visitor.exit_count(), 1);

  // left_scan, join_expr, and parameter_list are at depth 0; right_scan is at
  // depth 1.
  EXPECT_THAT(visitor.events(),
              testing::ElementsAre(
                  std::make_pair(std::string("SingleRowScan"), 0),
                  std::make_pair(std::string("EnterCorrelationScope"), 1),
                  std::make_pair(std::string("SingleRowScan"), 1),
                  std::make_pair(std::string("ExitCorrelationScope"), 1),
                  std::make_pair(std::string("Literal"), 0),
                  std::make_pair(std::string("ColumnRef:x"), 0)));
}

TEST_F(ResolvedASTRewriteVisitorTest,
       CorrelationScopeHooksBracketGraphCallScanSubqueryOnly) {
  IdStringPool pool;
  ResolvedColumn col(1, pool.Make("G"), pool.Make("x"), types::Int64Type());
  auto input_scan = ResolvedSingleRowScanBuilder();
  auto subquery = ResolvedProjectScanBuilder().set_input_scan(
      ResolvedSingleRowScanBuilder());
  auto param = ResolvedColumnRefBuilder()
                   .set_column(col)
                   .set_type(types::Int64Type())
                   .set_is_correlated(false);
  std::vector<std::unique_ptr<const ResolvedColumnRef>> params;
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(params.emplace_back(), std::move(param).Build());

  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<const ResolvedGraphCallScan> graph_call_scan,
      ResolvedGraphCallScanBuilder()
          .set_optional(false)
          .set_input_scan(std::move(input_scan))
          .set_subquery(std::move(subquery))
          .set_parameter_list(std::move(params))
          .Build());

  CorrelationScopeTrackingVisitor visitor;
  GOOGLESQL_ASSERT_OK(visitor.VisitAll<ResolvedNode>(
      std::unique_ptr<const ResolvedNode>(std::move(graph_call_scan))));
  EXPECT_EQ(visitor.depth(), 0);
  EXPECT_EQ(visitor.enter_count(), 1);
  EXPECT_EQ(visitor.exit_count(), 1);

  // subquery (ProjectScan -> SingleRowScan) is at depth 1; input_scan and
  // parameter_list are at depth 0.
  EXPECT_THAT(visitor.events(),
              testing::ElementsAre(
                  std::make_pair(std::string("EnterCorrelationScope"), 1),
                  std::make_pair(std::string("ProjectScan"), 1),
                  std::make_pair(std::string("SingleRowScan"), 1),
                  std::make_pair(std::string("ExitCorrelationScope"), 1),
                  std::make_pair(std::string("SingleRowScan"), 0),
                  std::make_pair(std::string("ColumnRef:x"), 0)));
}

class MutatingCorrelationScopeParameterVisitor
    : public ResolvedASTRewriteVisitor {
 public:
  explicit MutatingCorrelationScopeParameterVisitor(ResolvedColumn extra_col)
      : extra_col_(extra_col) {}

  const std::vector<std::string>& enter_param_names() const {
    return enter_param_names_;
  }

 protected:
  absl::Status EnterCorrelationScope(
      absl::Span<const std::unique_ptr<const ResolvedColumnRef>> parameter_list)
      override {
    for (const auto& param : parameter_list) {
      enter_param_names_.push_back(param->column().name());
    }
    return absl::OkStatus();
  }

  absl::Status ExitCorrelationScope(
      std::vector<std::unique_ptr<const ResolvedColumnRef>>& parameter_list)
      override {
    GOOGLESQL_ASSIGN_OR_RETURN(std::unique_ptr<const ResolvedColumnRef> extra_param,
                     ResolvedColumnRefBuilder()
                         .set_column(extra_col_)
                         .set_type(extra_col_.type())
                         .set_is_correlated(false)
                         .Build());
    parameter_list.push_back(std::move(extra_param));
    return absl::OkStatus();
  }

 private:
  ResolvedColumn extra_col_;
  std::vector<std::string> enter_param_names_;
};

TEST_F(ResolvedASTRewriteVisitorTest,
       ExitCorrelationScopeMutatesAndReassignsParameterList) {
  IdStringPool pool;
  ResolvedColumn col1(1, pool.Make("T"), pool.Make("x"), types::Int64Type());
  ResolvedColumn col2(2, pool.Make("T"), pool.Make("y"), types::Int64Type());
  auto left_scan = ResolvedSingleRowScanBuilder();
  auto right_scan = MakeResolvedFilterScan(
      /*column_list=*/{},
      MakeResolvedFilterScan(
          /*column_list=*/{}, MakeResolvedSingleRowScan(),
          MakeResolvedColumnRef(types::Int64Type(), col1,
                                /*is_correlated=*/true)),
      MakeResolvedColumnRef(types::Int64Type(), col2, /*is_correlated=*/true));
  auto join_expr = ResolvedLiteralBuilder()
                       .set_value(Value::Bool(true))
                       .set_type(types::BoolType());
  auto param = ResolvedColumnRefBuilder()
                   .set_column(col1)
                   .set_type(types::Int64Type())
                   .set_is_correlated(false);
  std::vector<std::unique_ptr<const ResolvedColumnRef>> params;
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(params.emplace_back(), std::move(param).Build());

  GOOGLESQL_ASSERT_OK_AND_ASSIGN(std::unique_ptr<const ResolvedJoinScan> join_scan,
                       ResolvedJoinScanBuilder()
                           .set_join_type(ResolvedJoinScan::INNER)
                           .set_left_scan(std::move(left_scan))
                           .set_right_scan(std::move(right_scan))
                           .set_join_expr(std::move(join_expr))
                           .set_is_lateral(true)
                           .set_parameter_list(std::move(params))
                           .Build());

  MutatingCorrelationScopeParameterVisitor visitor(col2);
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<const ResolvedJoinScan> rewritten,
      visitor.VisitAll<ResolvedJoinScan>(std::move(join_scan)));

  EXPECT_THAT(visitor.enter_param_names(), testing::ElementsAre("x"));
  ASSERT_EQ(rewritten->parameter_list_size(), 2);
  EXPECT_EQ(rewritten->parameter_list(0)->column(), col1);
  EXPECT_EQ(rewritten->parameter_list(1)->column(), col2);
}

// Replaces `parameter_list` in ExitCorrelationScope() with a single column and
// records scope-boundary and ColumnRef visit events to verify that
// `parameter_list` is visited in the enclosing scope *after*
// ExitCorrelationScope().
class ReplacingParameterListOrderVisitor : public ResolvedASTRewriteVisitor {
 public:
  explicit ReplacingParameterListOrderVisitor(ResolvedColumn replacement_col)
      : replacement_col_(replacement_col) {}

  const std::vector<std::string>& enter_param_names() const {
    return enter_param_names_;
  }
  const std::vector<std::pair<std::string, int>>& events() const {
    return events_;
  }

 protected:
  absl::Status EnterCorrelationScope(
      absl::Span<const std::unique_ptr<const ResolvedColumnRef>> parameter_list)
      override {
    ++depth_;
    for (const auto& param : parameter_list) {
      enter_param_names_.push_back(param->column().name());
    }
    events_.emplace_back("EnterCorrelationScope", depth_);
    return absl::OkStatus();
  }

  absl::Status ExitCorrelationScope(
      std::vector<std::unique_ptr<const ResolvedColumnRef>>& parameter_list)
      override {
    events_.emplace_back("ExitCorrelationScope", depth_);
    --depth_;
    parameter_list.clear();
    GOOGLESQL_ASSIGN_OR_RETURN(std::unique_ptr<const ResolvedColumnRef> replacement_param,
                     ResolvedColumnRefBuilder()
                         .set_column(replacement_col_)
                         .set_type(replacement_col_.type())
                         .set_is_correlated(false)
                         .Build());
    parameter_list.push_back(std::move(replacement_param));
    return absl::OkStatus();
  }

  absl::Status PreVisitResolvedColumnRef(
      const ResolvedColumnRef& node) override {
    events_.emplace_back(
        absl::StrCat("ColumnRef:", node.column().name(),
                     node.is_correlated() ? "(correlated)" : ""),
        depth_);
    return absl::OkStatus();
  }

 private:
  ResolvedColumn replacement_col_;
  int depth_ = 0;
  std::vector<std::string> enter_param_names_;
  std::vector<std::pair<std::string, int>> events_;
};

TEST_F(ResolvedASTRewriteVisitorTest,
       SubqueryParameterListVisitedAfterExitCorrelationScope) {
  IdStringPool pool;
  ResolvedColumn col1(1, pool.Make("T"), pool.Make("x"), types::Int64Type());
  ResolvedColumn col2(2, pool.Make("T"), pool.Make("y"), types::Int64Type());
  std::vector<std::unique_ptr<const ResolvedColumnRef>> params;
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(params.emplace_back(), ResolvedColumnRefBuilder()
                                                  .set_column(col1)
                                                  .set_type(types::Int64Type())
                                                  .set_is_correlated(false)
                                                  .Build());

  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<const ResolvedSubqueryExpr> subquery_expr,
      ResolvedSubqueryExprBuilder()
          .set_type(types::BoolType())
          .set_subquery_type(ResolvedSubqueryExpr::EXISTS)
          .set_parameter_list(std::move(params))
          .set_subquery(MakeResolvedFilterScan(
              /*column_list=*/{}, MakeResolvedSingleRowScan(),
              MakeResolvedColumnRef(types::Int64Type(), col2,
                                    /*is_correlated=*/true)))
          .Build());

  ReplacingParameterListOrderVisitor visitor(col2);
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<const ResolvedSubqueryExpr> rewritten,
      visitor.VisitAll<ResolvedSubqueryExpr>(std::move(subquery_expr)));

  EXPECT_THAT(visitor.enter_param_names(), testing::ElementsAre("x"));
  // Pruned `x` is never visited in the enclosing scope; replacement `y` is
  // visited at depth 0 after ExitCorrelationScope().
  EXPECT_THAT(visitor.events(),
              testing::ElementsAre(
                  std::make_pair(std::string("EnterCorrelationScope"), 1),
                  std::make_pair(std::string("ColumnRef:y(correlated)"), 1),
                  std::make_pair(std::string("ExitCorrelationScope"), 1),
                  std::make_pair(std::string("ColumnRef:y"), 0)));
  ASSERT_EQ(rewritten->parameter_list_size(), 1);
  EXPECT_EQ(rewritten->parameter_list(0)->column(), col2);
}

TEST_F(ResolvedASTRewriteVisitorTest,
       InlineLambdaParameterListVisitedAfterExitCorrelationScope) {
  IdStringPool pool;
  ResolvedColumn col1(1, pool.Make("T"), pool.Make("x"), types::Int64Type());
  ResolvedColumn col2(2, pool.Make("T"), pool.Make("y"), types::Int64Type());
  std::vector<std::unique_ptr<const ResolvedColumnRef>> params;
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(params.emplace_back(), ResolvedColumnRefBuilder()
                                                  .set_column(col1)
                                                  .set_type(types::Int64Type())
                                                  .set_is_correlated(false)
                                                  .Build());

  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<const ResolvedInlineLambda> lambda,
      ResolvedInlineLambdaBuilder()
          .set_parameter_list(std::move(params))
          .set_body(MakeResolvedColumnRef(types::Int64Type(), col2,
                                          /*is_correlated=*/true))
          .Build());

  ReplacingParameterListOrderVisitor visitor(col2);
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<const ResolvedInlineLambda> rewritten,
      visitor.VisitAll<ResolvedInlineLambda>(std::move(lambda)));

  EXPECT_THAT(visitor.enter_param_names(), testing::ElementsAre("x"));
  // Pruned `x` is never visited in the enclosing scope; replacement `y` is
  // visited at depth 0 after ExitCorrelationScope().
  EXPECT_THAT(visitor.events(),
              testing::ElementsAre(
                  std::make_pair(std::string("EnterCorrelationScope"), 1),
                  std::make_pair(std::string("ColumnRef:y(correlated)"), 1),
                  std::make_pair(std::string("ExitCorrelationScope"), 1),
                  std::make_pair(std::string("ColumnRef:y"), 0)));
  ASSERT_EQ(rewritten->parameter_list_size(), 1);
  EXPECT_EQ(rewritten->parameter_list(0)->column(), col2);
}

TEST_F(ResolvedASTRewriteVisitorTest,
       CorrelationScopeDepthTrackedAcrossNestingAndErrors) {
  class DepthTrackingRewriter : public ResolvedASTRewriteVisitor {
   public:
    explicit DepthTrackingRewriter(bool fail_on_literal)
        : fail_on_literal_(fail_on_literal) {}

    int current_depth() const { return correlation_scope_depth(); }
    const std::vector<std::pair<std::string, int>>& events() const {
      return events_;
    }

   protected:
    absl::Status EnterCorrelationScope(
        absl::Span<const std::unique_ptr<const ResolvedColumnRef>>) override {
      events_.emplace_back("Enter", correlation_scope_depth());
      return absl::OkStatus();
    }

    absl::Status ExitCorrelationScope(
        std::vector<std::unique_ptr<const ResolvedColumnRef>>&) override {
      events_.emplace_back("Exit", correlation_scope_depth());
      return absl::OkStatus();
    }

    absl::StatusOr<std::unique_ptr<const ResolvedNode>>
    PostVisitResolvedLiteral(
        std::unique_ptr<const ResolvedLiteral> node) override {
      events_.emplace_back("Literal", correlation_scope_depth());
      if (fail_on_literal_) {
        return absl::InternalError("forced error");
      }
      return node;
    }

    absl::StatusOr<std::unique_ptr<const ResolvedNode>>
    PostVisitResolvedColumnRef(
        std::unique_ptr<const ResolvedColumnRef> node) override {
      events_.emplace_back(absl::StrCat("ColumnRef:", node->column().name()),
                           correlation_scope_depth());
      return node;
    }

   private:
    bool fail_on_literal_;
    std::vector<std::pair<std::string, int>> events_;
  };

  IdStringPool pool;
  ResolvedColumn col(1, pool.Make("T"), pool.Make("x"), types::Int64Type());

  auto make_nested =
      [&]() -> absl::StatusOr<std::unique_ptr<const ResolvedNode>> {
    std::vector<std::unique_ptr<const ResolvedColumnRef>> params;
    params.push_back(MakeResolvedColumnRef(types::Int64Type(), col,
                                           /*is_correlated=*/false));
    auto inner_subquery = MakeResolvedSubqueryExpr(
        types::BoolType(), ResolvedSubqueryExpr::EXISTS, /*parameter_list=*/{},
        /*in_expr=*/nullptr,
        MakeResolvedFilterScan(/*column_list=*/{}, MakeResolvedSingleRowScan(),
                               MakeResolvedLiteral(Value::Bool(true))));
    return MakeResolvedSubqueryExpr(
        types::BoolType(), ResolvedSubqueryExpr::EXISTS, std::move(params),
        /*in_expr=*/nullptr,
        MakeResolvedFilterScan(/*column_list=*/{}, MakeResolvedSingleRowScan(),
                               std::move(inner_subquery)));
  };

  GOOGLESQL_ASSERT_OK_AND_ASSIGN(auto ast1, make_nested());
  DepthTrackingRewriter ok_rewriter(/*fail_on_literal=*/false);
  EXPECT_EQ(ok_rewriter.current_depth(), 0);
  GOOGLESQL_ASSERT_OK(ok_rewriter.VisitAll(std::move(ast1)));
  EXPECT_EQ(ok_rewriter.current_depth(), 0);
  // Deferred parameter_list visitation sees depth 0 (enclosing scope).
  EXPECT_THAT(
      ok_rewriter.events(),
      testing::ElementsAre(std::make_pair(std::string("Enter"), 1),
                           std::make_pair(std::string("Enter"), 2),
                           std::make_pair(std::string("Literal"), 2),
                           std::make_pair(std::string("Exit"), 2),
                           std::make_pair(std::string("Exit"), 1),
                           std::make_pair(std::string("ColumnRef:x"), 0)));

  GOOGLESQL_ASSERT_OK_AND_ASSIGN(auto ast2, make_nested());
  DepthTrackingRewriter failing_rewriter(/*fail_on_literal=*/true);
  EXPECT_THAT(failing_rewriter.VisitAll(std::move(ast2)),
              absl_testing::StatusIs(absl::StatusCode::kInternal));
  EXPECT_EQ(failing_rewriter.current_depth(), 0);
}

TEST_F(ResolvedASTRewriteVisitorTest,
       AutoPruneUnusedCorrelatedParametersPrunesAllUnused) {
  IdStringPool pool;
  ResolvedColumn unused_col(1, pool.Make("T"), pool.Make("unused"),
                            types::Int64Type());
  std::vector<std::unique_ptr<const ResolvedColumnRef>> params;
  params.push_back(MakeResolvedColumnRef(types::Int64Type(), unused_col,
                                         /*is_correlated=*/false));
  auto lambda =
      MakeResolvedInlineLambda(/*argument_list=*/{}, std::move(params),
                               MakeResolvedLiteral(Value::Int64(1)));

  ResolvedASTRewriteVisitor visitor;
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<const ResolvedInlineLambda> pruned,
      visitor.VisitAll<ResolvedInlineLambda>(std::move(lambda)));
  EXPECT_EQ(pruned->parameter_list_size(), 0);
}

TEST_F(ResolvedASTRewriteVisitorTest,
       AutoPruneUnusedCorrelatedParametersAcrossAllBoundaries) {
  IdStringPool pool;
  ResolvedColumn used_col(1, pool.Make("T"), pool.Make("used"),
                          types::Int64Type());
  ResolvedColumn unused_col(2, pool.Make("T"), pool.Make("unused"),
                            types::Int64Type());
  auto make_params = [&]() {
    std::vector<std::unique_ptr<const ResolvedColumnRef>> params;
    params.push_back(MakeResolvedColumnRef(types::Int64Type(), used_col,
                                           /*is_correlated=*/false));
    params.push_back(MakeResolvedColumnRef(types::Int64Type(), unused_col,
                                           /*is_correlated=*/false));
    return params;
  };
  ResolvedASTRewriteVisitor pruner;

  // 1. SubqueryExpr.
  {
    auto subquery_expr = MakeResolvedSubqueryExpr(
        types::BoolType(), ResolvedSubqueryExpr::EXISTS, make_params(),
        /*in_expr=*/nullptr,
        MakeResolvedFilterScan(
            /*column_list=*/{}, MakeResolvedSingleRowScan(),
            MakeResolvedColumnRef(types::Int64Type(), used_col,
                                  /*is_correlated=*/true)));
    GOOGLESQL_ASSERT_OK_AND_ASSIGN(auto rewritten, pruner.VisitAll<ResolvedSubqueryExpr>(
                                             std::move(subquery_expr)));
    ASSERT_EQ(rewritten->parameter_list_size(), 1);
    EXPECT_EQ(rewritten->parameter_list(0)->column(), used_col);
  }

  // 2. InlineLambda.
  {
    auto lambda = MakeResolvedInlineLambda(
        /*argument_list=*/{}, make_params(),
        MakeResolvedColumnRef(types::Int64Type(), used_col,
                              /*is_correlated=*/true));
    GOOGLESQL_ASSERT_OK_AND_ASSIGN(auto rewritten, pruner.VisitAll<ResolvedInlineLambda>(
                                             std::move(lambda)));
    ASSERT_EQ(rewritten->parameter_list_size(), 1);
    EXPECT_EQ(rewritten->parameter_list(0)->column(), used_col);
  }

  // 3. Lateral JoinScan.
  {
    GOOGLESQL_ASSERT_OK_AND_ASSIGN(
        auto join_scan,
        ResolvedJoinScanBuilder()
            .set_join_type(ResolvedJoinScan::INNER)
            .set_left_scan(MakeResolvedSingleRowScan())
            .set_right_scan(MakeResolvedFilterScan(
                /*column_list=*/{}, MakeResolvedSingleRowScan(),
                MakeResolvedColumnRef(types::Int64Type(), used_col,
                                      /*is_correlated=*/true)))
            .set_is_lateral(true)
            .set_parameter_list(make_params())
            .Build());
    GOOGLESQL_ASSERT_OK_AND_ASSIGN(auto rewritten, pruner.VisitAll<ResolvedJoinScan>(
                                             std::move(join_scan)));
    ASSERT_EQ(rewritten->parameter_list_size(), 1);
    EXPECT_EQ(rewritten->parameter_list(0)->column(), used_col);
  }

  // 4. GraphCallScan.
  {
    auto graph_call = MakeResolvedGraphCallScan(
        /*column_list=*/{}, /*optional=*/false,
        MakeResolvedFilterScan(
            /*column_list=*/{}, MakeResolvedSingleRowScan(),
            MakeResolvedColumnRef(types::Int64Type(), used_col,
                                  /*is_correlated=*/true)),
        MakeResolvedSingleRowScan(), make_params());
    GOOGLESQL_ASSERT_OK_AND_ASSIGN(auto rewritten, pruner.VisitAll<ResolvedGraphCallScan>(
                                             std::move(graph_call)));
    ASSERT_EQ(rewritten->parameter_list_size(), 1);
    EXPECT_EQ(rewritten->parameter_list(0)->column(), used_col);
  }
}

TEST_F(ResolvedASTRewriteVisitorTest,
       AutoPruneUnusedCorrelatedParametersNestedAndPostVisitMutations) {
  IdStringPool pool;
  ResolvedColumn dropped_col(1, pool.Make("T"), pool.Make("dropped"),
                             types::Int64Type());
  ResolvedColumn synthesized_col(2, pool.Make("T"), pool.Make("synthesized"),
                                 types::Int64Type());

  // Rewrites FilterScan(dropped_col) -> SingleRowScan (dropping `dropped_col`)
  // and Literal(42) -> ColumnRef(synthesized_col) (synthesizing a new ref), and
  // adds `synthesized_col` in ExitCorrelationScope before auto-pruning runs.
  class MutatingAutoPruneVisitor : public ResolvedASTRewriteVisitor {
   public:
    MutatingAutoPruneVisitor(ResolvedColumn dropped_col,
                             ResolvedColumn synthesized_col)
        : dropped_col_(dropped_col), synthesized_col_(synthesized_col) {}

    const std::vector<std::vector<std::string>>& post_visit_subquery_params()
        const {
      return post_visit_subquery_params_;
    }

   protected:
    absl::StatusOr<std::unique_ptr<const ResolvedNode>>
    PostVisitResolvedFilterScan(
        std::unique_ptr<const ResolvedFilterScan> scan) override {
      if (scan->filter_expr()->Is<ResolvedColumnRef>() &&
          scan->filter_expr()->GetAs<ResolvedColumnRef>()->column() ==
              dropped_col_) {
        return MakeResolvedSingleRowScan();
      }
      return scan;
    }

    absl::StatusOr<std::unique_ptr<const ResolvedNode>>
    PostVisitResolvedLiteral(
        std::unique_ptr<const ResolvedLiteral> literal) override {
      if (literal->value().is_valid() && literal->type()->IsInt64() &&
          literal->value().int64_value() == 42) {
        return MakeResolvedColumnRef(types::Int64Type(), synthesized_col_,
                                     /*is_correlated=*/true);
      }
      return literal;
    }

    absl::Status ExitCorrelationScope(
        std::vector<std::unique_ptr<const ResolvedColumnRef>>& parameter_list)
        override {
      parameter_list.push_back(MakeResolvedColumnRef(
          types::Int64Type(), synthesized_col_,
          /*is_correlated=*/correlation_scope_depth() > 1));
      return absl::OkStatus();
    }

    absl::StatusOr<std::unique_ptr<const ResolvedNode>>
    PostVisitResolvedSubqueryExpr(
        std::unique_ptr<const ResolvedSubqueryExpr> expr) override {
      std::vector<std::string> names;
      for (const auto& param : expr->parameter_list()) {
        names.push_back(param->column().name());
      }
      post_visit_subquery_params_.push_back(std::move(names));
      return expr;
    }

   private:
    ResolvedColumn dropped_col_;
    ResolvedColumn synthesized_col_;
    std::vector<std::vector<std::string>> post_visit_subquery_params_;
  };

  // Inner subquery references `dropped_col` (will be discarded by PostVisit)
  // and Literal(42) (will be replaced with `synthesized_col`).
  std::vector<std::unique_ptr<const ResolvedColumnRef>> inner_params;
  inner_params.push_back(MakeResolvedColumnRef(types::Int64Type(), dropped_col,
                                               /*is_correlated=*/true));
  auto inner_subquery = MakeResolvedSubqueryExpr(
      types::BoolType(), ResolvedSubqueryExpr::EXISTS, std::move(inner_params),
      /*in_expr=*/nullptr,
      MakeResolvedFilterScan(
          /*column_list=*/{},
          MakeResolvedFilterScan(
              /*column_list=*/{}, MakeResolvedSingleRowScan(),
              MakeResolvedColumnRef(types::Int64Type(), dropped_col,
                                    /*is_correlated=*/true)),
          MakeResolvedLiteral(Value::Int64(42))));

  std::vector<std::unique_ptr<const ResolvedColumnRef>> outer_params;
  outer_params.push_back(MakeResolvedColumnRef(types::Int64Type(), dropped_col,
                                               /*is_correlated=*/false));
  auto outer_subquery = MakeResolvedSubqueryExpr(
      types::BoolType(), ResolvedSubqueryExpr::EXISTS, std::move(outer_params),
      /*in_expr=*/nullptr,
      MakeResolvedFilterScan(/*column_list=*/{}, MakeResolvedSingleRowScan(),
                             std::move(inner_subquery)));

  MutatingAutoPruneVisitor visitor(dropped_col, synthesized_col);
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      auto rewritten_outer,
      visitor.VisitAll<ResolvedSubqueryExpr>(std::move(outer_subquery)));

  // Both outer and inner SubqueryExprs must prune `dropped_col` and retain
  // `synthesized_col` in a single pass.
  ASSERT_EQ(rewritten_outer->parameter_list_size(), 1);
  EXPECT_EQ(rewritten_outer->parameter_list(0)->column(), synthesized_col);

  const auto* rewritten_inner = rewritten_outer->subquery()
                                    ->GetAs<ResolvedFilterScan>()
                                    ->filter_expr()
                                    ->GetAs<ResolvedSubqueryExpr>();
  ASSERT_EQ(rewritten_inner->parameter_list_size(), 1);
  EXPECT_EQ(rewritten_inner->parameter_list(0)->column(), synthesized_col);

  // PostVisitResolvedSubqueryExpr observes the pruned parameter_list for both
  // inner and outer subqueries.
  EXPECT_THAT(visitor.post_visit_subquery_params(),
              testing::ElementsAre(testing::ElementsAre("synthesized"),
                                   testing::ElementsAre("synthesized")));
}

TEST_F(ResolvedASTRewriteVisitorTest,
       AutoPruneUnusedCorrelatedParametersAfterPostVisitResolvedColumnRemap) {
  IdStringPool pool;
  ResolvedColumn old_used(1, pool.Make("T"), pool.Make("old_used"),
                          types::Int64Type());
  ResolvedColumn new_used(11, pool.Make("T"), pool.Make("new_used"),
                          types::Int64Type());
  ResolvedColumn old_unused(2, pool.Make("T"), pool.Make("old_unused"),
                            types::Int64Type());
  ResolvedColumn new_unused(12, pool.Make("T"), pool.Make("new_unused"),
                            types::Int64Type());

  class ColumnRemappingPruner : public ResolvedASTRewriteVisitor {
   public:
    ColumnRemappingPruner(ResolvedColumn old_used, ResolvedColumn new_used,
                          ResolvedColumn old_unused, ResolvedColumn new_unused)
        : old_used_(old_used),
          new_used_(new_used),
          old_unused_(old_unused),
          new_unused_(new_unused) {}

   protected:
    absl::StatusOr<ResolvedColumn> PostVisitResolvedColumn(
        const ResolvedColumn& column) override {
      if (column == old_used_) return new_used_;
      if (column == old_unused_) return new_unused_;
      return column;
    }

   private:
    ResolvedColumn old_used_;
    ResolvedColumn new_used_;
    ResolvedColumn old_unused_;
    ResolvedColumn new_unused_;
  };

  std::vector<std::unique_ptr<const ResolvedColumnRef>> params;
  params.push_back(MakeResolvedColumnRef(types::Int64Type(), old_used,
                                         /*is_correlated=*/false));
  params.push_back(MakeResolvedColumnRef(types::Int64Type(), old_unused,
                                         /*is_correlated=*/false));
  auto subquery_expr = MakeResolvedSubqueryExpr(
      types::BoolType(), ResolvedSubqueryExpr::EXISTS, std::move(params),
      /*in_expr=*/nullptr,
      MakeResolvedFilterScan(
          /*column_list=*/{}, MakeResolvedSingleRowScan(),
          MakeResolvedColumnRef(types::Int64Type(), old_used,
                                /*is_correlated=*/true)));

  ColumnRemappingPruner pruner(old_used, new_used, old_unused, new_unused);
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(auto rewritten, pruner.VisitAll<ResolvedSubqueryExpr>(
                                           std::move(subquery_expr)));

  // Pruning runs after parameter_list is visited by PostVisitResolvedColumn(),
  // so `new_used` is retained and `new_unused` is pruned.
  ASSERT_EQ(rewritten->parameter_list_size(), 1);
  EXPECT_EQ(rewritten->parameter_list(0)->column(), new_used);
}

}  // namespace googlesql

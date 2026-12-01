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

#include <memory>
#include <set>
#include <string>
#include <vector>

#include "googlesql/common/errors.h"
#include "googlesql/base/testing/status_matchers.h"
#include "googlesql/parser/parser.h"
#include "googlesql/public/analyzer.h"
#include "googlesql/public/analyzer_options.h"
#include "googlesql/public/options.pb.h"
#include "googlesql/public/parse_resume_location.h"
#include "googlesql/public/simple_catalog.h"
#include "googlesql/public/types/type_factory.h"
#include "googlesql/resolved_ast/resolved_ast.h"
#include "googlesql/resolved_ast/resolved_node_kind.pb.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "absl/container/btree_set.h"
#include "absl/container/flat_hash_map.h"
#include "absl/status/status.h"

namespace googlesql {
namespace {

using ::testing::ContainerEq;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::UnorderedElementsAre;
using ::absl_testing::StatusIs;

// Note: Most test coverage of TableNameResolver comes through the regular
// analyzer tests, which automatically compare the result of FindTables() with
// the resolved AST. Scripting statements, however, cannot be tested that way,
// since they are not supported by the resolver, so we cover them here.

TEST(TableNameResolver, ScriptStatementsWithFindTables) {
  std::string script = R"(
  -- DECLARE statements
  DECLARE a,b INT64;
  DECLARE c INT64 DEFAULT (SELECT SUM(x) FROM t1);
  DECLARE d, e DEFAULT (SELECT SUM(x) FROM t2);

  -- SET statements
  SET a = (SELECT SUM(x) FROM t3 FOR SYSTEM TIME AS of '2020-01-01');
  SET (b, c) = (SELECT x FROM t4 AS t4_alias);
  SET @@d = (SELECT SUM(x) FROM t5, t6);
  RAISE USING MESSAGE = (SELECT x FROM t7);
  RAISE;
  )";

  // Expected output as map(stmt index=>{tables, resolution_info}).
  absl::flat_hash_map<int, TableNamesSet> expected_table_refs;
  expected_table_refs[0] = {};
  expected_table_refs[1] = {{"t1"}};
  expected_table_refs[2] = {{"t2"}};
  expected_table_refs[3] = {{"t3"}};
  expected_table_refs[4] = {{"t4"}};
  expected_table_refs[5] = {{"t5"}, {"t6"}};
  expected_table_refs[6] = {{"t7"}};
  expected_table_refs[7] = {};

  // Parse the script and compare actual table references against expected.
  std::unique_ptr<ParserOutput> parser_output;
  GOOGLESQL_ASSERT_OK(ParseScript(
      script, ParserOptions(),
      {.mode = ERROR_MESSAGE_MULTI_LINE_WITH_CARET,
       .attach_error_location_payload =
           (ERROR_MESSAGE_MULTI_LINE_WITH_CARET == ERROR_MESSAGE_WITH_PAYLOAD),
       .stability = GetDefaultErrorMessageStability()},
      &parser_output));

  AnalyzerOptions analyzer_options;
  analyzer_options.CreateDefaultArenasIfNotSet();
  analyzer_options.mutable_language()->AddSupportedStatementKind(
      RESOLVED_ASSIGNMENT_STMT);
  analyzer_options.mutable_language()->EnableLanguageFeature(
      FEATURE_FOR_SYSTEM_TIME_AS_OF);
  TableNamesSet tables;
  ASSERT_EQ(expected_table_refs.size(),
            parser_output->script()->statement_list().size());
  int idx = 0;
  for (const ASTStatement* stmt : parser_output->script()->statement_list()) {
    // Try FindTables()
    GOOGLESQL_ASSERT_OK(ExtractTableNamesFromASTStatement(*stmt, analyzer_options, script,
                                                &tables));
    ASSERT_EQ(expected_table_refs[idx], tables);
    ++idx;
  }
}

TEST(TableNameResolver, ScriptStatementWithTimeTravel) {
  std::string script = R"(
  SET a = (SELECT SUM(x) FROM t3 FOR SYSTEM TIME AS of '2020-01-01');
  )";

  // Expected output as map(stmt index=>{tables, resolution_info}).
  TableNamesSet expected_table_refs = {{"t3"}};

  // Parse the script and compare actual table references against expected.
  std::unique_ptr<ParserOutput> parser_output;
  GOOGLESQL_ASSERT_OK(ParseScript(
      script, ParserOptions(),
      {.mode = ERROR_MESSAGE_MULTI_LINE_WITH_CARET,
       .attach_error_location_payload =
           (ERROR_MESSAGE_MULTI_LINE_WITH_CARET == ERROR_MESSAGE_WITH_PAYLOAD),
       .stability = GetDefaultErrorMessageStability()},
      &parser_output));

  AnalyzerOptions analyzer_options;
  analyzer_options.CreateDefaultArenasIfNotSet();
  analyzer_options.mutable_language()->AddSupportedStatementKind(
      RESOLVED_ASSIGNMENT_STMT);
  analyzer_options.mutable_language()->EnableLanguageFeature(
      FEATURE_FOR_SYSTEM_TIME_AS_OF);
  TableNamesSet tables;
  ASSERT_EQ(expected_table_refs.size(),
            parser_output->script()->statement_list().size());
  for (const ASTStatement* stmt : parser_output->script()->statement_list()) {
    TypeFactory type_factory;
    SimpleCatalog empty_catalog("empty_catalog", &type_factory);
    TableResolutionTimeInfoMap time_info_map;
    GOOGLESQL_ASSERT_OK(ExtractTableNamesFromASTStatement(*stmt, analyzer_options,
                                               script, &tables));
    GOOGLESQL_ASSERT_OK(ExtractTableResolutionTimeFromASTStatement(
        *stmt, analyzer_options, script, &type_factory, &empty_catalog,
        &time_info_map));
    ASSERT_EQ(expected_table_refs, tables);
    ASSERT_EQ(tables.size(), time_info_map.size());
    for (const auto& table : tables) {
      auto it = time_info_map.find(table);
      ASSERT_EQ(false, it == time_info_map.end());
      ASSERT_FALSE(it->second.has_default_resolution_time);
      ASSERT_EQ(1, it->second.exprs.size());
      const ResolvedExpr* resolved_expr =
          it->second.exprs[0].analyzer_output_with_expr->resolved_expr();
      ASSERT_EQ(resolved_expr->node_kind(), RESOLVED_LITERAL);
      ASSERT_EQ("\"2020-01-01\"",
                resolved_expr->GetAs<ResolvedLiteral>()->value().DebugString());
    }
  }
}

TEST(TableNameResolver, UnsupportedAssignmentStatements) {
  std::string script = R"(
  SET a = (SELECT SUM(x) FROM t3 FOR SYSTEM TIME AS of '2020-01-01');
  SET (b, c) = (SELECT x FROM t4 AS t4_alias);
  SET @@d = (SELECT SUM(x) FROM t5);
  )";

  // Parse the script and compare actual table references against expected.
  std::unique_ptr<ParserOutput> parser_output;
  GOOGLESQL_ASSERT_OK(ParseScript(
      script, ParserOptions(),
      {.mode = ERROR_MESSAGE_MULTI_LINE_WITH_CARET,
       .attach_error_location_payload =
           (ERROR_MESSAGE_MULTI_LINE_WITH_CARET == ERROR_MESSAGE_WITH_PAYLOAD),
       .stability = GetDefaultErrorMessageStability()},
      &parser_output));

  AnalyzerOptions analyzer_options;
  analyzer_options.CreateDefaultArenasIfNotSet();
  TableNamesSet tables;
  for (const ASTStatement* stmt : parser_output->script()->statement_list()) {
    ASSERT_THAT(ExtractTableNamesFromASTStatement(*stmt, analyzer_options,
                                                  script, &tables),
                StatusIs(absl::StatusCode::kInvalidArgument,
                         HasSubstr("Statement not supported")));
  }
}

TEST(TableNameResolver, ExtractTableNamesFromStatement) {
  std::set<std::vector<std::string>> table_names;
  std::set<std::vector<std::string>> tvf_names;
  std::string sql = R"(SELECT * FROM foo(bar), sometable.x)";

  // Extract table names without extracting tvf info
  GOOGLESQL_ASSERT_OK(
      ExtractTableNamesFromStatement(sql, AnalyzerOptions(), &table_names));
  EXPECT_THAT(table_names, UnorderedElementsAre(
                               std::vector<std::string>({"sometable", "x"})));

  // Extract table names and tvf info
  GOOGLESQL_ASSERT_OK(ExtractTableNamesFromStatement(sql, AnalyzerOptions(), &table_names,
                                           &tvf_names));
  EXPECT_THAT(tvf_names, UnorderedElementsAre(
                             ContainerEq(std::vector<std::string>{"foo"})));
}

TEST(TableNameResolver, ExtractTableNamesFromStatementMultiple) {
  std::set<std::vector<std::string>> table_names;
  std::set<std::vector<std::string>> tvf_names;
  std::string sql = R"(SELECT * FROM foo(f(x),y,12), a.b(c))";

  // Extract table names and tvf info in a case with multiple TVF
  GOOGLESQL_ASSERT_OK(ExtractTableNamesFromStatement(sql, AnalyzerOptions(), &table_names,
                                           &tvf_names));
  EXPECT_THAT(tvf_names,
              UnorderedElementsAre(ElementsAre("foo"), ElementsAre("a", "b")));
}

TEST(TableNameResolver, ExtractTableNamesFromNextStatement) {
  absl::btree_set<std::vector<std::string>> table_names;
  absl::btree_set<std::vector<std::string>> tvf_names;
  std::string sql =
      R"(SELECT * FROM foo(bar);
      SELECT * FROM f(x), g(x); SELECT * FROM a(1), b(2), c(3))";

  // Extract TVF names from multiple statements
  std::vector<std::set<std::vector<std::string>>> actual;
  googlesql::ParseResumeLocation parse_location =
      googlesql::ParseResumeLocation::FromStringView(sql);
  bool at_end_of_input = false;
  while (!at_end_of_input) {
    std::set<std::vector<std::string>> tvf_names;
    googlesql::TableNamesSet table_names_from_statement;
    GOOGLESQL_ASSERT_OK(googlesql::ExtractTableNamesFromNextStatement(
        &parse_location, AnalyzerOptions(), &table_names_from_statement,
        &at_end_of_input, &tvf_names));
    actual.push_back(tvf_names);
  }
  ASSERT_THAT(table_names, IsEmpty());
  EXPECT_THAT(
      actual,
      ElementsAre(UnorderedElementsAre(ElementsAre("foo")),
                  UnorderedElementsAre(ElementsAre("f"), ElementsAre("g")),
                  UnorderedElementsAre(ElementsAre("a"), ElementsAre("b"),
                                       ElementsAre("c"))));
}

TEST(TableNameResolver, ExtractTableNamesFromASTStatement) {
  std::set<std::vector<std::string>> table_names;
  absl::btree_set<std::vector<std::string>> tvf_names;
  std::string sql =
      R"(SELECT * FROM foo(bar);
      SELECT * FROM f(x), g(x); SELECT * FROM a(1), b(2), c(3))";

  // Extract TVF names from AST statement
  std::unique_ptr<googlesql::ParserOutput> parser_output;
  GOOGLESQL_ASSERT_OK(ParseScript(sql, googlesql::ParserOptions(),
                        {.mode = googlesql::ERROR_MESSAGE_MULTI_LINE_WITH_CARET,
                         .attach_error_location_payload =
                             (googlesql::ERROR_MESSAGE_MULTI_LINE_WITH_CARET ==
                              ERROR_MESSAGE_WITH_PAYLOAD),
                         .stability = GetDefaultErrorMessageStability()},
                        &parser_output));

  std::vector<std::set<std::vector<std::string>>> actual;
  googlesql::ParseResumeLocation parse_location =
      googlesql::ParseResumeLocation::FromStringView(sql);
  for (const googlesql::ASTStatement* stmt :
       parser_output->script()->statement_list()) {
    std::set<std::vector<std::string>> tvf_names;
    GOOGLESQL_ASSERT_OK(googlesql::ExtractTableNamesFromASTStatement(
        *stmt, AnalyzerOptions(), "", &table_names, &tvf_names));
    actual.push_back(tvf_names);
  }
  ASSERT_THAT(table_names, IsEmpty());
  EXPECT_THAT(
      actual,
      ElementsAre(UnorderedElementsAre(ElementsAre("foo")),
                  UnorderedElementsAre(ElementsAre("f"), ElementsAre("g")),
                  UnorderedElementsAre(ElementsAre("a"), ElementsAre("b"),
                                       ElementsAre("c"))));
}

TEST(TableNameResolver, ExtractTableNamesFromScript) {
  std::set<std::vector<std::string>> table_names;
  std::set<std::vector<std::string>> tvf_names;
  std::string sql =
      R"(SELECT * FROM foo(bar);
      SELECT * FROM f(x), g(x);
      SELECT a FROM T1.T2(y) as a)";

  // Extract TVF names from a script
  GOOGLESQL_ASSERT_OK(ExtractTableNamesFromScript(sql, AnalyzerOptions(), &table_names,
                                        &tvf_names));
  ASSERT_THAT(table_names, IsEmpty());
  EXPECT_THAT(tvf_names,
              UnorderedElementsAre(ElementsAre("foo"), ElementsAre("f"),
                                   ElementsAre("g"), ElementsAre("T1", "T2")));
}

TEST(TableNameResolver, ExtractTableNamesFromScriptWithSubquery) {
  std::set<std::vector<std::string>> table_names;
  std::set<std::vector<std::string>> tvf_names;
  std::string sql = R"r(
    WITH
      my_cte AS (
        SELECT x
        FROM table_name
      )
    SELECT x
    FROM my_cte
    WHERE (SELECT 1 FROM my_cte)
  )r";

  GOOGLESQL_ASSERT_OK(ExtractTableNamesFromScript(sql, AnalyzerOptions(), &table_names,
                                        &tvf_names));
  EXPECT_THAT(table_names, UnorderedElementsAre(ElementsAre("table_name")));
  ASSERT_THAT(tvf_names, IsEmpty());
}

TEST(TableNameResolver, ExtractTableNamesFromASTScript) {
  std::set<std::vector<std::string>> table_names;
  std::set<std::vector<std::string>> tvf_names;
  std::string sql =
      R"(SELECT * FROM foo(bar);
      SELECT * FROM f(x), g(x);
      SELECT col1 from T;)";

  // Extract TVF names from AST script
  std::unique_ptr<googlesql::ParserOutput> parser_output;
  GOOGLESQL_ASSERT_OK(ParseScript(sql, googlesql::ParserOptions(),
                        {.mode = googlesql::ERROR_MESSAGE_MULTI_LINE_WITH_CARET,
                         .attach_error_location_payload =
                             (googlesql::ERROR_MESSAGE_MULTI_LINE_WITH_CARET ==
                              ERROR_MESSAGE_WITH_PAYLOAD),
                         .stability = GetDefaultErrorMessageStability()},
                        &parser_output));

  const googlesql::ASTScript* script = parser_output->script();
  GOOGLESQL_ASSERT_OK(googlesql::ExtractTableNamesFromASTScript(
      *script, AnalyzerOptions(), sql, &table_names, &tvf_names));
  EXPECT_THAT(table_names, UnorderedElementsAre(ElementsAre("T")));
  EXPECT_THAT(tvf_names,
              UnorderedElementsAre(ElementsAre("foo"), ElementsAre("f"),
                                   ElementsAre("g")));
}

TEST(TableNameResolver,
     ExtractTableNamesFromCreatePropertyGraphQueryNodesOnly) {
  AnalyzerOptions analyzer_options;
  analyzer_options.CreateDefaultArenasIfNotSet();
  analyzer_options.mutable_language()->AddSupportedStatementKind(
      RESOLVED_CREATE_PROPERTY_GRAPH_STMT);
  analyzer_options.mutable_language()->EnableLanguageFeature(FEATURE_SQL_GRAPH);
  std::string sql =
      R"sql(CREATE PROPERTY GRAPH pg1
              NODE TABLES (
                pg_data_node1 as node1
              );
      )sql";
  std::set<std::vector<std::string>> table_names;
  std::set<std::vector<std::string>> tvf_names;
  GOOGLESQL_ASSERT_OK(googlesql::ExtractTableNamesFromScript(sql, analyzer_options,
                                                   &table_names, &tvf_names));
  EXPECT_THAT(table_names, UnorderedElementsAre(ElementsAre("pg_data_node1")));
  EXPECT_THAT(tvf_names, IsEmpty());
}

TEST(TableNameResolver,
     ExtractTableNamesFromCreatePropertyGraphQueryNodesAndEdges) {
  AnalyzerOptions analyzer_options;
  analyzer_options.CreateDefaultArenasIfNotSet();
  analyzer_options.mutable_language()->AddSupportedStatementKind(
      RESOLVED_CREATE_PROPERTY_GRAPH_STMT);
  analyzer_options.mutable_language()->EnableLanguageFeature(FEATURE_SQL_GRAPH);
  std::string sql =
      R"sql(CREATE PROPERTY GRAPH pg1
              NODE TABLES (
                Singers AS node1,
                Albums AS node2
              )
              EDGE TABLES (
                SingerAlbums AS edge1
                  SOURCE KEY(SingerId) REFERENCES node1(SingerId)
                  DESTINATION KEY(AlbumId) REFERENCES node2(AlbumId)
              );
      )sql";
  std::set<std::vector<std::string>> table_names;
  std::set<std::vector<std::string>> tvf_names;
  GOOGLESQL_ASSERT_OK(googlesql::ExtractTableNamesFromScript(sql, analyzer_options,
                                                   &table_names, &tvf_names));
  EXPECT_THAT(table_names, UnorderedElementsAre(ElementsAre("Singers"),
                                                ElementsAre("Albums"),
                                                ElementsAre("SingerAlbums")));
  EXPECT_THAT(tvf_names, IsEmpty());
}

TEST(TableNameResolver,
     ExtractTableNamesFromCreatePropertyGraphQueryNoNodeOrEdgeTables) {
  AnalyzerOptions analyzer_options;
  analyzer_options.CreateDefaultArenasIfNotSet();
  analyzer_options.mutable_language()->AddSupportedStatementKind(
      RESOLVED_CREATE_PROPERTY_GRAPH_STMT);
  analyzer_options.mutable_language()->EnableLanguageFeature(FEATURE_SQL_GRAPH);
  std::string sql =
      R"sql(CREATE PROPERTY GRAPH pg1
              WITH CONNECTION conn1
              OPTIONS (opt1 = 'v1');
      )sql";
  std::set<std::vector<std::string>> table_names;
  std::set<std::vector<std::string>> tvf_names;
  GOOGLESQL_ASSERT_OK(googlesql::ExtractTableNamesFromScript(sql, analyzer_options,
                                                   &table_names, &tvf_names));
  EXPECT_THAT(table_names, IsEmpty());
  EXPECT_THAT(tvf_names, IsEmpty());
}

TEST(TableNameResolver, ExtractTableNamesFromGraphQuery) {
  AnalyzerOptions analyzer_options;
  analyzer_options.CreateDefaultArenasIfNotSet();
  analyzer_options.mutable_language()->EnableLanguageFeature(FEATURE_SQL_GRAPH);
  GOOGLESQL_ASSERT_OK(analyzer_options.mutable_language()->EnableReservableKeyword(
      "GRAPH_TABLE"));

  std::string sql =
      R"sql(SELECT * FROM GRAPH_TABLE(gph1
                MATCH (p) WHERE p.name IN (SELECT name FROM T)
                COLUMNS(p.name)
            ) INNER JOIN tvf1();
      )sql";

  std::set<std::vector<std::string>> table_names;
  std::set<std::vector<std::string>> tvf_names;
  GOOGLESQL_ASSERT_OK(googlesql::ExtractTableNamesFromScript(sql, analyzer_options,
                                                   &table_names, &tvf_names));
  EXPECT_THAT(table_names, UnorderedElementsAre(ElementsAre("T")));
  EXPECT_THAT(tvf_names, UnorderedElementsAre(ElementsAre("tvf1")));
}

TEST(TableNameResolver, ExtractTableNamesFromStandaloneGqlQuery) {
  AnalyzerOptions analyzer_options;
  analyzer_options.CreateDefaultArenasIfNotSet();
  analyzer_options.mutable_language()->EnableLanguageFeature(FEATURE_SQL_GRAPH);
  analyzer_options.mutable_language()->EnableLanguageFeature(
      FEATURE_SQL_GRAPH_ADVANCED_QUERY);

  std::string sql =
      R"sql(GRAPH gph1
            MATCH (p)
            FILTER p.name IN (SELECT name FROM T)
            RETURN p.name
      )sql";

  std::set<std::vector<std::string>> table_names;
  std::set<std::vector<std::string>> tvf_names;
  GOOGLESQL_ASSERT_OK(googlesql::ExtractTableNamesFromScript(sql, analyzer_options,
                                                   &table_names, &tvf_names));
  EXPECT_THAT(table_names, UnorderedElementsAre(ElementsAre("T")));
  EXPECT_THAT(tvf_names, IsEmpty());
}

TEST(TableNameResolver, ExtractTableNamesFromGraphPatternInExistsSubQuery) {
  AnalyzerOptions analyzer_options;
  analyzer_options.CreateDefaultArenasIfNotSet();
  analyzer_options.mutable_language()->EnableLanguageFeature(FEATURE_SQL_GRAPH);
  analyzer_options.mutable_language()->EnableLanguageFeature(
      FEATURE_SQL_GRAPH_ADVANCED_QUERY);

  std::string sql =
      R"sql(GRAPH FinGraph
            RETURN EXISTS {
              Graph Fingraph
              (p:Person {Name: "Lee"})-[o:Owns]->(a:Account) where p.id IN (SELECT key_column FROM TableB join tvf() WHERE condition)
            } AS results;
      )sql";

  std::set<std::vector<std::string>> table_names;
  std::set<std::vector<std::string>> tvf_names;
  GOOGLESQL_ASSERT_OK(googlesql::ExtractTableNamesFromScript(sql, analyzer_options,
                                                   &table_names, &tvf_names));
  EXPECT_THAT(table_names, UnorderedElementsAre(ElementsAre("TableB")));
  EXPECT_THAT(tvf_names, UnorderedElementsAre(ElementsAre("tvf")));
}

TEST(TableNameResolver, ExtractTableNamesFromGraphPatternQueryNestedWhere) {
  AnalyzerOptions analyzer_options;
  analyzer_options.CreateDefaultArenasIfNotSet();
  analyzer_options.mutable_language()->EnableLanguageFeature(FEATURE_SQL_GRAPH);
  analyzer_options.mutable_language()->EnableLanguageFeature(
      FEATURE_SQL_GRAPH_ADVANCED_QUERY);

  // AST snippet:
  // QueryStatement
  //   Query
  //     Select
  //       ...
  //         ExpressionSubquery(modifier=EXISTS)
  //           Query
  //             GqlGraphPatternQuery
  //               PathExpression(my_graph)
  //               GraphPattern
  //                 GraphPathPattern
  //                   GraphNodePattern
  //                     GraphElementPatternFiller
  //                       WhereClause
  //                         ExpressionSubquery(modifier=EXISTS)
  //                           Query
  //                             Select
  //                               FromClause
  //                                 TablePathExpression(TableA)
  std::string sql =
      R"sql(SELECT EXISTS {
              GRAPH my_graph (n WHERE EXISTS(SELECT * FROM TableA))
            };
      )sql";

  std::set<std::vector<std::string>> table_names;
  std::set<std::vector<std::string>> tvf_names;
  GOOGLESQL_ASSERT_OK(googlesql::ExtractTableNamesFromScript(sql, analyzer_options,
                                                   &table_names, &tvf_names));
  EXPECT_THAT(table_names, UnorderedElementsAre(ElementsAre("TableA")));
  EXPECT_THAT(tvf_names, IsEmpty());
}

TEST(TableNameResolver, ExtractTableNamesFromGraphLinearOpsInExistsQuery) {
  AnalyzerOptions analyzer_options;
  analyzer_options.CreateDefaultArenasIfNotSet();
  analyzer_options.mutable_language()->EnableLanguageFeature(FEATURE_SQL_GRAPH);
  analyzer_options.mutable_language()->EnableLanguageFeature(
      FEATURE_SQL_GRAPH_ADVANCED_QUERY);

  std::string sql =
      R"sql(GRAPH FinGraph
            RETURN EXISTS {
              MATCH (p:Person {Name: "Bruce"})-[o:Owns]->(a:Account) where p.id in (SELECT key_column FROM TableA WHERE condition) RETURN p.name
              NEXT
              MATCH (p:Person {Name: "Lee"})-[o:Owns]->(a:Account) where p.id in (SELECT key_column FROM TableB WHERE condition) return p.name
              NEXT
              MATCH (x) CALL PER() tvf() return x
            } AS results;
      )sql";

  std::set<std::vector<std::string>> table_names;
  std::set<std::vector<std::string>> tvf_names;
  GOOGLESQL_ASSERT_OK(googlesql::ExtractTableNamesFromScript(sql, analyzer_options,
                                                   &table_names, &tvf_names));
  EXPECT_THAT(table_names, UnorderedElementsAre(ElementsAre("TableB"),
                                                ElementsAre("TableA")));
  EXPECT_THAT(tvf_names, UnorderedElementsAre(ElementsAre("tvf")));
}

TEST(TableNameResolver, ExtractTableNamesFromGraphLinearOpsQueryWithTvfCall) {
  AnalyzerOptions analyzer_options;
  analyzer_options.CreateDefaultArenasIfNotSet();
  analyzer_options.mutable_language()->EnableLanguageFeature(FEATURE_SQL_GRAPH);
  analyzer_options.mutable_language()->EnableLanguageFeature(
      FEATURE_SQL_GRAPH_ADVANCED_QUERY);

  // AST snippet:
  // QueryStatement
  //   Query
  //     Select
  //       ...
  //         ExpressionSubquery(modifier=EXISTS)
  //           Query
  //             GqlLinearOpsQuery
  //               PathExpression(my_graph)
  //               GqlOperatorList
  //                 GqlNamedCall
  //                   TVF(my_tvf)
  //                   TVFArgument
  //                     TableClause
  //                       PathExpression(TableA)
  std::string sql =
      R"sql(SELECT EXISTS {
              GRAPH my_graph CALL my_tvf(TABLE TableA)
            };
      )sql";

  std::set<std::vector<std::string>> table_names;
  std::set<std::vector<std::string>> tvf_names;
  GOOGLESQL_ASSERT_OK(googlesql::ExtractTableNamesFromScript(sql, analyzer_options,
                                                   &table_names, &tvf_names));
  EXPECT_THAT(table_names, UnorderedElementsAre(ElementsAre("TableA")));
  EXPECT_THAT(tvf_names, UnorderedElementsAre(ElementsAre("my_tvf")));
}

TEST(TableNameResolver, ExtractTableNamesFromCallGraphSubQuery) {
  AnalyzerOptions analyzer_options;
  analyzer_options.CreateDefaultArenasIfNotSet();
  analyzer_options.mutable_language()->EnableLanguageFeature(FEATURE_SQL_GRAPH);
  analyzer_options.mutable_language()->EnableLanguageFeature(
      FEATURE_SQL_GRAPH_ADVANCED_QUERY);

  std::string sql =
      R"sql(GRAPH FinGraph
            RETURN EXISTS {
              Graph Fingraph
                match (n) -[e]->{1, 3} (m)
                CALL (n, e, m) {
                  MATCH (m) -> (x) where m.id in (SELECT key_column FROM TableB WHERE condition)
                  RETURN e, x ORDER BY x.age LIMIT 3
                }
                match (x) -> (y)
                return n.age AS a1, x.age AS a2, y.age AS a3
            } AS results;
      )sql";

  std::set<std::vector<std::string>> table_names;
  std::set<std::vector<std::string>> tvf_names;
  GOOGLESQL_ASSERT_OK(googlesql::ExtractTableNamesFromScript(sql, analyzer_options,
                                                   &table_names, &tvf_names));
  EXPECT_THAT(table_names, UnorderedElementsAre(ElementsAre("TableB")));
  EXPECT_THAT(tvf_names, IsEmpty());
}

TEST(TableNameResolver, ExtractTableNamesFromValueQuery) {
  AnalyzerOptions analyzer_options;
  analyzer_options.CreateDefaultArenasIfNotSet();
  analyzer_options.mutable_language()->EnableLanguageFeature(FEATURE_SQL_GRAPH);
  analyzer_options.mutable_language()->EnableLanguageFeature(
      FEATURE_SQL_GRAPH_ADVANCED_QUERY);

  std::string sql =
      R"sql(GRAPH FinGraph
            RETURN VALUE {
              MATCH (p:Person {country: "Australia"}) where p.id in (SELECT key_column FROM TableA WHERE condition)
              RETURN p.name
              LIMIT 1
            } AS results;
      )sql";

  std::set<std::vector<std::string>> table_names;
  std::set<std::vector<std::string>> tvf_names;
  GOOGLESQL_ASSERT_OK(googlesql::ExtractTableNamesFromScript(sql, analyzer_options,
                                                   &table_names, &tvf_names));
  EXPECT_THAT(table_names, UnorderedElementsAre(ElementsAre("TableA")));
}

TEST(TableNameResolver, ExtractTableNamesFromDeleteStatementWithUsing) {
  std::set<std::vector<std::string>> table_names;
  std::string sql =
      "DELETE TargetTable AS t USING SourceTable1 AS s1, SourceTable2 AS s2 "
      "WHERE t.k = s1.k AND s1.x = s2.x";

  AnalyzerOptions analyzer_options;
  analyzer_options.mutable_language()->AddSupportedStatementKind(
      RESOLVED_DELETE_STMT);
  GOOGLESQL_ASSERT_OK(
      ExtractTableNamesFromStatement(sql, analyzer_options, &table_names));
  EXPECT_THAT(table_names, UnorderedElementsAre(ElementsAre("TargetTable"),
                                                ElementsAre("SourceTable1"),
                                                ElementsAre("SourceTable2")));
}

TEST(TableNameResolver,
     ExtractTableNamesFromDeleteStatementWithUsingJoinAndSubquery) {
  std::set<std::vector<std::string>> table_names;
  std::string sql =
      "DELETE TargetTable AS t "
      "USING SourceTable1 AS s1 "
      "JOIN (SELECT * FROM SubqueryTable) AS s2 ON s1.id = s2.id "
      "WHERE t.k = s1.k";

  AnalyzerOptions analyzer_options;
  analyzer_options.mutable_language()->AddSupportedStatementKind(
      RESOLVED_DELETE_STMT);
  GOOGLESQL_ASSERT_OK(
      ExtractTableNamesFromStatement(sql, analyzer_options, &table_names));
  EXPECT_THAT(table_names, UnorderedElementsAre(ElementsAre("TargetTable"),
                                                ElementsAre("SourceTable1"),
                                                ElementsAre("SubqueryTable")));
}

TEST(TableNameResolver, ExtractTableNamesFromDeleteStatementWithUsingTvf) {
  std::set<std::vector<std::string>> table_names;
  std::set<std::vector<std::string>> tvf_names;
  std::string sql =
      "DELETE TargetTable AS t USING MyTvf(1) AS tvf WHERE t.k = tvf.k";

  AnalyzerOptions analyzer_options;
  analyzer_options.mutable_language()->AddSupportedStatementKind(
      RESOLVED_DELETE_STMT);
  GOOGLESQL_ASSERT_OK(ExtractTableNamesFromStatement(sql, analyzer_options, &table_names,
                                           &tvf_names));
  EXPECT_THAT(table_names, UnorderedElementsAre(ElementsAre("TargetTable")));
  EXPECT_THAT(tvf_names, UnorderedElementsAre(ElementsAre("MyTvf")));
}

TEST(TableNameResolver, ExtractTableNamesFromParenthesizedTableClause) {
  AnalyzerOptions analyzer_options;
  std::set<std::vector<std::string>> table_names;
  std::set<std::vector<std::string>> tvf_names;
  std::string sql = R"sql(
      SELECT *
      FROM MyTvf1(
          TABLE(TableA PARTITION BY k ORDER BY v),
          TABLE((SELECT * FROM TableB) PARTITION BY (SELECT k FROM TableC)),
          arg => TABLE((SELECT * FROM TableD)
                       ORDER BY (SELECT v FROM TableE)),
          TABLE(MyTvf2(TABLE(TableF)) PARTITION BY k))
  )sql";

  GOOGLESQL_ASSERT_OK(ExtractTableNamesFromStatement(sql, analyzer_options, &table_names,
                                           &tvf_names));
  EXPECT_THAT(table_names, UnorderedElementsAre(
                               ElementsAre("TableA"), ElementsAre("TableB"),
                               ElementsAre("TableC"), ElementsAre("TableD"),
                               ElementsAre("TableE"), ElementsAre("TableF")));
  EXPECT_THAT(tvf_names, UnorderedElementsAre(ElementsAre("MyTvf1"),
                                              ElementsAre("MyTvf2")));
}

TEST(TableNameResolver, ExtractTableNamesFromPipeCallWithPartitionAndOrder) {
  AnalyzerOptions analyzer_options;
  analyzer_options.mutable_language()->EnableLanguageFeature(FEATURE_PIPES);
  std::set<std::vector<std::string>> table_names;
  std::set<std::vector<std::string>> tvf_names;
  std::string sql = R"sql(
      FROM TableA AS a
      |> CALL MyTvf1() AS t1
         PARTITION BY (SELECT k FROM TableB), (SELECT k FROM a.correlated_array)
         ORDER BY (SELECT v FROM TableC), (SELECT v FROM t1.uncorrelated_table)
      |> CALL MyTvf2(TABLE(TableD PARTITION BY k))
         PARTITION BY (SELECT k FROM t1.correlated_array) ORDER BY v
  )sql";

  GOOGLESQL_ASSERT_OK(ExtractTableNamesFromStatement(sql, analyzer_options, &table_names,
                                           &tvf_names));
  EXPECT_THAT(table_names,
              UnorderedElementsAre(ElementsAre("TableA"), ElementsAre("TableB"),
                                   ElementsAre("TableC"), ElementsAre("TableD"),
                                   ElementsAre("t1", "uncorrelated_table")));
  EXPECT_THAT(tvf_names, UnorderedElementsAre(ElementsAre("MyTvf1"),
                                              ElementsAre("MyTvf2")));
}

TEST(TableNameResolver, ExtractTableResolutionTimeFromCloneDataStatement) {
  const std::string sql =
      "CLONE DATA INTO TargetTable "
      "FROM SourceTable1 FOR SYSTEM_TIME AS OF '2020-01-01' "
      "UNION ALL SourceTable2";

  AnalyzerOptions analyzer_options;
  analyzer_options.CreateDefaultArenasIfNotSet();
  analyzer_options.mutable_language()->AddSupportedStatementKind(
      RESOLVED_CLONE_DATA_STMT);

  TableNamesSet table_names;
  GOOGLESQL_ASSERT_OK(
      ExtractTableNamesFromStatement(sql, analyzer_options, &table_names));
  EXPECT_THAT(table_names, UnorderedElementsAre(ElementsAre("TargetTable"),
                                                ElementsAre("SourceTable1"),
                                                ElementsAre("SourceTable2")));

  TypeFactory type_factory;
  SimpleCatalog empty_catalog("empty_catalog", &type_factory);
  TableResolutionTimeInfoMap time_info_map;
  std::unique_ptr<ParserOutput> parser_output;
  EXPECT_THAT(ExtractTableResolutionTimeFromStatement(
                  sql, analyzer_options, &type_factory, &empty_catalog,
                  &time_info_map, &parser_output),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("FOR SYSTEM_TIME AS OF is not supported")));

  analyzer_options.mutable_language()->EnableLanguageFeature(
      FEATURE_FOR_SYSTEM_TIME_AS_OF);
  time_info_map.clear();
  GOOGLESQL_ASSERT_OK(ExtractTableResolutionTimeFromStatement(
      sql, analyzer_options, &type_factory, &empty_catalog, &time_info_map,
      &parser_output));
  ASSERT_EQ(time_info_map.size(), 3);

  const TableResolutionTimeInfo& target_info = time_info_map[{"TargetTable"}];
  EXPECT_TRUE(target_info.has_default_resolution_time);
  EXPECT_THAT(target_info.exprs, IsEmpty());

  const TableResolutionTimeInfo& source1_info = time_info_map[{"SourceTable1"}];
  EXPECT_FALSE(source1_info.has_default_resolution_time);
  ASSERT_EQ(source1_info.exprs.size(), 1);
  const ResolvedExpr* resolved_expr =
      source1_info.exprs[0].analyzer_output_with_expr->resolved_expr();
  ASSERT_EQ(resolved_expr->node_kind(), RESOLVED_LITERAL);
  EXPECT_EQ(resolved_expr->GetAs<ResolvedLiteral>()->value().DebugString(),
            "\"2020-01-01\"");

  const TableResolutionTimeInfo& source2_info = time_info_map[{"SourceTable2"}];
  EXPECT_TRUE(source2_info.has_default_resolution_time);
  EXPECT_THAT(source2_info.exprs, IsEmpty());
}

TEST(TableNameResolver, ExtractTableNamesFromInsertOrUpdateUsingDefault) {
  AnalyzerOptions analyzer_options;
  analyzer_options.mutable_language()->AddSupportedStatementKind(
      RESOLVED_INSERT_STMT);
  analyzer_options.mutable_language()->EnableLanguageFeature(
      FEATURE_INSERT_OR_UPDATE_USING);

  {
    std::set<std::vector<std::string>> table_names;
    std::set<std::vector<std::string>> tvf_names;
    std::string sql = R"sql(
        INSERT OR UPDATE INTO TargetTable (
          k,
          v USING FUNCTION CONCAT DEFAULT (SELECT x FROM DefaultTable),
          w USING FUNCTION CONCAT DEFAULT (SELECT y FROM MyTvf(1)),
          u USING FUNCTION CONCAT
            DEFAULT (SELECT z FROM TargetTable.CatalogTable)
        )
        VALUES (1, "a", "b", "c")
    )sql";
    GOOGLESQL_ASSERT_OK(ExtractTableNamesFromStatement(sql, analyzer_options,
                                             &table_names, &tvf_names));
    EXPECT_THAT(table_names,
                UnorderedElementsAre(
                    ElementsAre("TargetTable"), ElementsAre("DefaultTable"),
                    ElementsAre("TargetTable", "CatalogTable")));
    EXPECT_THAT(tvf_names, UnorderedElementsAre(ElementsAre("MyTvf")));
  }

  {
    analyzer_options.mutable_language()->AddSupportedStatementKind(
        RESOLVED_GENERALIZED_QUERY_STMT);
    analyzer_options.mutable_language()->EnableLanguageFeature(FEATURE_PIPES);
    analyzer_options.mutable_language()->EnableLanguageFeature(
        FEATURE_PIPE_INSERT);
    std::set<std::vector<std::string>> table_names;
    std::string sql = R"sql(
        WITH cte AS (SELECT "x" AS v)
        FROM SourceTable AS src
        |> INSERT OR UPDATE INTO TargetTable (
             k,
             v USING FUNCTION CONCAT
               DEFAULT (SELECT v FROM cte UNION ALL SELECT v FROM DefaultTable),
             u USING FUNCTION CONCAT
               DEFAULT (SELECT z FROM src.CatalogTable)
           )
    )sql";
    GOOGLESQL_ASSERT_OK(
        ExtractTableNamesFromStatement(sql, analyzer_options, &table_names));
    EXPECT_THAT(table_names,
                UnorderedElementsAre(ElementsAre("SourceTable"),
                                     ElementsAre("TargetTable"),
                                     ElementsAre("DefaultTable"),
                                     ElementsAre("src", "CatalogTable")));
  }
}

TEST(TableNameResolver, ExtractTableNamesFromQualifyWithTvf) {
  AnalyzerOptions analyzer_options;
  analyzer_options.mutable_language()->EnableLanguageFeature(FEATURE_QUALIFY);
  std::set<std::vector<std::string>> table_names;
  std::set<std::vector<std::string>> tvf_names;
  std::string sql = R"sql(
      SELECT a.x
      FROM TableA AS a
      WHERE true
      QUALIFY ROW_NUMBER() OVER () = (
        SELECT COUNT(*) FROM MyTvf(TABLE TableB), a.correlated_array
      )
  )sql";
  GOOGLESQL_ASSERT_OK(ExtractTableNamesFromStatement(sql, analyzer_options, &table_names,
                                           &tvf_names));
  EXPECT_THAT(table_names, UnorderedElementsAre(ElementsAre("TableA"),
                                                ElementsAre("TableB")));
  EXPECT_THAT(tvf_names, UnorderedElementsAre(ElementsAre("MyTvf")));
}

TEST(TableNameResolver, ExtractTableNamesFromPipeIfBranchesAndScoping) {
  AnalyzerOptions analyzer_options;
  analyzer_options.mutable_language()->EnableLanguageFeature(FEATURE_PIPES);
  analyzer_options.mutable_language()->EnableLanguageFeature(FEATURE_PIPE_IF);
  std::set<std::vector<std::string>> table_names;
  std::string sql = R"sql(
      FROM BaseTable AS b
      |> IF true THEN (
           |> WITH LocalCte AS (SELECT 1 AS k FROM ThenCteTable)
           |> JOIN LocalCte USING (k)
           |> CROSS JOIN b.correlated_arr
         )
         ELSEIF false THEN (
           |> JOIN LocalCte USING (k)
           |> JOIN ElseIfTable USING (k)
         )
         ELSE (
           |> JOIN ElseTable USING (k)
         )
      |> JOIN AfterIfTable USING (k)
  )sql";
  GOOGLESQL_ASSERT_OK(
      ExtractTableNamesFromStatement(sql, analyzer_options, &table_names));
  // LocalCte defined in the THEN branch does not hide LocalCte in ELSEIF.
  EXPECT_THAT(table_names,
              UnorderedElementsAre(
                  ElementsAre("BaseTable"), ElementsAre("ThenCteTable"),
                  ElementsAre("LocalCte"), ElementsAre("ElseIfTable"),
                  ElementsAre("ElseTable"), ElementsAre("AfterIfTable")));
}

TEST(TableNameResolver, ExtractTableNamesFromNestedDml) {
  AnalyzerOptions analyzer_options;
  analyzer_options.mutable_language()->AddSupportedStatementKind(
      RESOLVED_UPDATE_STMT);
  std::set<std::vector<std::string>> table_names;
  std::string sql = R"sql(
      UPDATE OuterTable AS o
      SET (
        UPDATE o.arr AS elem
        SET x = (SELECT MAX(x) FROM SubTable1)
        WHERE EXISTS(SELECT 1 FROM elem.sub_arr)
          AND EXISTS(SELECT 1 FROM o.other_arr)
      ),
      (
        DELETE FROM o.arr2
        WHERE EXISTS(SELECT 1 FROM SubTable2)
      ),
      (
        INSERT INTO o.arr3
        SELECT * FROM SubTable3
      )
      WHERE true
  )sql";
  GOOGLESQL_ASSERT_OK(
      ExtractTableNamesFromStatement(sql, analyzer_options, &table_names));
  EXPECT_THAT(
      table_names,
      UnorderedElementsAre(ElementsAre("OuterTable"), ElementsAre("SubTable1"),
                           ElementsAre("SubTable2"), ElementsAre("SubTable3")));
}

TEST(TableNameResolver, ExtractTableNamesFromScriptForIn) {
  AnalyzerOptions analyzer_options;
  analyzer_options.mutable_language()->EnableLanguageFeature(FEATURE_FOR_IN);
  std::set<std::vector<std::string>> table_names;
  std::string sql = R"sql(
      FOR x IN (SELECT * FROM LoopTable)
      DO
        SELECT * FROM BodyTable;
      END FOR;
  )sql";
  GOOGLESQL_ASSERT_OK(ExtractTableNamesFromScript(sql, analyzer_options, &table_names));
  EXPECT_THAT(table_names, UnorderedElementsAre(ElementsAre("LoopTable"),
                                                ElementsAre("BodyTable")));
}

TEST(TableNameResolver, ExtractTableNamesFromGraphTableAlias) {
  AnalyzerOptions analyzer_options;
  analyzer_options.CreateDefaultArenasIfNotSet();
  analyzer_options.mutable_language()->EnableLanguageFeature(FEATURE_SQL_GRAPH);
  GOOGLESQL_ASSERT_OK(analyzer_options.mutable_language()->EnableReservableKeyword(
      "GRAPH_TABLE"));
  std::set<std::vector<std::string>> table_names;
  std::string sql = R"sql(
      SELECT *
      FROM GRAPH_TABLE(gph1
        MATCH (p) WHERE p.id IN (SELECT id FROM TableA)
        COLUMNS(p.arr)
      ) AS g,
      g.arr
  )sql";
  GOOGLESQL_ASSERT_OK(
      ExtractTableNamesFromStatement(sql, analyzer_options, &table_names));
  EXPECT_THAT(table_names, UnorderedElementsAre(ElementsAre("TableA")));
}

TEST(TableNameResolver, ExtractTableNamesFromInsertOnConflict) {
  AnalyzerOptions analyzer_options;
  analyzer_options.mutable_language()->AddSupportedStatementKind(
      RESOLVED_INSERT_STMT);
  std::set<std::vector<std::string>> table_names;
  std::string sql = R"sql(
      INSERT INTO TargetTable (k, v)
      VALUES (1, 'a')
      ON CONFLICT(k) DO UPDATE
      SET v = (SELECT MAX(v) FROM LookupTable)
      WHERE EXISTS(SELECT 1 FROM FilterTable)
        AND EXISTS(SELECT 1 FROM TargetTable.arr)
        AND EXISTS(SELECT 1 FROM excluded.arr)
  )sql";
  GOOGLESQL_ASSERT_OK(
      ExtractTableNamesFromStatement(sql, analyzer_options, &table_names));
  EXPECT_THAT(table_names, UnorderedElementsAre(ElementsAre("TargetTable"),
                                                ElementsAre("LookupTable"),
                                                ElementsAre("FilterTable")));
}

TEST(TableNameResolver, ExtractTableNamesFromInsertSelectNotShadowedByTarget) {
  AnalyzerOptions analyzer_options;
  analyzer_options.mutable_language()->AddSupportedStatementKind(
      RESOLVED_INSERT_STMT);
  std::set<std::vector<std::string>> table_names;
  std::string sql = R"sql(
      INSERT INTO TargetTable (k, v)
      SELECT k, v FROM TargetTable.SourceTable
  )sql";
  GOOGLESQL_ASSERT_OK(
      ExtractTableNamesFromStatement(sql, analyzer_options, &table_names));
  EXPECT_THAT(table_names,
              UnorderedElementsAre(ElementsAre("TargetTable"),
                                   ElementsAre("TargetTable", "SourceTable")));
}

TEST(TableNameResolver, ExtractTableNamesFromAlterTableColumnForeignKey) {
  AnalyzerOptions analyzer_options;
  analyzer_options.mutable_language()->AddSupportedStatementKind(
      RESOLVED_ALTER_TABLE_STMT);
  std::set<std::vector<std::string>> table_names;
  std::string sql = R"sql(
      ALTER TABLE AlteredTable
      ADD COLUMN ref_id INT64 REFERENCES RefTable(id)
  )sql";
  GOOGLESQL_ASSERT_OK(
      ExtractTableNamesFromStatement(sql, analyzer_options, &table_names));
  EXPECT_THAT(table_names, UnorderedElementsAre(ElementsAre("RefTable")));
}

TEST(TableNameResolver, ExtractTableNamesFromLateralSubquery) {
  AnalyzerOptions analyzer_options;
  analyzer_options.mutable_language()->EnableLanguageFeature(
      FEATURE_LATERAL_JOIN);
  std::set<std::vector<std::string>> table_names;
  std::string sql = R"sql(
      SELECT *
      FROM ArrayTypes AS a
      CROSS JOIN LATERAL (SELECT * FROM a.Int32Array, OtherTable)
  )sql";
  GOOGLESQL_ASSERT_OK(
      ExtractTableNamesFromStatement(sql, analyzer_options, &table_names));
  EXPECT_THAT(table_names, UnorderedElementsAre(ElementsAre("ArrayTypes"),
                                                ElementsAre("OtherTable")));
}

TEST(TableNameResolver, ExtractTableNamesFromLateralTvf) {
  AnalyzerOptions analyzer_options;
  analyzer_options.mutable_language()->EnableLanguageFeature(
      FEATURE_LATERAL_JOIN);
  std::set<std::vector<std::string>> table_names;
  std::set<std::vector<std::string>> tvf_names;
  std::string sql = R"sql(
      SELECT *
      FROM ArrayTypes AS a
      CROSS JOIN LATERAL MyTvf(TABLE a.Int32Array)
  )sql";
  GOOGLESQL_ASSERT_OK(ExtractTableNamesFromStatement(sql, analyzer_options, &table_names,
                                           &tvf_names));
  EXPECT_THAT(table_names, UnorderedElementsAre(ElementsAre("ArrayTypes")));
  EXPECT_THAT(tvf_names, UnorderedElementsAre(ElementsAre("MyTvf")));
}

TEST(TableNameResolver, ExtractTableNamesFromNonLateralSubquery) {
  AnalyzerOptions analyzer_options;
  analyzer_options.mutable_language()->EnableLanguageFeature(
      FEATURE_LATERAL_JOIN);
  // Non-lateral table subquery cannot correlate with preceding FROM aliases.
  std::set<std::vector<std::string>> table_names;
  std::string sql = R"sql(
      SELECT *
      FROM ArrayTypes AS a
      CROSS JOIN (SELECT * FROM a.CatalogTable)
  )sql";
  GOOGLESQL_ASSERT_OK(
      ExtractTableNamesFromStatement(sql, analyzer_options, &table_names));
  EXPECT_THAT(table_names,
              UnorderedElementsAre(ElementsAre("ArrayTypes"),
                                   ElementsAre("a", "CatalogTable")));
}

struct DmlSourceScopingTestCase {
  std::string name;
  ResolvedNodeKind statement_kind;
  std::string sql;
};

class DmlSourceNotShadowedByTargetTest
    : public ::testing::TestWithParam<DmlSourceScopingTestCase> {};

TEST_P(DmlSourceNotShadowedByTargetTest, ExtractsSourceTable) {
  const DmlSourceScopingTestCase& test_case = GetParam();
  AnalyzerOptions analyzer_options;
  analyzer_options.mutable_language()->AddSupportedStatementKind(
      test_case.statement_kind);
  std::set<std::vector<std::string>> table_names;
  GOOGLESQL_ASSERT_OK(ExtractTableNamesFromStatement(test_case.sql, analyzer_options,
                                           &table_names));
  EXPECT_THAT(table_names,
              UnorderedElementsAre(ElementsAre("MySchema"),
                                   ElementsAre("MySchema", "SourceTable")));
}

INSTANTIATE_TEST_SUITE_P(
    TableNameResolver, DmlSourceNotShadowedByTargetTest,
    ::testing::Values(
        DmlSourceScopingTestCase{
            .name = "Merge",
            .statement_kind = RESOLVED_MERGE_STMT,
            .sql = R"sql(
                MERGE MySchema
                USING MySchema.SourceTable AS src
                ON false
                WHEN MATCHED THEN DELETE
            )sql",
        },
        DmlSourceScopingTestCase{
            .name = "Update",
            .statement_kind = RESOLVED_UPDATE_STMT,
            .sql = R"sql(
                UPDATE MySchema
                SET x = 1
                FROM MySchema.SourceTable AS src
                WHERE true
            )sql",
        },
        DmlSourceScopingTestCase{
            .name = "Delete",
            .statement_kind = RESOLVED_DELETE_STMT,
            .sql = R"sql(
                DELETE FROM MySchema
                USING MySchema.SourceTable AS src
                WHERE true
            )sql",
        }),
    [](const ::testing::TestParamInfo<DmlSourceScopingTestCase>& info) {
      return info.param.name;
    });

TEST(TableNameResolver, ExtractTableNamesFromSubpipelineExternalScope) {
  SimpleTable default_table("MySchema");
  AnalyzerOptions analyzer_options;
  analyzer_options.mutable_language()->AddSupportedStatementKind(
      RESOLVED_SUBPIPELINE_STMT);
  analyzer_options.mutable_language()->EnableLanguageFeature(FEATURE_PIPES);
  analyzer_options.set_default_table_for_subpipeline_stmt(&default_table);

  std::set<std::vector<std::string>> table_names;
  std::string sql = R"sql(
      |> WITH cte AS (SELECT * FROM MySchema.CteTable)
      |> JOIN cte USING (k)
      |> JOIN (SELECT * FROM MySchema.JoinTable) USING (k)
      |> WHERE EXISTS(SELECT 1 FROM MySchema.arr)
  )sql";
  GOOGLESQL_ASSERT_OK(
      ExtractTableNamesFromStatement(sql, analyzer_options, &table_names));
  EXPECT_THAT(table_names,
              UnorderedElementsAre(ElementsAre("MySchema"),
                                   ElementsAre("MySchema", "CteTable"),
                                   ElementsAre("MySchema", "JoinTable")));
}

TEST(TableNameResolver, ExtractTableNamesSkipsCreateProcedureBody) {
  AnalyzerOptions analyzer_options;
  analyzer_options.mutable_language()->AddSupportedStatementKind(
      RESOLVED_CREATE_PROCEDURE_STMT);
  std::set<std::vector<std::string>> table_names;
  std::string sql = R"sql(
      CREATE PROCEDURE p()
      OPTIONS (x = (SELECT 1 FROM OptTable))
      BEGIN
        SELECT * FROM BodyTable;
      END
  )sql";
  GOOGLESQL_ASSERT_OK(
      ExtractTableNamesFromStatement(sql, analyzer_options, &table_names));
  EXPECT_THAT(table_names, UnorderedElementsAre(ElementsAre("OptTable")));
}

TEST(TableNameResolver,
     ExtractTableNamesSkipsStatementWithPipeOperatorsSuffix) {
  AnalyzerOptions analyzer_options;
  analyzer_options.mutable_language()->AddSupportedStatementKind(
      RESOLVED_STATEMENT_WITH_PIPE_OPERATORS_STMT);
  analyzer_options.mutable_language()->AddSupportedStatementKind(
      RESOLVED_SHOW_STMT);
  analyzer_options.mutable_language()->EnableLanguageFeature(FEATURE_PIPES);
  analyzer_options.mutable_language()->EnableLanguageFeature(
      FEATURE_STATEMENT_WITH_PIPE_OPERATORS);
  std::set<std::vector<std::string>> table_names;
  std::string sql = "SHOW TABLES |> JOIN SuffixTable USING (k)";
  GOOGLESQL_ASSERT_OK(
      ExtractTableNamesFromStatement(sql, analyzer_options, &table_names));
  EXPECT_THAT(table_names, ::testing::IsEmpty());
}

TEST(TableNameResolver, ExtractTableNamesFromCreateModelAliasedQueryDisabled) {
  AnalyzerOptions analyzer_options;
  analyzer_options.mutable_language()->AddSupportedStatementKind(
      RESOLVED_CREATE_MODEL_STMT);
  std::set<std::vector<std::string>> table_names;
  std::string sql = R"sql(
      CREATE MODEL m AS (
        training_data AS (SELECT * FROM T1)
      )
  )sql";
  GOOGLESQL_ASSERT_OK(
      ExtractTableNamesFromStatement(sql, analyzer_options, &table_names));
  EXPECT_THAT(table_names, ::testing::IsEmpty());
}

TEST(TableNameResolver, ExtractTableNamesFromCreateModelAliasedQueryEnabled) {
  AnalyzerOptions analyzer_options;
  analyzer_options.mutable_language()->AddSupportedStatementKind(
      RESOLVED_CREATE_MODEL_STMT);
  analyzer_options.mutable_language()->EnableLanguageFeature(
      FEATURE_CREATE_MODEL_WITH_ALIASED_QUERY_LIST);
  std::set<std::vector<std::string>> table_names;
  std::string sql = R"sql(
      CREATE MODEL m AS (
        training_data AS (SELECT * FROM T1)
      )
  )sql";
  GOOGLESQL_ASSERT_OK(
      ExtractTableNamesFromStatement(sql, analyzer_options, &table_names));
  EXPECT_THAT(table_names, UnorderedElementsAre(ElementsAre("T1")));
}

TEST(TableNameResolver, ExtractTableNamesFromNonLateralTvfArgs) {
  AnalyzerOptions analyzer_options;
  std::set<std::vector<std::string>> table_names;
  std::set<std::vector<std::string>> tvf_names;
  std::string sql = R"sql(
      SELECT *
      FROM MySchema,
           MyTvf((SELECT * FROM MySchema.CatalogTable),
                 arg => TABLE MySchema.NamedTable)
  )sql";
  GOOGLESQL_ASSERT_OK(ExtractTableNamesFromStatement(sql, analyzer_options, &table_names,
                                           &tvf_names));
  EXPECT_THAT(table_names,
              UnorderedElementsAre(ElementsAre("MySchema"),
                                   ElementsAre("MySchema", "CatalogTable"),
                                   ElementsAre("MySchema", "NamedTable")));
  EXPECT_THAT(tvf_names, UnorderedElementsAre(ElementsAre("MyTvf")));
}

TEST(TableNameResolver, ExtractTableNamesFromPipeCallArgs) {
  AnalyzerOptions analyzer_options;
  analyzer_options.mutable_language()->EnableLanguageFeature(FEATURE_PIPES);
  std::set<std::vector<std::string>> table_names;
  std::set<std::vector<std::string>> tvf_names;
  std::string sql = R"sql(
      FROM MySchema
      |> CALL MyTvf((SELECT * FROM MySchema.CatalogTable))
  )sql";
  GOOGLESQL_ASSERT_OK(ExtractTableNamesFromStatement(sql, analyzer_options, &table_names,
                                           &tvf_names));
  EXPECT_THAT(table_names,
              UnorderedElementsAre(ElementsAre("MySchema"),
                                   ElementsAre("MySchema", "CatalogTable")));
  EXPECT_THAT(tvf_names, UnorderedElementsAre(ElementsAre("MyTvf")));
}

TEST(TableNameResolver, ExtractTableNamesFromPipeRecursiveUnionSubpipeline) {
  AnalyzerOptions analyzer_options;
  analyzer_options.mutable_language()->EnableLanguageFeature(FEATURE_PIPES);
  analyzer_options.mutable_language()->EnableLanguageFeature(
      FEATURE_PIPE_RECURSIVE_UNION);
  std::set<std::vector<std::string>> table_names;
  std::string sql = R"sql(
      FROM MySchema
      |> RECURSIVE UNION ALL (
           |> JOIN MySchema.OtherTable USING (k)
           |> WHERE EXISTS(SELECT 1 FROM r.Int32Array)
         ) AS r
      |> WHERE EXISTS(SELECT 1 FROM r.Int32Array)
  )sql";
  GOOGLESQL_ASSERT_OK(
      ExtractTableNamesFromStatement(sql, analyzer_options, &table_names));
  EXPECT_THAT(table_names,
              UnorderedElementsAre(ElementsAre("MySchema"),
                                   ElementsAre("MySchema", "OtherTable")));
}

TEST(TableNameResolver, ExtractTableNamesFromPipeRecursiveUnionSubquery) {
  AnalyzerOptions analyzer_options;
  analyzer_options.mutable_language()->EnableLanguageFeature(FEATURE_PIPES);
  analyzer_options.mutable_language()->EnableLanguageFeature(
      FEATURE_PIPE_RECURSIVE_UNION);
  std::set<std::vector<std::string>> table_names;
  std::string sql = R"sql(
      FROM MySchema
      |> RECURSIVE UNION ALL (
           SELECT * FROM r JOIN MySchema.OtherTable USING (k)
         ) AS r
      |> WHERE EXISTS(SELECT 1 FROM r.Int32Array)
  )sql";
  GOOGLESQL_ASSERT_OK(
      ExtractTableNamesFromStatement(sql, analyzer_options, &table_names));
  EXPECT_THAT(table_names,
              UnorderedElementsAre(ElementsAre("MySchema"),
                                   ElementsAre("MySchema", "OtherTable")));
}

TEST(TableNameResolver, ExtractTableNamesFromPipeSetOperation) {
  AnalyzerOptions analyzer_options;
  analyzer_options.mutable_language()->EnableLanguageFeature(FEATURE_PIPES);
  std::set<std::vector<std::string>> table_names;
  std::string sql = R"sql(
      FROM MySchema
      |> UNION ALL (SELECT * FROM MySchema.OtherTable)
  )sql";
  GOOGLESQL_ASSERT_OK(
      ExtractTableNamesFromStatement(sql, analyzer_options, &table_names));
  EXPECT_THAT(table_names,
              UnorderedElementsAre(ElementsAre("MySchema"),
                                   ElementsAre("MySchema", "OtherTable")));
}

TEST(TableNameResolver, ExtractTableNamesFromPipeIfPropagatesBranchAlias) {
  AnalyzerOptions analyzer_options;
  analyzer_options.mutable_language()->EnableLanguageFeature(FEATURE_PIPES);
  analyzer_options.mutable_language()->EnableLanguageFeature(FEATURE_PIPE_IF);
  std::set<std::vector<std::string>> table_names;
  std::string sql = R"sql(
      FROM ArrayTypes
      |> IF true THEN (|> AS a) ELSE (|> AS b)
      |> WHERE EXISTS(SELECT 1 FROM a.Int32Array)
           AND EXISTS(SELECT 1 FROM b.Int32Array)
  )sql";
  GOOGLESQL_ASSERT_OK(
      ExtractTableNamesFromStatement(sql, analyzer_options, &table_names));
  EXPECT_THAT(table_names, UnorderedElementsAre(ElementsAre("ArrayTypes")));
}

TEST(TableNameResolver, ExtractTableNamesFromVersioningClauses) {
  AnalyzerOptions analyzer_options;
  std::set<std::vector<std::string>> table_names;
  GOOGLESQL_ASSERT_OK(ExtractTableNamesFromStatement(
      "SELECT * "
      "FROM TableA AT (version => 1) AS a, "
      "     MyTvf(TABLE TableB AT (version => 1)), "
      "     MyTvf2(arg => TABLE TableC AT (version => 1))",
      analyzer_options, &table_names));
  EXPECT_THAT(table_names,
              UnorderedElementsAre(ElementsAre("TableA"), ElementsAre("TableB"),
                                   ElementsAre("TableC")));

  GOOGLESQL_ASSERT_OK(ExtractTableNamesFromStatement("TABLE TableD AT (version => 1)",
                                           analyzer_options, &table_names));
  EXPECT_THAT(table_names, UnorderedElementsAre(ElementsAre("TableD")));
}

TEST(TableNameResolver, ExtractTableResolutionTimeUnsupportedVersionClauses) {
  AnalyzerOptions analyzer_options;
  analyzer_options.CreateDefaultArenasIfNotSet();
  analyzer_options.mutable_language()->EnableLanguageFeature(
      FEATURE_FOR_SYSTEM_TIME_AS_OF);
  TypeFactory type_factory;
  SimpleCatalog empty_catalog("empty_catalog", &type_factory);
  TableResolutionTimeInfoMap time_info_map;
  std::unique_ptr<ParserOutput> parser_output;

  EXPECT_THAT(ExtractTableResolutionTimeFromStatement(
                  "SELECT * FROM t FOR TIMESTAMP AS OF CURRENT_TIMESTAMP()",
                  analyzer_options, &type_factory, &empty_catalog,
                  &time_info_map, &parser_output),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("FOR TIMESTAMP AS OF is not supported")));

  EXPECT_THAT(
      ExtractTableResolutionTimeFromStatement(
          "SELECT * FROM t FOR VERSION AS OF 'v1'", analyzer_options,
          &type_factory, &empty_catalog, &time_info_map, &parser_output),
      StatusIs(absl::StatusCode::kInvalidArgument,
               HasSubstr("FOR VERSION AS OF is not supported")));

  EXPECT_THAT(
      ExtractTableResolutionTimeFromStatement(
          "SELECT * FROM t AT (version => 'v1')", analyzer_options,
          &type_factory, &empty_catalog, &time_info_map, &parser_output),
      StatusIs(absl::StatusCode::kInvalidArgument,
               HasSubstr("AT versioning clause on tables is not supported")));

  EXPECT_THAT(
      ExtractTableResolutionTimeFromStatement(
          "TABLE t AT (version => 'v1')", analyzer_options, &type_factory,
          &empty_catalog, &time_info_map, &parser_output),
      StatusIs(absl::StatusCode::kInvalidArgument,
               HasSubstr("AT versioning clause on tables is not supported")));

  EXPECT_THAT(
      ExtractTableResolutionTimeFromStatement(
          "SELECT * FROM tvf(TABLE t AT (version => 'v1'))", analyzer_options,
          &type_factory, &empty_catalog, &time_info_map, &parser_output),
      StatusIs(absl::StatusCode::kInvalidArgument,
               HasSubstr("AT versioning clause on tables is not supported")));
}

// Returns options that enable STRING literal table references (FROM 'path'),
// pipe syntax, and FOR SYSTEM_TIME AS OF.
AnalyzerOptions StringLiteralTableReferencesOptions() {
  AnalyzerOptions analyzer_options;
  analyzer_options.mutable_language()->EnableLanguageFeature(FEATURE_PIPES);
  analyzer_options.mutable_language()->EnableLanguageFeature(
      FEATURE_STRING_LITERAL_TABLE_REFERENCES);
  analyzer_options.mutable_language()->EnableLanguageFeature(
      FEATURE_FOR_SYSTEM_TIME_AS_OF);
  return analyzer_options;
}

TEST(TableNameResolver, ExtractStringLiteralTableNamesFromStatement) {
  TableNamesSet table_names;
  StringLiteralTableNamesSet string_literal_table_names = {"stale.csv"};
  GOOGLESQL_ASSERT_OK(ExtractTableNamesFromStatement(
      "SELECT * FROM 'a.csv' AS a, a.arr, T JOIN 'b.csv' USING (k), 'a.csv'",
      StringLiteralTableReferencesOptions(), &table_names,
      /*tvf_names=*/nullptr, &string_literal_table_names));
  // `a.arr` is a correlated reference through the literal's alias.
  EXPECT_THAT(table_names, UnorderedElementsAre(ElementsAre("T")));
  // The output is cleared first, and has no duplicates.
  EXPECT_THAT(string_literal_table_names,
              UnorderedElementsAre("a.csv", "b.csv"));
}

TEST(TableNameResolver, ExtractStringLiteralTableNamesFromScript) {
  TableNamesSet table_names;
  StringLiteralTableNamesSet string_literal_table_names = {"stale.csv"};
  std::string sql = R"sql(
      DECLARE x INT64 DEFAULT (SELECT COUNT(*) FROM 'logs/*.csv');
      SELECT MAX(k) FROM 'data.csv' AS d, d.arr;
      FROM T |> JOIN 'Data.csv' USING (k);
      TABLE 'table.csv';
      SELECT * FROM tvf(TABLE 'tvf_arg.csv');
  )sql";

  GOOGLESQL_ASSERT_OK(ExtractTableNamesFromScript(
      sql, StringLiteralTableReferencesOptions(), &table_names,
      /*tvf_names=*/nullptr, &string_literal_table_names));
  EXPECT_THAT(table_names, UnorderedElementsAre(ElementsAre("T")));
  // Literals are compared exactly, including case.
  EXPECT_THAT(string_literal_table_names,
              UnorderedElementsAre("logs/*.csv", "data.csv", "Data.csv",
                                   "table.csv", "tvf_arg.csv"));

  std::unique_ptr<ParserOutput> parser_output;
  GOOGLESQL_ASSERT_OK(ParseScript(
      sql, ParserOptions(StringLiteralTableReferencesOptions().language()),
      {.mode = ERROR_MESSAGE_MULTI_LINE_WITH_CARET,
       .attach_error_location_payload = false,
       .stability = GetDefaultErrorMessageStability()},
      &parser_output));
  StringLiteralTableNamesSet from_ast_script;
  GOOGLESQL_ASSERT_OK(ExtractTableNamesFromASTScript(
      *parser_output->script(), StringLiteralTableReferencesOptions(), sql,
      &table_names, /*tvf_names=*/nullptr, &from_ast_script));
  EXPECT_THAT(from_ast_script, ContainerEq(string_literal_table_names));
}

TEST(TableNameResolver, ExtractStringLiteralTableNamesFromNextStatement) {
  std::string sql =
      "SELECT * FROM 'a.csv'; SELECT * FROM T, 'b.csv'; TABLE 'c.csv'";
  ParseResumeLocation parse_location = ParseResumeLocation::FromStringView(sql);
  std::vector<StringLiteralTableNamesSet> actual;
  bool at_end_of_input = false;
  while (!at_end_of_input) {
    TableNamesSet table_names;
    StringLiteralTableNamesSet string_literal_table_names;
    GOOGLESQL_ASSERT_OK(ExtractTableNamesFromNextStatement(
        &parse_location, StringLiteralTableReferencesOptions(), &table_names,
        &at_end_of_input, /*tvf_names=*/nullptr, &string_literal_table_names));
    actual.push_back(string_literal_table_names);
  }
  EXPECT_THAT(actual, ElementsAre(UnorderedElementsAre("a.csv"),
                                  UnorderedElementsAre("b.csv"),
                                  UnorderedElementsAre("c.csv")));
}

TEST(TableNameResolver, ExtractStringLiteralTableNamesWithoutAlias) {
  // A literal with no implicit alias defines no range variable, so a later
  // multi-part path is a table name.
  TableNamesSet table_names;
  StringLiteralTableNamesSet string_literal_table_names;
  GOOGLESQL_ASSERT_OK(ExtractTableNamesFromStatement(
      "SELECT * FROM 'sales.csv,returns.csv', sales.arr",
      StringLiteralTableReferencesOptions(), &table_names,
      /*tvf_names=*/nullptr, &string_literal_table_names));
  EXPECT_THAT(table_names, UnorderedElementsAre(ElementsAre("sales", "arr")));
  EXPECT_THAT(string_literal_table_names,
              UnorderedElementsAre("sales.csv,returns.csv"));
}

TEST(TableNameResolver, StringLiteralTablePostfixOperatorScope) {
  // Postfix operators on a literal see the enclosing scope plus the literal's
  // own alias, not earlier items in the same FROM clause. So `src.CatalogTable`
  // is a table name, while `u.arr` is a correlated reference.
  TableNamesSet table_names;
  StringLiteralTableNamesSet string_literal_table_names;
  GOOGLESQL_ASSERT_OK(ExtractTableNamesFromStatement(
      "SELECT * FROM T AS src, 'users.csv' AS u "
      "PIVOT(COUNTIF(user_id IN (SELECT Key FROM src.CatalogTable, u.arr)) "
      "FOR name IN ('a'))",
      StringLiteralTableReferencesOptions(), &table_names,
      /*tvf_names=*/nullptr, &string_literal_table_names));
  EXPECT_THAT(table_names,
              UnorderedElementsAre(ElementsAre("T"),
                                   ElementsAre("src", "CatalogTable")));
  EXPECT_THAT(string_literal_table_names, UnorderedElementsAre("users.csv"));
}

TEST(TableNameResolver, ExtractTableNamesFromForSystemTimeSubquery) {
  // Tables and literals in a FOR SYSTEM_TIME AS OF subquery are extracted.
  TableNamesSet table_names;
  StringLiteralTableNamesSet string_literal_table_names;
  GOOGLESQL_ASSERT_OK(ExtractTableNamesFromStatement(
      "SELECT * FROM T FOR SYSTEM_TIME AS OF "
      "(SELECT MAX(ts) FROM 'ts.csv' AS u, u.arr, U)",
      StringLiteralTableReferencesOptions(), &table_names,
      /*tvf_names=*/nullptr, &string_literal_table_names));
  EXPECT_THAT(table_names,
              UnorderedElementsAre(ElementsAre("T"), ElementsAre("U")));
  EXPECT_THAT(string_literal_table_names, UnorderedElementsAre("ts.csv"));

  GOOGLESQL_ASSERT_OK(ExtractTableNamesFromStatement(
      "SELECT * FROM 'a.csv' AS a FOR SYSTEM_TIME AS OF "
      "(SELECT MAX(ts) FROM a.arr)",
      StringLiteralTableReferencesOptions(), &table_names,
      /*tvf_names=*/nullptr, &string_literal_table_names));
  // The literal's alias isn't visible in the subquery.
  EXPECT_THAT(table_names, UnorderedElementsAre(ElementsAre("a", "arr")));
  EXPECT_THAT(string_literal_table_names, UnorderedElementsAre("a.csv"));
}

TEST(TableNameResolver, StringLiteralTableNamesNotRequested) {
  // A caller that doesn't take the STRING literal output gets an error rather
  // than table names that leave the literal's table out.
  TableNamesSet table_names;
  EXPECT_THAT(
      ExtractTableNamesFromStatement("SELECT * FROM T, 'a.csv'",
                                     StringLiteralTableReferencesOptions(),
                                     &table_names),
      StatusIs(absl::StatusCode::kInvalidArgument,
               HasSubstr("Extracting table names is not supported for string "
                         "literal table references")));
  EXPECT_THAT(
      ExtractTableNamesFromScript("SELECT * FROM 'a.csv'",
                                  StringLiteralTableReferencesOptions(),
                                  &table_names),
      StatusIs(absl::StatusCode::kInvalidArgument,
               HasSubstr("Extracting table names is not supported for string "
                         "literal table references")));

  // That includes TABLE clauses.
  for (const char* sql :
       {"TABLE 'a.csv'", "SELECT * FROM tvf(TABLE 'a.csv')"}) {
    EXPECT_THAT(
        ExtractTableNamesFromStatement(
            sql, StringLiteralTableReferencesOptions(), &table_names),
        StatusIs(absl::StatusCode::kInvalidArgument,
                 HasSubstr("Extracting table names is not supported for "
                           "string literal table references")))
        << sql;
    EXPECT_THAT(
        ExtractTableNamesFromScript(sql, StringLiteralTableReferencesOptions(),
                                    &table_names),
        StatusIs(absl::StatusCode::kInvalidArgument,
                 HasSubstr("Extracting table names is not supported for "
                           "string literal table references")))
        << sql;
  }

  // That includes a literal in a FOR SYSTEM_TIME AS OF subquery.
  EXPECT_THAT(
      ExtractTableNamesFromStatement(
          "SELECT * FROM T FOR SYSTEM_TIME AS OF "
          "(SELECT CURRENT_TIMESTAMP() FROM 'a.csv')",
          StringLiteralTableReferencesOptions(), &table_names),
      StatusIs(absl::StatusCode::kInvalidArgument,
               HasSubstr("Extracting table names is not supported for string "
                         "literal table references")));

  // And a literal in a subquery of a CLONE source's WHERE clause.
  AnalyzerOptions create_table_options = StringLiteralTableReferencesOptions();
  create_table_options.mutable_language()->AddSupportedStatementKind(
      RESOLVED_CREATE_TABLE_STMT);
  EXPECT_THAT(
      ExtractTableNamesFromStatement(
          "CREATE TABLE t CLONE T WHERE EXISTS(SELECT 1 FROM 'a.csv')",
          create_table_options, &table_names),
      StatusIs(absl::StatusCode::kInvalidArgument,
               HasSubstr("Extracting table names is not supported for string "
                         "literal table references")));

  // ExtractTableResolutionTime* has no STRING literal output, so it's an error.
  TableResolutionTimeInfoMap time_info_map;
  std::unique_ptr<ParserOutput> parser_output;
  for (const char* sql : {"SELECT * FROM 'a.csv'", "TABLE 'a.csv'",
                          "SELECT * FROM tvf(TABLE 'a.csv')"}) {
    EXPECT_THAT(
        ExtractTableResolutionTimeFromStatement(
            sql, StringLiteralTableReferencesOptions(),
            /*type_factory=*/nullptr, /*catalog=*/nullptr, &time_info_map,
            &parser_output),
        StatusIs(absl::StatusCode::kInvalidArgument,
                 HasSubstr("Extracting table names is not supported for "
                           "string literal table references")))
        << sql;
  }

  // Without the language feature, it's an error either way.
  EXPECT_THAT(ExtractTableNamesFromStatement("SELECT * FROM 'a.csv'",
                                             AnalyzerOptions(), &table_names),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("String literal table references are not "
                                 "supported")));
  StringLiteralTableNamesSet string_literal_table_names;
  EXPECT_THAT(ExtractTableNamesFromStatement(
                  "SELECT * FROM 'a.csv'", AnalyzerOptions(), &table_names,
                  /*tvf_names=*/nullptr, &string_literal_table_names),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("String literal table references are not "
                                 "supported")));
}

}  // namespace
}  // namespace googlesql

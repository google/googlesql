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

#include "googlesql/resolved_ast/resolved_ast_helper.h"

#include <memory>
#include <utility>
#include <vector>

#include "googlesql/base/testing/status_matchers.h"
#include "googlesql/public/id_string.h"
#include "googlesql/public/type.h"
#include "googlesql/public/value.h"
#include "googlesql/resolved_ast/make_node_vector.h"
#include "googlesql/resolved_ast/resolved_ast.h"
#include "googlesql/resolved_ast/resolved_column.h"
#include "googlesql/testdata/test_schema.pb.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "absl/container/flat_hash_set.h"
#include "googlesql/base/status.h"

namespace googlesql {
namespace {

using ::testing::Property;
using ::testing::UnorderedElementsAre;

std::unique_ptr<const ResolvedLiteral> MakeInt32Literal(int value) {
  return MakeResolvedLiteral(Value::Int32(value));
}

TEST(ResolvedAstHelperTest, FindProjectExpr) {
  const ResolvedColumn col1(10, googlesql::IdString::MakeGlobal("T"),
                            googlesql::IdString::MakeGlobal("C"),
                            types::Int32Type());
  const ResolvedColumn col2(11, googlesql::IdString::MakeGlobal("T"),
                            googlesql::IdString::MakeGlobal("C2"),
                            types::Int32Type());
  const ResolvedColumn col3(12, googlesql::IdString::MakeGlobal("T"),
                            googlesql::IdString::MakeGlobal("C3"),
                            types::Int32Type());
  auto project = MakeResolvedProjectScan(
      {col1, col2} /* column_list */,
      MakeNodeVector(MakeResolvedComputedColumn(col1, MakeInt32Literal(5)),
                     MakeResolvedComputedColumn(col2, MakeInt32Literal(6))),
      MakeResolvedSingleRowScan());

  EXPECT_EQ(nullptr, FindProjectComputedColumn(project.get(), col3));
  EXPECT_EQ(nullptr, FindProjectExpr(project.get(), col3));

  EXPECT_EQ(project->expr_list(1),
            FindProjectComputedColumn(project.get(), col2));
  EXPECT_EQ(project->expr_list(1)->expr(),
            FindProjectExpr(project.get(), col2));
}

TEST(ResolvedAstHelperTest, CollectFreeColumnRefsLateralJoinScan) {
  const ResolvedColumn outer_col(1, IdString::MakeGlobal("T"),
                                 IdString::MakeGlobal("outer"),
                                 types::Int64Type());
  const ResolvedColumn left_col(2, IdString::MakeGlobal("T"),
                                IdString::MakeGlobal("left"),
                                types::Int64Type());
  const ResolvedColumn inner_col(3, IdString::MakeGlobal("T"),
                                 IdString::MakeGlobal("inner"),
                                 types::Int64Type());

  std::vector<std::unique_ptr<const ResolvedColumnRef>> params;
  params.push_back(MakeResolvedColumnRef(types::Int64Type(), outer_col,
                                         /*is_correlated=*/false));
  auto left_scan = MakeResolvedFilterScan(
      /*column_list=*/{}, MakeResolvedSingleRowScan(),
      MakeResolvedColumnRef(types::Int64Type(), left_col,
                            /*is_correlated=*/false));
  auto right_scan = MakeResolvedFilterScan(
      /*column_list=*/{}, MakeResolvedSingleRowScan(),
      MakeResolvedColumnRef(types::Int64Type(), inner_col,
                            /*is_correlated=*/true));
  auto join_scan = MakeResolvedJoinScan(
      /*column_list=*/{}, ResolvedJoinScan::INNER, std::move(left_scan),
      std::move(right_scan), /*join_expr=*/nullptr, /*has_using=*/false,
      /*is_lateral=*/true, std::move(params));

  GOOGLESQL_ASSERT_OK_AND_ASSIGN(absl::flat_hash_set<const ResolvedColumnRef*> refs,
                       CollectFreeColumnRefs(*join_scan));
  EXPECT_THAT(refs, UnorderedElementsAre(
                        Property(&ResolvedColumnRef::column, outer_col),
                        Property(&ResolvedColumnRef::column, left_col)));
}

TEST(ResolvedAstHelperTest, CollectFreeColumnRefsGraphCallScan) {
  const ResolvedColumn outer_col(1, IdString::MakeGlobal("T"),
                                 IdString::MakeGlobal("outer"),
                                 types::Int64Type());
  const ResolvedColumn input_col(2, IdString::MakeGlobal("T"),
                                 IdString::MakeGlobal("input"),
                                 types::Int64Type());
  const ResolvedColumn inner_col(3, IdString::MakeGlobal("T"),
                                 IdString::MakeGlobal("inner"),
                                 types::Int64Type());

  std::vector<std::unique_ptr<const ResolvedColumnRef>> params;
  params.push_back(MakeResolvedColumnRef(types::Int64Type(), outer_col,
                                         /*is_correlated=*/false));
  auto input_scan = MakeResolvedFilterScan(
      /*column_list=*/{}, MakeResolvedSingleRowScan(),
      MakeResolvedColumnRef(types::Int64Type(), input_col,
                            /*is_correlated=*/false));
  auto subquery = MakeResolvedFilterScan(
      /*column_list=*/{}, MakeResolvedSingleRowScan(),
      MakeResolvedColumnRef(types::Int64Type(), inner_col,
                            /*is_correlated=*/true));
  auto graph_call_scan = MakeResolvedGraphCallScan(
      /*column_list=*/{}, /*optional=*/false, std::move(subquery),
      std::move(input_scan), std::move(params));

  GOOGLESQL_ASSERT_OK_AND_ASSIGN(absl::flat_hash_set<const ResolvedColumnRef*> refs,
                       CollectFreeColumnRefs(*graph_call_scan));
  EXPECT_THAT(refs, UnorderedElementsAre(
                        Property(&ResolvedColumnRef::column, outer_col),
                        Property(&ResolvedColumnRef::column, input_col)));
}

}  // namespace
}  // namespace googlesql

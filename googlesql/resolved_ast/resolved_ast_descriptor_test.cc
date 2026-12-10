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

#include "googlesql/resolved_ast/resolved_ast_descriptor.h"

#include <cstddef>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include "googlesql/base/testing/status_matchers.h"
#include "googlesql/public/id_string.h"
#include "googlesql/public/types/type_factory.h"
#include "googlesql/public/value.h"
#include "googlesql/resolved_ast/resolved_ast.h"
#include "googlesql/resolved_ast/resolved_ast_builder.h"
#include "googlesql/resolved_ast/resolved_column.h"
#include "googlesql/resolved_ast/resolved_node.h"
#include "googlesql/resolved_ast/resolved_node_kind.pb.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "absl/container/flat_hash_set.h"
#include "absl/status/status.h"

namespace googlesql {
namespace {

using ::testing::AllOf;
using ::testing::Contains;
using ::testing::ElementsAre;
using ::testing::ElementsAreArray;
using ::testing::Field;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::IsNull;
using ::testing::Not;
using ::testing::NotNull;
using ::testing::UnorderedElementsAre;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;

// Iterates `all_fields` on `node`'s descriptor, returning all visited child
// nodes while checking `GetChildNode`/`GetChildNodes` consistency, error
// handling (kind mismatches, null node, mismatched `wrong_node`), and that no
// fields are marked accessed.
std::vector<const ResolvedNode*> CollectChildrenAndCheckErrors(
    const ResolvedNode& node, const ResolvedNode& wrong_node) {
  const ResolvedNodeDescriptor* desc =
      GetResolvedNodeDescriptor(node.node_kind());
  EXPECT_THAT(desc, NotNull());
  if (desc == nullptr) return {};

  auto noop_fn = [](const ResolvedNode*) { return absl::OkStatus(); };
  std::vector<const ResolvedNode*> all_children;
  for (const ResolvedFieldDescriptor* field : desc->all_fields) {
    SCOPED_TRACE(field->name);
    std::vector<const ResolvedNode*> field_children;
    GOOGLESQL_EXPECT_OK(field->for_each_child_node(&node, [&](const ResolvedNode* child) {
      field_children.push_back(child);
      return absl::OkStatus();
    }));
    all_children.insert(all_children.end(), field_children.begin(),
                        field_children.end());

    EXPECT_THAT(field->for_each_child_node(nullptr, noop_fn),
                StatusIs(absl::StatusCode::kInternal));
    if (field->is_node_type && !field->is_vector) {
      const ResolvedNode* expected =
          field_children.empty() ? nullptr : field_children.front();
      EXPECT_LE(field_children.size(), 1);
      EXPECT_THAT(field->GetChildNode(&node), IsOkAndHolds(expected));
      EXPECT_THAT(field->GetChildNodes(&node),
                  StatusIs(absl::StatusCode::kInternal,
                           HasSubstr("not a vector node field")));
      EXPECT_THAT(
          field->GetChildNode(&wrong_node),
          StatusIs(absl::StatusCode::kInternal, HasSubstr("Expected ")));
      EXPECT_THAT(field->GetChildNode(nullptr),
                  StatusIs(absl::StatusCode::kInternal));
      EXPECT_THAT(
          field->for_each_child_node(&wrong_node, noop_fn),
          StatusIs(absl::StatusCode::kInternal, HasSubstr("Expected ")));
    } else if (field->is_node_type && field->is_vector) {
      EXPECT_THAT(field->GetChildNodes(&node),
                  IsOkAndHolds(ElementsAreArray(field_children)));
      EXPECT_THAT(field->GetChildNode(&node),
                  StatusIs(absl::StatusCode::kInternal,
                           HasSubstr("not a singular node field")));
      EXPECT_THAT(
          field->GetChildNodes(&wrong_node),
          StatusIs(absl::StatusCode::kInternal, HasSubstr("Expected ")));
      EXPECT_THAT(field->GetChildNodes(nullptr),
                  StatusIs(absl::StatusCode::kInternal));
      EXPECT_THAT(
          field->for_each_child_node(&wrong_node, noop_fn),
          StatusIs(absl::StatusCode::kInternal, HasSubstr("Expected ")));
    } else {
      EXPECT_THAT(field_children, IsEmpty());
      EXPECT_THAT(field->GetChildNode(&node),
                  StatusIs(absl::StatusCode::kInternal));
      EXPECT_THAT(field->GetChildNodes(&node),
                  StatusIs(absl::StatusCode::kInternal));
    }
  }
  GOOGLESQL_EXPECT_OK(node.CheckNoFieldsAccessed());
  return all_children;
}

TEST(ResolvedAstDescriptorTest, ConcreteAndAbstractHierarchy) {
  const ResolvedNodeDescriptor* root_desc =
      GetResolvedNodeDescriptor<ResolvedNode>();
  ASSERT_THAT(root_desc, NotNull());
  EXPECT_TRUE(root_desc->is_abstract());
  EXPECT_EQ(root_desc->kind, std::nullopt);
  EXPECT_EQ(root_desc->name, "ResolvedNode");
  EXPECT_THAT(root_desc->parent, IsNull());
  EXPECT_THAT(root_desc->own_fields, IsEmpty());

  const ResolvedNodeDescriptor* scan_desc =
      GetResolvedNodeDescriptor<ResolvedScan>();
  ASSERT_THAT(scan_desc, NotNull());
  EXPECT_TRUE(scan_desc->is_abstract());
  EXPECT_EQ(scan_desc->kind, std::nullopt);
  EXPECT_EQ(scan_desc->name, "ResolvedScan");
  EXPECT_EQ(scan_desc->parent, root_desc);
  EXPECT_THAT(root_desc->subclasses, Contains(scan_desc));

  const ResolvedNodeDescriptor* filter_desc =
      GetResolvedNodeDescriptor(RESOLVED_FILTER_SCAN);
  ASSERT_THAT(filter_desc, NotNull());
  EXPECT_EQ(filter_desc, GetResolvedNodeDescriptor<ResolvedFilterScan>());
  EXPECT_FALSE(filter_desc->is_abstract());
  EXPECT_EQ(filter_desc->kind, RESOLVED_FILTER_SCAN);
  EXPECT_EQ(filter_desc->name, "ResolvedFilterScan");
  EXPECT_EQ(filter_desc->parent, scan_desc);
  EXPECT_THAT(scan_desc->subclasses, Contains(filter_desc));
  EXPECT_THAT(filter_desc->subclasses, IsEmpty());

  // Check concrete own_fields metadata directly (no name lookup helper).
  EXPECT_THAT(
      filter_desc->own_fields,
      ElementsAre(
          AllOf(Field(&ResolvedFieldDescriptor::name, "input_scan"),
                Field(&ResolvedFieldDescriptor::defining_node, filter_desc),
                Field(&ResolvedFieldDescriptor::tag_id, 2),
                Field(&ResolvedFieldDescriptor::is_vector, false),
                Field(&ResolvedFieldDescriptor::is_node_type, true),
                Field(&ResolvedFieldDescriptor::ignorability,
                      FieldIgnorability::kNotIgnorable)),
          AllOf(Field(&ResolvedFieldDescriptor::name, "filter_expr"),
                Field(&ResolvedFieldDescriptor::defining_node, filter_desc),
                Field(&ResolvedFieldDescriptor::tag_id, 3),
                Field(&ResolvedFieldDescriptor::is_vector, false),
                Field(&ResolvedFieldDescriptor::is_node_type, true),
                Field(&ResolvedFieldDescriptor::ignorability,
                      FieldIgnorability::kNotIgnorable))));

  EXPECT_THAT(
      GetResolvedNodeDescriptor(__ResolvedNodeKind__switch_must_have_default__),
      IsNull());

  auto all_descs = GetAllResolvedNodeDescriptors();
  EXPECT_THAT(all_descs, Contains(root_desc));
  EXPECT_THAT(all_descs, Contains(scan_desc));
  EXPECT_THAT(all_descs, Contains(filter_desc));
}

TEST(ResolvedAstDescriptorTest, InvariantsHoldForEveryClass) {
  const ResolvedNodeDescriptor* root_desc =
      GetResolvedNodeDescriptor<ResolvedNode>();
  ASSERT_THAT(root_desc, NotNull());
  auto all_descs = GetAllResolvedNodeDescriptors();
  ASSERT_THAT(all_descs, Not(IsEmpty()));
  EXPECT_EQ(all_descs.front(), root_desc);

  absl::flat_hash_set<const ResolvedNodeDescriptor*> seen;
  absl::flat_hash_set<FieldIgnorability> seen_ignorabilities;
  for (const ResolvedNodeDescriptor* d : all_descs) {
    SCOPED_TRACE(d->name);
    EXPECT_EQ(d->parent == nullptr, d == root_desc);
    if (d->kind.has_value()) EXPECT_EQ(GetResolvedNodeDescriptor(*d->kind), d);
    if (d->parent != nullptr) {
      EXPECT_TRUE(seen.contains(d->parent));
      EXPECT_THAT(d->parent->subclasses, Contains(d));
    }
    EXPECT_TRUE(seen.insert(d).second);
    for (const auto* sub : d->subclasses) EXPECT_EQ(sub->parent, d);
    const size_t n = d->parent ? d->parent->all_fields.size() : 0;
    ASSERT_EQ(d->all_fields.size(), n + d->own_fields.size());
    for (size_t i = 0; i < n; ++i) {
      EXPECT_EQ(d->all_fields[i], d->parent->all_fields[i]);
    }
    absl::flat_hash_set<int> tag_ids;
    for (size_t i = 0; i < d->own_fields.size(); ++i) {
      EXPECT_EQ(d->all_fields[n + i], &d->own_fields[i]);
      EXPECT_EQ(d->own_fields[i].defining_node, d);
      EXPECT_TRUE(tag_ids.insert(d->own_fields[i].tag_id).second);
      seen_ignorabilities.insert(d->own_fields[i].ignorability);
    }
  }
  EXPECT_THAT(seen_ignorabilities,
              UnorderedElementsAre(FieldIgnorability::kIgnorable,
                                   FieldIgnorability::kNotIgnorable,
                                   FieldIgnorability::kIgnorableDefault));
}

TEST(ResolvedAstDescriptorTest, ChildNodeTraversalAndErrorHandling) {
  auto wrong_node = MakeResolvedLiteral(types::Int64Type(), Value::Int64(1));

  // ProjectScan: non-empty node vector (`expr_list`), empty inherited node
  // vector (`hint_list`), singular node (`input_scan`), and non-node fields.
  IdStringPool pool;
  ResolvedColumn col1(1, pool.Make("t"), pool.Make("c1"), types::Int64Type());
  ResolvedColumn col2(2, pool.Make("t"), pool.Make("c2"), types::Int64Type());
  auto cc1 = MakeResolvedComputedColumn(
      col1, MakeResolvedLiteral(types::Int64Type(), Value::Int64(1)));
  auto cc2 = MakeResolvedComputedColumn(
      col2, MakeResolvedLiteral(types::Int64Type(), Value::Int64(2)));
  auto project_input = MakeResolvedSingleRowScan();
  const ResolvedNode* cc1_ptr = cc1.get();
  const ResolvedNode* cc2_ptr = cc2.get();
  const ResolvedNode* project_input_ptr = project_input.get();

  std::vector<std::unique_ptr<const ResolvedComputedColumn>> expr_list;
  expr_list.push_back(std::move(cc1));
  expr_list.push_back(std::move(cc2));
  auto project_scan = MakeResolvedProjectScan(
      /*column_list=*/{col1, col2}, std::move(expr_list),
      std::move(project_input));
  EXPECT_THAT(CollectChildrenAndCheckErrors(*project_scan, *wrong_node),
              ElementsAre(cc1_ptr, cc2_ptr, project_input_ptr));

  // Short-circuits immediately when callback returns an error.
  const ResolvedNodeDescriptor* project_desc =
      GetResolvedNodeDescriptor<ResolvedProjectScan>();
  std::vector<const ResolvedNode*> visited_before_error;
  absl::Status callback_status;
  for (const ResolvedFieldDescriptor* field : project_desc->all_fields) {
    callback_status = field->for_each_child_node(
        project_scan.get(), [&](const ResolvedNode* child) -> absl::Status {
          visited_before_error.push_back(child);
          return absl::InvalidArgumentError("stop early");
        });
    if (!callback_status.ok()) break;
  }
  EXPECT_THAT(callback_status, StatusIs(absl::StatusCode::kInvalidArgument,
                                        HasSubstr("stop early")));
  EXPECT_THAT(visited_before_error, ElementsAre(cc1_ptr));
  GOOGLESQL_EXPECT_OK(project_scan->CheckNoFieldsAccessed());

  // Null element inside a node vector fails via GOOGLESQL_RET_CHECK.
  std::vector<std::unique_ptr<const ResolvedComputedColumn>> list_with_null;
  list_with_null.push_back(nullptr);
  auto project_with_null = MakeResolvedProjectScan(
      /*column_list=*/{}, std::move(list_with_null),
      MakeResolvedSingleRowScan());
  absl::Status null_elem_status;
  for (const ResolvedFieldDescriptor* field : project_desc->all_fields) {
    null_elem_status = field->for_each_child_node(
        project_with_null.get(),
        [](const ResolvedNode*) { return absl::OkStatus(); });
    if (!null_elem_status.ok()) break;
  }
  EXPECT_THAT(null_elem_status, StatusIs(absl::StatusCode::kInternal));

  // LimitOffsetScan: set (`input_scan`, `limit`) and unset (`offset`) singular
  // node fields.
  auto limit_input = MakeResolvedSingleRowScan();
  auto limit_expr = MakeResolvedLiteral(types::Int64Type(), Value::Int64(5));
  const ResolvedNode* limit_input_ptr = limit_input.get();
  const ResolvedNode* limit_ptr = limit_expr.get();
  auto limit_scan = MakeResolvedLimitOffsetScan(
      /*column_list=*/{}, std::move(limit_input), std::move(limit_expr),
      /*offset=*/nullptr);
  EXPECT_THAT(CollectChildrenAndCheckErrors(*limit_scan, *wrong_node),
              ElementsAre(limit_input_ptr, limit_ptr));

  // AggregateScan: non-ignorable singular (`input_scan`) and vector
  // (`group_by_list`) fields inherited from abstract
  // `ResolvedAggregateScanBase`.
  auto agg_input = MakeResolvedSingleRowScan();
  auto group_by = MakeResolvedComputedColumn(
      col1, MakeResolvedLiteral(types::Int64Type(), Value::Int64(1)));
  const ResolvedNode* agg_input_ptr = agg_input.get();
  const ResolvedNode* group_by_ptr = group_by.get();
  std::vector<std::unique_ptr<const ResolvedComputedColumn>> group_by_list;
  group_by_list.push_back(std::move(group_by));
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(auto agg_scan,
                       ResolvedAggregateScanBuilder()
                           .set_input_scan(std::move(agg_input))
                           .set_group_by_list(std::move(group_by_list))
                           .Build());
  EXPECT_THAT(CollectChildrenAndCheckErrors(*agg_scan, *wrong_node),
              ElementsAre(agg_input_ptr, group_by_ptr));
}

}  // namespace
}  // namespace googlesql

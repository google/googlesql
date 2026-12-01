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

#include "googlesql/analyzer/graph_cross_entity_context.h"

#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "googlesql/base/testing/status_matchers.h"  
#include "googlesql/public/catalog.h"
#include "googlesql/public/property_graph.h"
#include "googlesql/public/types/annotation.h"
#include "googlesql/public/types/row_type.h"
#include "googlesql/public/types/struct_type.h"
#include "googlesql/public/types/type.h"
#include "googlesql/public/types/type_factory.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "absl/strings/string_view.h"

namespace googlesql {
namespace {

using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::IsNull;
using ::testing::NotNull;
using ::testing::SizeIs;
using ::absl_testing::StatusIs;

using Endpoint = CrossEntityEdgeTableInfo::Endpoint;
using Outcome = CrossEntityContext::PathResolution::Outcome;
using PathResolution = CrossEntityContext::PathResolution;
using Property = CrossEntityElementTableInfo::Property;

// A property that cross-entity references can end at: a scalar property whose
// definition only references its own element table.
Property ScalarProperty(std::string name, const Type* type) {
  return {.name = std::move(name), .type = AnnotatedType(type)};
}

// A property whose type is not known when the context is built, e.g. a
// measure or a property with a cross-entity reference, which are resolved
// later. It has no column, so cross-entity references cannot end at it yet.
Property NonScalar(std::string name) { return {.name = std::move(name)}; }

CrossEntityElementTableInfo Node(std::string alias,
                                 std::vector<std::string> key_columns,
                                 std::vector<Property> properties) {
  return {.alias = std::move(alias),
          .key_columns = std::move(key_columns),
          .properties = std::move(properties)};
}

CrossEntityEdgeTableInfo Edge(std::string alias,
                              std::vector<std::string> key_columns,
                              Endpoint source, Endpoint destination,
                              std::vector<Property> properties) {
  return {.element_table = {.alias = std::move(alias),
                            .key_columns = std::move(key_columns),
                            .properties = std::move(properties)},
          .source = std::move(source),
          .destination = std::move(destination)};
}

std::vector<std::string> ColumnNames(const Table& table) {
  std::vector<std::string> names;
  for (int i = 0; i < table.NumColumns(); ++i) {
    names.push_back(table.GetColumn(i)->Name());
  }
  return names;
}

std::vector<std::string> ColumnFullNames(
    const std::vector<const Column*>& columns) {
  std::vector<std::string> names;
  for (const Column* column : columns) {
    names.push_back(column->FullName());
  }
  return names;
}

// Resolves the dot-separated `path` from the host element table `host`.
PathResolution ResolveDottedPath(const CrossEntityContext& context,
                                 absl::string_view host,
                                 absl::string_view path) {
  const std::vector<std::string> names = absl::StrSplit(path, '.');
  absl::StatusOr<PathResolution> resolution = context.ResolvePath(host, names);
  GOOGLESQL_EXPECT_OK(resolution.status());
  return resolution.ok() ? *std::move(resolution) : PathResolution();
}

// Describes what the name `to` means on the element table `from`:
//   "navigable": a neighbor that `from` has a navigation column to.
//   "fan-out" or "ambiguous": a neighbor that `from` cannot navigate to.
//   "not a neighbor": an element table that is not a neighbor of `from`.
//   "local": a property of `from`, which hides any neighbor with that name, or
//       a name that is not an element table at all.
std::string Hop(const CrossEntityContext& context, absl::string_view from,
                absl::string_view to) {
  const PathResolution resolution = ResolveDottedPath(context, from, to);
  switch (resolution.outcome) {
    case Outcome::kEndsAtElementTable:
      return "navigable";
    case Outcome::kFanOut:
      return "fan-out";
    case Outcome::kAmbiguousSelfLoop:
      return "ambiguous";
    case Outcome::kNotNeighbor:
      return "not a neighbor";
    case Outcome::kNotCrossEntity:
      return "local";
    default:
      return absl::StrCat("outcome ", static_cast<int>(resolution.outcome));
  }
}

// Returns the column names of the synthetic table of `neighbor`, reached
// through the ROW type of the navigation column from `from`.
std::vector<std::string> NeighborColumnNames(const CrossEntityContext& context,
                                             absl::string_view from,
                                             absl::string_view neighbor) {
  const PathResolution resolution = ResolveDottedPath(context, from, neighbor);
  if (resolution.outcome != Outcome::kEndsAtElementTable ||
      resolution.navigation_columns.size() != 1) {
    ADD_FAILURE() << from << " cannot navigate to " << neighbor;
    return {};
  }
  return ColumnNames(
      *resolution.navigation_columns[0]->GetType()->AsRowType()->table());
}

// A simplified version of the commerce graph from the proposal:
//
//   NODE TABLES (
//     Orders KEY (order_id)
//       PROPERTIES (order_id, quantity, items_total, total_quantity),
//     Products KEY (product_id) PROPERTIES (product_id, list_price),
//     DeliveryTrucks KEY (truck_id) PROPERTIES (truck_id, freight_cost)
//   )
//   EDGE TABLES (
//     ProductOrder KEY (order_id)
//       SOURCE KEY (order_id) REFERENCES Orders (order_id)
//       DESTINATION KEY (product_id) REFERENCES Products (product_id)
//       PROPERTIES (order_id, product_id),
//     OrdersInTruck KEY (order_id)
//       SOURCE KEY (order_id) REFERENCES Orders
//       DESTINATION KEY (truck_id) REFERENCES DeliveryTrucks (truck_id)
//       PROPERTIES (order_id, truck_id)
//   )
//
// Each order has one product and one truck, while products and trucks have
// many orders. On Orders, `items_total` has a cross-entity reference and
// `total_quantity` is a measure. Both are resolved after the context is built,
// so neither has a type.
class CrossEntityContextTest : public ::testing::Test {
 protected:
  void SetUp() override {
    const Type* int64_type = types::Int64Type();
    const Type* double_type = types::DoubleType();
    GOOGLESQL_ASSERT_OK_AND_ASSIGN(
        context_,
        CrossEntityContext::Create(
            {Node("Orders", {"order_id"},
                  {ScalarProperty("order_id", int64_type),
                   ScalarProperty("quantity", int64_type),
                   NonScalar("items_total"), NonScalar("total_quantity")}),
             Node("Products", {"product_id"},
                  {ScalarProperty("product_id", int64_type),
                   ScalarProperty("list_price", double_type)}),
             Node("DeliveryTrucks", {"truck_id"},
                  {ScalarProperty("truck_id", int64_type),
                   ScalarProperty("freight_cost", double_type)})},
            {Edge("ProductOrder", {"order_id"},
                  {.node_alias = "Orders",
                   .edge_columns = {"order_id"},
                   .node_columns = {"order_id"}},
                  {.node_alias = "Products",
                   .edge_columns = {"product_id"},
                   .node_columns = {"product_id"}},
                  {ScalarProperty("order_id", int64_type),
                   ScalarProperty("product_id", int64_type)}),
             Edge("OrdersInTruck", {"order_id"},
                  {.node_alias = "Orders", .edge_columns = {"order_id"}},
                  {.node_alias = "DeliveryTrucks",
                   .edge_columns = {"truck_id"},
                   .node_columns = {"truck_id"}},
                  {ScalarProperty("order_id", int64_type),
                   ScalarProperty("truck_id", int64_type)})}));
  }

  PathResolution Resolve(absl::string_view host, absl::string_view path) {
    return ResolveDottedPath(*context_, host, path);
  }

  std::unique_ptr<CrossEntityContext> context_;
};

TEST_F(CrossEntityContextTest, NavigationColumnsHaveRowTypesOfNeighbors) {
  // Host aliases are matched case-insensitively.
  const PathResolution resolution = Resolve("orders", "ProductOrder");
  ASSERT_EQ(resolution.outcome, Outcome::kEndsAtElementTable);
  EXPECT_EQ(resolution.element_table_alias, "Orders");
  EXPECT_EQ(resolution.element_table_kind, GraphElementTable::Kind::kNode);
  ASSERT_THAT(resolution.navigation_columns, SizeIs(1));
  // The column belongs to the synthetic table of Orders, and its ROW type
  // points at the synthetic table of ProductOrder. Both tables are named after
  // the aliases.
  const Column* column = resolution.navigation_columns[0];
  EXPECT_EQ(column->FullName(), "Orders.ProductOrder");
  EXPECT_FALSE(column->IsWritableColumn());
  ASSERT_TRUE(column->GetType()->IsRow());
  EXPECT_EQ(column->GetType()->DebugString(), "ROW<ProductOrder>");
  EXPECT_EQ(column->GetType()->AsRowType()->table()->Name(), "ProductOrder");
}

TEST_F(CrossEntityContextTest, ResolvePathMatchesEveryNameCaseInsensitively) {
  const PathResolution resolution =
      Resolve("ORDERS", "productorder.PRODUCTS.List_Price");
  EXPECT_EQ(resolution.outcome, Outcome::kOk);
  EXPECT_EQ(resolution.name_index, 2);
  // The resolution reports the declared spellings.
  EXPECT_EQ(resolution.element_table_alias, "Products");
  EXPECT_THAT(ColumnFullNames(resolution.navigation_columns),
              ElementsAre("Orders.ProductOrder", "ProductOrder.Products"));
  ASSERT_THAT(resolution.property_column, NotNull());
  EXPECT_EQ(resolution.property_column->FullName(), "Products.list_price");
}

TEST_F(CrossEntityContextTest,
       SyntheticTablesHavePropertyAndNavigationColumns) {
  // Each synthetic table is reached through the ROW type of a navigation
  // column to it. Property columns come first, in declaration order, then the
  // navigation columns, in edge table order. Base table columns are never
  // included, and neither are properties without a type (`items_total`,
  // `total_quantity`).
  EXPECT_THAT(
      NeighborColumnNames(*context_, "ProductOrder", "Orders"),
      ElementsAre("order_id", "quantity", "ProductOrder", "OrdersInTruck"));
  EXPECT_THAT(NeighborColumnNames(*context_, "Orders", "ProductOrder"),
              ElementsAre("order_id", "product_id", "Orders", "Products"));
  // The omitted REFERENCES column list of OrdersInTruck's source defaults to
  // the key of Orders, so OrdersInTruck can navigate to Orders.
  EXPECT_THAT(NeighborColumnNames(*context_, "Orders", "OrdersInTruck"),
              ElementsAre("order_id", "truck_id", "Orders", "DeliveryTrucks"));
  // Products and trucks have many orders, so they cannot navigate to the edge
  // tables.
  EXPECT_THAT(NeighborColumnNames(*context_, "ProductOrder", "Products"),
              ElementsAre("product_id", "list_price"));
  EXPECT_THAT(NeighborColumnNames(*context_, "OrdersInTruck", "DeliveryTrucks"),
              ElementsAre("truck_id", "freight_cost"));
}

TEST_F(CrossEntityContextTest, RowTypesChainToTheProperty) {
  // Each navigation column's ROW type points at the table that has the next
  // column, which is how ROW field accesses look the columns up.
  const PathResolution resolution =
      Resolve("Orders", "ProductOrder.Products.list_price");
  ASSERT_EQ(resolution.outcome, Outcome::kOk);
  ASSERT_THAT(resolution.navigation_columns, SizeIs(2));
  const Table* product_order =
      resolution.navigation_columns[0]->GetType()->AsRowType()->table();
  EXPECT_EQ(product_order->FindColumnByName("Products"),
            resolution.navigation_columns[1]);
  const Table* products =
      resolution.navigation_columns[1]->GetType()->AsRowType()->table();
  EXPECT_EQ(products->FindColumnByName("list_price"),
            resolution.property_column);
}

TEST_F(CrossEntityContextTest, ResolvePathToPropertyOfConnectedNode) {
  const PathResolution resolution =
      Resolve("Orders", "ProductOrder.Products.list_price");
  EXPECT_EQ(resolution.outcome, Outcome::kOk);
  EXPECT_EQ(resolution.name_index, 2);
  EXPECT_EQ(resolution.element_table_alias, "Products");
  EXPECT_EQ(resolution.element_table_kind, GraphElementTable::Kind::kNode);
  EXPECT_THAT(ColumnFullNames(resolution.navigation_columns),
              ElementsAre("Orders.ProductOrder", "ProductOrder.Products"));
  ASSERT_THAT(resolution.property_column, NotNull());
  EXPECT_EQ(resolution.property_column->FullName(), "Products.list_price");
  EXPECT_TRUE(resolution.property_column->GetType()->IsDouble());
  EXPECT_FALSE(resolution.property_column->IsWritableColumn());
}

TEST_F(CrossEntityContextTest, ResolvePathToPropertyOfEdge) {
  const PathResolution resolution = Resolve("Orders", "OrdersInTruck.truck_id");
  EXPECT_EQ(resolution.outcome, Outcome::kOk);
  EXPECT_EQ(resolution.name_index, 1);
  EXPECT_EQ(resolution.element_table_alias, "OrdersInTruck");
  EXPECT_EQ(resolution.element_table_kind, GraphElementTable::Kind::kEdge);
  EXPECT_THAT(ColumnFullNames(resolution.navigation_columns),
              ElementsAre("Orders.OrdersInTruck"));
}

TEST_F(CrossEntityContextTest, ResolvePathFromEdgeHost) {
  const PathResolution resolution =
      Resolve("OrdersInTruck", "DeliveryTrucks.freight_cost");
  EXPECT_EQ(resolution.outcome, Outcome::kOk);
  EXPECT_EQ(resolution.name_index, 1);
  EXPECT_THAT(ColumnFullNames(resolution.navigation_columns),
              ElementsAre("OrdersInTruck.DeliveryTrucks"));
}

TEST_F(CrossEntityContextTest, ResolvePathOverManyHops) {
  // edge -> node -> edge -> node.
  const PathResolution resolution = Resolve(
      "ProductOrder", "Orders.OrdersInTruck.DeliveryTrucks.freight_cost");
  EXPECT_EQ(resolution.outcome, Outcome::kOk);
  EXPECT_EQ(resolution.name_index, 3);
  EXPECT_EQ(resolution.element_table_alias, "DeliveryTrucks");
  EXPECT_THAT(ColumnFullNames(resolution.navigation_columns),
              ElementsAre("ProductOrder.Orders", "Orders.OrdersInTruck",
                          "OrdersInTruck.DeliveryTrucks"));
}

TEST_F(CrossEntityContextTest, ResolvePathStopsAtProperty) {
  // Names after the property are fields of it, e.g. of a STRUCT.
  const PathResolution resolution =
      Resolve("Orders", "ProductOrder.Products.list_price.amount");
  EXPECT_EQ(resolution.outcome, Outcome::kOk);
  EXPECT_EQ(resolution.name_index, 2);
}

TEST_F(CrossEntityContextTest, ResolvePathNotCrossEntity) {
  // Not a neighbor or element table, e.g. a STRUCT column of the host.
  EXPECT_EQ(Resolve("Orders", "order_details.fast_delivery").outcome,
            Outcome::kNotCrossEntity);
  // The graph name cannot qualify a path.
  EXPECT_EQ(Resolve("Orders", "CommerceGraph.Products.list_price").outcome,
            Outcome::kNotCrossEntity);
  // A property of the host hides any neighbor with that name, so the path is
  // left to local resolution. (Scalar property definitions read the host's
  // columns, not its properties.)
  const PathResolution resolution = Resolve("Orders", "quantity");
  EXPECT_EQ(resolution.outcome, Outcome::kNotCrossEntity);
  EXPECT_EQ(resolution.name_index, 0);
  EXPECT_THAT(resolution.navigation_columns, IsEmpty());
}

TEST_F(CrossEntityContextTest, ResolvePathRejectsRevisits) {
  PathResolution resolution = Resolve("Orders", "Orders.quantity");
  EXPECT_EQ(resolution.outcome, Outcome::kRevisit);
  EXPECT_EQ(resolution.name_index, 0);

  resolution = Resolve("Orders", "ProductOrder.Orders.quantity");
  EXPECT_EQ(resolution.outcome, Outcome::kRevisit);
  EXPECT_EQ(resolution.name_index, 1);
  EXPECT_EQ(resolution.element_table_alias, "ProductOrder");

  // Going back to the host is a revisit even though the hop would also fan
  // out.
  resolution = Resolve("ProductOrder", "Products.ProductOrder.order_id");
  EXPECT_EQ(resolution.outcome, Outcome::kRevisit);
  EXPECT_EQ(resolution.name_index, 1);
  EXPECT_EQ(resolution.element_table_alias, "Products");
}

TEST_F(CrossEntityContextTest, ResolvePathRejectsRevisitsAfterTheHost) {
  // Orders is reached at name 0 (it is not the host) and named again at name
  // 2, through a navigation column of OrdersInTruck.
  PathResolution resolution =
      Resolve("ProductOrder", "Orders.OrdersInTruck.Orders.quantity");
  EXPECT_EQ(resolution.outcome, Outcome::kRevisit);
  EXPECT_EQ(resolution.name_index, 2);
  EXPECT_EQ(resolution.element_table_alias, "OrdersInTruck");
  EXPECT_THAT(ColumnFullNames(resolution.navigation_columns),
              ElementsAre("ProductOrder.Orders", "Orders.OrdersInTruck"));

  // Back across the edge just taken: Products -> ProductOrder fans out, but
  // ProductOrder is already on the path.
  resolution = Resolve("Orders", "ProductOrder.Products.ProductOrder");
  EXPECT_EQ(resolution.outcome, Outcome::kRevisit);
  EXPECT_EQ(resolution.name_index, 2);
  EXPECT_EQ(resolution.element_table_alias, "Products");

  // Orders is not even a neighbor of DeliveryTrucks.
  resolution =
      Resolve("ProductOrder", "Orders.OrdersInTruck.DeliveryTrucks.Orders");
  EXPECT_EQ(resolution.outcome, Outcome::kRevisit);
  EXPECT_EQ(resolution.name_index, 3);
  EXPECT_EQ(resolution.element_table_alias, "DeliveryTrucks");
}

TEST_F(CrossEntityContextTest, ResolvePathRequiresEveryHop) {
  // The edge table to Products is missing.
  PathResolution resolution = Resolve("Orders", "Products.list_price");
  EXPECT_EQ(resolution.outcome, Outcome::kNotNeighbor);
  EXPECT_EQ(resolution.name_index, 0);

  // DeliveryTrucks is not a neighbor of ProductOrder.
  resolution = Resolve("Orders", "ProductOrder.DeliveryTrucks.freight_cost");
  EXPECT_EQ(resolution.outcome, Outcome::kNotNeighbor);
  EXPECT_EQ(resolution.name_index, 1);

  // The node table DeliveryTrucks cannot be skipped.
  resolution = Resolve("Orders", "OrdersInTruck.freight_cost");
  EXPECT_EQ(resolution.outcome, Outcome::kNotFound);
  EXPECT_EQ(resolution.name_index, 1);
  EXPECT_EQ(resolution.element_table_alias, "OrdersInTruck");
  EXPECT_EQ(resolution.element_table_kind, GraphElementTable::Kind::kEdge);
}

TEST_F(CrossEntityContextTest, ResolvePathRejectsFanOut) {
  PathResolution resolution =
      Resolve("Products", "ProductOrder.Orders.quantity");
  EXPECT_EQ(resolution.outcome, Outcome::kFanOut);
  EXPECT_EQ(resolution.name_index, 0);
  EXPECT_EQ(Hop(*context_, "DeliveryTrucks", "OrdersInTruck"), "fan-out");

  resolution = Resolve("Products", "Orders.quantity");
  EXPECT_EQ(resolution.outcome, Outcome::kNotNeighbor);
  EXPECT_EQ(resolution.name_index, 0);
}

TEST_F(CrossEntityContextTest, ResolvePathOnlySeesDeclaredProperties) {
  const PathResolution resolution =
      Resolve("Orders", "ProductOrder.Products.manufacturer");
  EXPECT_EQ(resolution.outcome, Outcome::kNotFound);
  EXPECT_EQ(resolution.name_index, 2);
  EXPECT_EQ(resolution.element_table_alias, "Products");
  EXPECT_THAT(resolution.property_column, IsNull());
}

TEST_F(CrossEntityContextTest, ResolvePathMustEndAtProperty) {
  PathResolution resolution = Resolve("Orders", "ProductOrder.Products");
  EXPECT_EQ(resolution.outcome, Outcome::kEndsAtElementTable);
  EXPECT_EQ(resolution.name_index, 1);
  // The column of the last name is included.
  EXPECT_THAT(ColumnFullNames(resolution.navigation_columns),
              ElementsAre("Orders.ProductOrder", "ProductOrder.Products"));

  resolution = Resolve("Orders", "ProductOrder");
  EXPECT_EQ(resolution.outcome, Outcome::kEndsAtElementTable);
  EXPECT_EQ(resolution.name_index, 0);
  EXPECT_THAT(ColumnFullNames(resolution.navigation_columns),
              ElementsAre("Orders.ProductOrder"));
}

TEST_F(CrossEntityContextTest, ResolvePathMustEndAtReferenceableProperty) {
  // `items_total` has a cross-entity reference and `total_quantity` is a
  // measure, and neither has a type when the context is built.
  for (const char* path : {"Orders.items_total", "Orders.total_quantity"}) {
    const PathResolution resolution = Resolve("ProductOrder", path);
    EXPECT_EQ(resolution.outcome, Outcome::kNotReferenceable) << path;
    EXPECT_EQ(resolution.name_index, 1);
    EXPECT_EQ(resolution.element_table_alias, "Orders");
    EXPECT_THAT(resolution.property_column, IsNull());
  }
}

TEST_F(CrossEntityContextTest, ResolvePathErrors) {
  // Both cases are caller bugs rather than SQL errors, so they are internal
  // errors.
  const std::vector<std::string> names = {"ProductOrder", "order_id"};
  EXPECT_THAT(context_->ResolvePath("Customers", names),
              StatusIs(absl::StatusCode::kInternal,
                       HasSubstr("Unknown element table")));
  // An empty path is not a valid input: a path expression always has at least
  // one name.
  EXPECT_THAT(context_->ResolvePath("Orders", {}),
              StatusIs(absl::StatusCode::kInternal));
}

TEST(CrossEntityContextCreateTest, DuplicateAliasesAreAnError) {
  EXPECT_THAT(CrossEntityContext::Create(
                  {Node("Person", {"id"}, {}), Node("PERSON", {"id"}, {})}, {}),
              StatusIs(absl::StatusCode::kInternal,
                       HasSubstr("Duplicate element table alias")));
  EXPECT_THAT(CrossEntityContext::Create(
                  {Node("Person", {"id"}, {})},
                  {Edge("person", {"id"}, {.node_alias = "Person"}, {}, {})}),
              StatusIs(absl::StatusCode::kInternal,
                       HasSubstr("Duplicate element table alias")));
}

TEST(CrossEntityContextCreateTest, PropertyErrors) {
  // The DDL resolver passes each property once, even if several labels
  // declare it.
  EXPECT_THAT(
      CrossEntityContext::Create(
          {Node("Person", {"id"},
                {ScalarProperty("name", types::StringType()),
                 ScalarProperty("NAME", types::StringType())})},
          {}),
      StatusIs(absl::StatusCode::kInternal, HasSubstr("Duplicate property")));
  EXPECT_THAT(
      CrossEntityContext::Create(
          {Node("Person", {"id"}, {ScalarProperty("name", nullptr)})}, {}),
      StatusIs(absl::StatusCode::kInternal));
}

TEST(CrossEntityContextCreateTest, PropertiesCanHaveMeasureTypes) {
  // Owns the MEASURE type, so it is declared before `context` to outlive it.
  TypeFactory type_factory;
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(const Type* measure_type,
                       type_factory.MakeMeasureType(types::DoubleType()));
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<CrossEntityContext> context,
      CrossEntityContext::Create(
          {Node("Person", {"id"}, {}),
           // MEASURE(SUM(balance)) AS total_balance, resolved before the
           // context is built.
           Node("Account", {"id"},
                {{.name = "total_balance",
                  .type = AnnotatedType(measure_type)}})},
          {Edge("Owns", {"person_id"},
                {.node_alias = "Person", .edge_columns = {"person_id"}},
                {.node_alias = "Account", .edge_columns = {"account_id"}},
                {})}));
  // Like any property with a type, the measure gets a column that cross-entity
  // references can end at.
  const PathResolution resolution =
      ResolveDottedPath(*context, "Person", "Owns.Account.total_balance");
  EXPECT_EQ(resolution.outcome, Outcome::kOk);
  ASSERT_THAT(resolution.property_column, NotNull());
  EXPECT_EQ(resolution.property_column->FullName(), "Account.total_balance");
  EXPECT_TRUE(resolution.property_column->GetType()->IsMeasureType());
}

TEST(CrossEntityContextCreateTest, ReferencedColumnsMustCoverNodeKey) {
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<CrossEntityContext> context,
      CrossEntityContext::Create(
          {Node("Person", {"id"}, {}), Node("Account", {"id"}, {})},
          {Edge("Owns", {"person_id"},
                {.node_alias = "Person", .edge_columns = {"person_id"}},
                // Account names are not unique.
                {.node_alias = "Account",
                 .edge_columns = {"account_name"},
                 .node_columns = {"name"}},
                {})}));
  EXPECT_EQ(Hop(*context, "Owns", "Person"), "navigable");
  EXPECT_EQ(Hop(*context, "Owns", "Account"), "fan-out");
}

TEST(CrossEntityContextCreateTest, CompositeKeys) {
  // A course section is identified by course and term, and a classroom by
  // building and room number, since room numbers repeat across buildings.
  // Each section meets in one classroom.
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<CrossEntityContext> context,
      CrossEntityContext::Create(
          {Node("Sections", {"course_id", "term"}, {}),
           Node("Classrooms", {"building", "room_number"}, {})},
          {Edge("MeetsIn", {"Course_Id", "Term"},
                // Covers the edge key and the Sections key.
                // Columns match regardless of order and case.
                {.node_alias = "Sections",
                 .edge_columns = {"term", "course_id"},
                 .node_columns = {"term", "course_id"}},
                // Covers none of the edge key, and only part of
                // the Classrooms key.
                {.node_alias = "Classrooms",
                 .edge_columns = {"room_number"},
                 .node_columns = {"room_number"}},
                {})}));
  EXPECT_EQ(Hop(*context, "Sections", "MeetsIn"), "navigable");
  EXPECT_EQ(Hop(*context, "MeetsIn", "Sections"), "navigable");
  // A classroom hosts many sections.
  EXPECT_EQ(Hop(*context, "Classrooms", "MeetsIn"), "fan-out");
  // A room number matches a classroom in every building that has one.
  EXPECT_EQ(Hop(*context, "MeetsIn", "Classrooms"), "fan-out");
}

TEST(CrossEntityContextCreateTest, EmptyKeyFansOut) {
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<CrossEntityContext> context,
      CrossEntityContext::Create(
          {Node("Person", {}, {}), Node("Account", {"id"}, {})},
          {Edge("Owns", {},
                {.node_alias = "Person", .edge_columns = {"person_id"}},
                {.node_alias = "Account", .edge_columns = {"account_id"}},
                {})}));
  EXPECT_EQ(Hop(*context, "Person", "Owns"), "fan-out");
  EXPECT_EQ(Hop(*context, "Owns", "Person"), "fan-out");
  EXPECT_EQ(Hop(*context, "Owns", "Account"), "navigable");
}

TEST(CrossEntityContextCreateTest, SelfLoopEdgesAreAmbiguous) {
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<CrossEntityContext> context,
      CrossEntityContext::Create(
          {Node("Person", {"id"}, {})},
          {// Non-fan-out from and to the source, but either endpoint could be
           // meant.
           Edge("HasGuardian", {"person_id"},
                {.node_alias = "Person", .edge_columns = {"person_id"}},
                {.node_alias = "person", .edge_columns = {"guardian_id"}},
                {})}));
  EXPECT_EQ(Hop(*context, "Person", "HasGuardian"), "ambiguous");
  EXPECT_EQ(Hop(*context, "HasGuardian", "Person"), "ambiguous");
}

TEST(CrossEntityContextCreateTest, ReportsBlockedHopsAfterTheFirstName) {
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<CrossEntityContext> context,
      CrossEntityContext::Create(
          {Node("Person", {"id"}, {}),
           Node("Account", {"id"},
                {ScalarProperty("balance", types::Int64Type())}),
           Node("Bank", {"id"}, {})},
          {// Each person owns one account.
           Edge("Owns", {"person_id"},
                {.node_alias = "Person", .edge_columns = {"person_id"}},
                {.node_alias = "Account", .edge_columns = {"account_id"}}, {}),
           // An account has many transfers.
           Edge("Transfers", {"transfer_id"},
                {.node_alias = "Account", .edge_columns = {"from_id"}},
                {.node_alias = "Bank", .edge_columns = {"bank_id"}}, {}),
           Edge("LinkedTo", {"account_id"},
                {.node_alias = "Account", .edge_columns = {"account_id"}},
                {.node_alias = "Account", .edge_columns = {"linked_id"}},
                {})}));
  // The blocked edges don't affect Account's other edges.
  PathResolution resolution =
      ResolveDottedPath(*context, "Person", "Owns.Account.balance");
  EXPECT_EQ(resolution.outcome, Outcome::kOk);

  resolution =
      ResolveDottedPath(*context, "Person", "Owns.Account.Transfers.amount");
  EXPECT_EQ(resolution.outcome, Outcome::kFanOut);
  EXPECT_EQ(resolution.name_index, 2);
  EXPECT_EQ(resolution.element_table_alias, "Account");
  EXPECT_THAT(ColumnFullNames(resolution.navigation_columns),
              ElementsAre("Person.Owns", "Owns.Account"));

  resolution =
      ResolveDottedPath(*context, "Person", "Owns.Account.LinkedTo.balance");
  EXPECT_EQ(resolution.outcome, Outcome::kAmbiguousSelfLoop);
  EXPECT_EQ(resolution.name_index, 2);
  EXPECT_EQ(resolution.element_table_alias, "Account");
}

TEST(CrossEntityContextCreateTest, ParallelEdgesAreSeparateNeighbors) {
  // A person owns many accounts but manages at most one, so the two edges
  // between the same node tables fan out in opposite directions.
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<CrossEntityContext> context,
      CrossEntityContext::Create(
          {Node("Person", {"id"},
                {ScalarProperty("name", types::StringType())}),
           Node("Account", {"id"},
                {ScalarProperty("balance", types::Int64Type())})},
          {Edge("Owns", {"account_id"},
                {.node_alias = "Person", .edge_columns = {"person_id"}},
                {.node_alias = "Account", .edge_columns = {"account_id"}}, {}),
           Edge("Manages", {"person_id"},
                {.node_alias = "Person", .edge_columns = {"person_id"}},
                {.node_alias = "Account", .edge_columns = {"account_id"}},
                {})}));
  EXPECT_EQ(Hop(*context, "Person", "Owns"), "fan-out");
  EXPECT_EQ(Hop(*context, "Person", "Manages"), "navigable");
  EXPECT_EQ(Hop(*context, "Account", "Owns"), "navigable");
  EXPECT_EQ(Hop(*context, "Account", "Manages"), "fan-out");
  // Each node table has a navigation column only for the edge it can follow.
  EXPECT_THAT(NeighborColumnNames(*context, "Manages", "Person"),
              ElementsAre("name", "Manages"));
  EXPECT_THAT(NeighborColumnNames(*context, "Owns", "Account"),
              ElementsAre("balance", "Owns"));
  const PathResolution resolution =
      ResolveDottedPath(*context, "Person", "Manages.Account.balance");
  EXPECT_EQ(resolution.outcome, Outcome::kOk);
  EXPECT_THAT(ColumnFullNames(resolution.navigation_columns),
              ElementsAre("Person.Manages", "Manages.Account"));
}

TEST(CrossEntityContextCreateTest, PropertiesHideNeighbors) {
  // Owns the type of property Owns.ACCOUNT, so it is declared before
  // `context` to outlive it.
  TypeFactory type_factory;
  const StructType* account_type = nullptr;
  GOOGLESQL_ASSERT_OK(
      type_factory.MakeStructType({{"id", types::Int64Type()}}, &account_type));
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<CrossEntityContext> context,
      CrossEntityContext::Create(
          {Node("Person", {"id"}, {}),
           Node("Account", {"id"}, {NonScalar("Owns")})},
          {// Names are case-insensitive, so the property `ACCOUNT` hides the
           // neighbor `Account`.
           Edge("Owns", {"person_id"},
                {.node_alias = "Person", .edge_columns = {"person_id"}},
                {.node_alias = "Account", .edge_columns = {"account_id"}},
                {ScalarProperty("ACCOUNT", account_type)})}));
  // On Account, `Owns` is the property, which hides the edge table Owns.
  EXPECT_EQ(Hop(*context, "Account", "Owns"), "local");
  EXPECT_EQ(Hop(*context, "Person", "Owns"), "navigable");
  EXPECT_EQ(Hop(*context, "Owns", "Person"), "navigable");
  // Owns has the property column `ACCOUNT`, but no navigation column to
  // Account.
  EXPECT_THAT(NeighborColumnNames(*context, "Person", "Owns"),
              ElementsAre("ACCOUNT", "Person"));

  // On Owns, `Account` therefore names the STRUCT property `ACCOUNT`, not the
  // Account node table. The path stops there (name 1) instead of reading `id`
  // from Account, and `id` is left as a field of the property.
  const PathResolution resolution =
      ResolveDottedPath(*context, "Person", "Owns.Account.id");
  EXPECT_EQ(resolution.outcome, Outcome::kOk);
  EXPECT_EQ(resolution.name_index, 1);
  EXPECT_EQ(resolution.element_table_alias, "Owns");
  ASSERT_THAT(resolution.property_column, NotNull());
  EXPECT_EQ(resolution.property_column->FullName(), "Owns.ACCOUNT");
}

TEST(CrossEntityContextCreateTest, IgnoresReferencesToMissingOrEdgeTables) {
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<CrossEntityContext> context,
      CrossEntityContext::Create(
          {Node("Person", {"id"}, {})},
          {Edge("Owns", {"person_id"},
                {.node_alias = "Person", .edge_columns = {"person_id"}},
                {.node_alias = "Account", .edge_columns = {"account_id"}}, {}),
           Edge("Likes", {"person_id"},
                {.node_alias = "Person", .edge_columns = {"person_id"}},
                {.node_alias = "Owns", .edge_columns = {"person_id"}}, {}),
           Edge("Knows", {"person_id"}, {},
                {.node_alias = "Person", .edge_columns = {"person_id"}}, {})}));
  // Both edge tables can only navigate to Person.
  EXPECT_THAT(NeighborColumnNames(*context, "Person", "Owns"),
              ElementsAre("Person"));
  EXPECT_THAT(NeighborColumnNames(*context, "Person", "Likes"),
              ElementsAre("Person"));
  // Account is not an element table, and Owns is not a node table.
  EXPECT_EQ(Hop(*context, "Owns", "Account"), "local");
  // Knows has no source, e.g. because its SOURCE clause is missing.
  EXPECT_THAT(NeighborColumnNames(*context, "Person", "Knows"),
              ElementsAre("Person"));
  EXPECT_EQ(Hop(*context, "Likes", "Owns"), "not a neighbor");
  EXPECT_EQ(Hop(*context, "Owns", "Likes"), "not a neighbor");
}

}  // namespace
}  // namespace googlesql

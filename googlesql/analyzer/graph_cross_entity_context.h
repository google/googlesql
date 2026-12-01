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

#ifndef GOOGLESQL_ANALYZER_GRAPH_CROSS_ENTITY_CONTEXT_H_
#define GOOGLESQL_ANALYZER_GRAPH_CROSS_ENTITY_CONTEXT_H_

#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "googlesql/public/catalog.h"
#include "googlesql/public/property_graph.h"
#include "googlesql/public/simple_catalog.h"
#include "googlesql/public/types/annotation.h"
#include "googlesql/public/types/type_factory.h"
#include "absl/container/flat_hash_map.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/string_view.h"
#include "absl/types/span.h"

namespace googlesql {

// Describes a node table of a CREATE PROPERTY GRAPH statement, or the part of
// an edge table that node tables also have (see CrossEntityEdgeTableInfo), as
// needed by CrossEntityContext::Create. It uses the names written in the
// statement: the context is built before any element table is resolved, since
// a property can navigate through an element table that is resolved after it,
// so neither the catalog's graph objects (e.g. GraphNodeTableReference) nor
// their Resolved AST counterparts exist yet. All names are matched
// case-insensitively.
struct CrossEntityElementTableInfo {
  // A property declared on the element table.
  struct Property {
    std::string name;
    // The type of the property, if it is known when the context is built,
    // e.g. for a scalar property or measure whose definition only references
    // its own element table. Such a property gets a column of this type, and
    // cross-entity references can end at it. A property without a type, such
    // as one with a cross-entity reference, only hides the neighbor with the
    // same name, and cross-entity references cannot end at it yet.
    std::optional<AnnotatedType> type;
  };

  // The element table alias, which is also the name of its synthetic table.
  std::string alias;
  // The element table key columns: the KEY (...) clause, or the base table's
  // primary key when that clause is omitted.
  std::vector<std::string> key_columns;
  // All properties declared on the element table, across all of its labels.
  // Names must be unique.
  std::vector<Property> properties;
};

// Describes an edge table of a CREATE PROPERTY GRAPH statement, as needed by
// CrossEntityContext::Create.
struct CrossEntityEdgeTableInfo {
  // One endpoint of an edge table:
  //   SOURCE KEY (<edge_columns>) REFERENCES <node_alias> [(<node_columns>)]
  // or the DESTINATION equivalent. An empty `node_alias` stands for a missing
  // clause, which the DDL resolver reports.
  struct Endpoint {
    std::string node_alias;
    std::vector<std::string> edge_columns;
    // Empty when the REFERENCES column list is omitted, in which case the
    // referenced node table's key columns are used.
    std::vector<std::string> node_columns;
  };

  CrossEntityElementTableInfo element_table;
  Endpoint source;
  Endpoint destination;
};

// The element tables of one CREATE PROPERTY GRAPH statement, as seen by
// cross-entity scalar property references
// ((broken link)).
//
// Each element table is represented by a synthetic SimpleTable named after its
// alias. Its columns are:
//   * one column for each declared property that has a type (see
//     CrossEntityElementTableInfo::Property), but none for the columns of its
//     base table, and
//   * one navigation column of type ROW<neighbor> for each neighbor it can
//     reach without fanning out. The neighbors of a node table are the edge
//     tables that reference it; the neighbors of an edge table are the node
//     tables it references.
//
// The navigation columns of the host element table are the ROW-typed columns
// that its property definitions can reference. A cross-entity reference such
// as `own.account.balance` on the host element table `person` is then a chain
// of ROW field accesses:
//   person.own (ROW<own>) -> own.account (ROW<account>) -> account.balance
// ResolvePath returns the columns of that chain.
//
// Neighbors follow these rules:
//   * Non-fan-out. A node -> edge hop requires the edge-side columns of the
//     endpoint that references the node to cover the edge table's key. An edge
//     -> node hop requires the node-side (REFERENCES) columns of that endpoint
//     to cover the node table's key. Otherwise the neighbor is blocked, and
//     a path to it is PathResolution::Outcome::kFanOut.
//   * A self-loop edge is blocked in both directions, since either of its
//     endpoints could be meant: PathResolution::Outcome::kAmbiguousSelfLoop.
//   * A declared property hides the neighbor with the same name.
//   * No revisits. A path must not revisit an element table, and ResolvePath
//     enforces this. The ROW types themselves can form cycles (e.g. Orders has
//     a ROW<ProductOrder> column and ProductOrder has a ROW<Orders> column), so
//     consumers must follow explicit ROW field accesses and never expand a ROW
//     type by recursing over its table's columns.
//
// Create() tolerates mistakes that the DDL resolver reports with a location
// later, such as missing endpoints, references to undefined node tables or
// missing keys: they just leave a neighbor out or block it.
//
// The context owns its synthetic tables and the ROW types of their navigation
// columns. It must outlive every use of the columns and types it hands out,
// including any Resolved AST that references them.
class CrossEntityContext {
 public:
  // The result of ResolvePath.
  struct PathResolution {
    enum class Outcome {
      // The path is not a cross-entity reference and must be resolved locally:
      // its first name is neither a property, a neighbor nor an element table
      // of the graph, or it is a property of the host (which hides any
      // neighbor with that name).
      kNotCrossEntity,
      // The path reaches a property that a cross-entity reference can end at;
      // see `property_column`. Any names after `name_index` are fields of
      // that property.
      kOk,
      // The name refers to an element table that is already on the path, such
      // as the host itself.
      kRevisit,
      // The name refers to an element table that is not a neighbor of the
      // element table it was looked up in, e.g. a node table named without
      // the edge table that leads to it.
      kNotNeighbor,
      // The name refers to a neighbor that the hop can reach more than one
      // row of.
      kFanOut,
      // The name refers to a neighbor across a self-loop edge, so either of
      // the edge's endpoints could be meant.
      kAmbiguousSelfLoop,
      // The name, after the first one, is neither a property nor a neighbor of
      // the element table it was looked up in, nor an element table.
      kNotFound,
      // The path ends at an element table rather than at a property.
      kEndsAtElementTable,
      // The name refers to a property without a type (see
      // CrossEntityElementTableInfo::Property), such as one with a
      // cross-entity reference, so a cross-entity reference cannot end at it
      // yet.
      kNotReferenceable,
    };
    Outcome outcome = Outcome::kNotCrossEntity;
    // The index of the name `outcome` is about: the property for kOk, the
    // offending name otherwise.
    int name_index = 0;
    // The alias and kind of the element table in which the name at
    // `name_index` was looked up.
    std::string element_table_alias;
    GraphElementTable::Kind element_table_kind = GraphElementTable::Kind::kNode;
    // The navigation columns followed from the host, in order. For kOk they
    // lead to the element table of `property_column`. For kEndsAtElementTable
    // they end with the column named at `name_index`; for the other outcomes
    // they stop before it.
    std::vector<const Column*> navigation_columns;
    // kOk only: the column of the property that the path ends at.
    const Column* property_column = nullptr;
  };

  // Builds the context for the node tables `node_tables` and the edge tables
  // `edge_tables`. Aliases must be unique across both. The types of properties
  // are not owned and must outlive the context.
  static absl::StatusOr<std::unique_ptr<CrossEntityContext>> Create(
      absl::Span<const CrossEntityElementTableInfo> node_tables,
      absl::Span<const CrossEntityEdgeTableInfo> edge_tables);

  CrossEntityContext(const CrossEntityContext&) = delete;
  CrossEntityContext& operator=(const CrossEntityContext&) = delete;

  // Resolves the dotted path `names` hop by hop, starting at the host element
  // table `host_alias`.
  //
  // The first name is looked up among the properties and neighbors of the
  // host. Navigation has the lowest precedence, so callers must first try to
  // resolve the first name in every other way, e.g. as a column of the host's
  // base table or as a named constant. Each following name is looked up among
  // the properties and neighbors of the element table reached so far: a
  // property ends the path, a neighbor continues it. A first name that is a
  // property of the host is reported as kNotCrossEntity, since the property
  // hides any neighbor with that name and the name is resolved locally.
  //
  // `names` must not be empty, since a path expression always has at least
  // one name, and `host_alias` must be an element table of this context.
  // Violating either is a caller bug and returns an internal error.
  absl::StatusOr<PathResolution> ResolvePath(
      absl::string_view host_alias, absl::Span<const std::string> names) const;

 private:
  struct ElementTable;

  // What a name refers to on an element table.
  struct Member {
    enum class Kind {
      // A declared property.
      kProperty,
      // A neighbor that can be navigated to.
      kNavigation,
      // A neighbor that cannot be navigated to; see `blocked_outcome`.
      kBlockedNavigation,
    };
    Kind kind = Kind::kProperty;
    // kProperty: the property column, or null for a property declared without
    // a type.
    // kNavigation: the navigation column, of type ROW<target>.
    // kBlockedNavigation: null.
    const Column* column = nullptr;
    // kNavigation and kBlockedNavigation only: the neighbor.
    const ElementTable* target = nullptr;
    // kBlockedNavigation only: the outcome of a path to the neighbor, kFanOut
    // or kAmbiguousSelfLoop.
    PathResolution::Outcome blocked_outcome = PathResolution::Outcome::kFanOut;
  };

  // An element table together with its synthetic table.
  struct ElementTable {
    ElementTable(absl::string_view alias, GraphElementTable::Kind kind);

    // Returns the member named `name`, or null if there is none.
    const Member* FindMember(absl::string_view name) const;

    const std::string alias;
    const GraphElementTable::Kind kind;
    // The synthetic table, named after `alias`.
    const std::unique_ptr<SimpleTable> table;
    // Keyed by lowercased name.
    absl::flat_hash_map<std::string, Member> members;
  };

  CrossEntityContext() = default;

  // Returns the element table with alias `alias`, or null if there is none.
  const ElementTable* FindElementTable(absl::string_view alias) const;
  ElementTable* FindMutableElementTable(absl::string_view alias);

  // Adds the element table `info`, of kind `kind`, with a column for each of
  // its properties that has a type.
  absl::Status AddElementTable(const CrossEntityElementTableInfo& info,
                               GraphElementTable::Kind kind);

  // Records `to` as a neighbor of `from`, blocked with `blocked_outcome` if it
  // is set. No-op when `from` already has a member named after `to`: either a
  // property that hides the neighbor, or the same neighbor through the other
  // endpoint of a self-loop edge.
  absl::Status AddNeighbor(
      ElementTable& from, const ElementTable& to,
      std::optional<PathResolution::Outcome> blocked_outcome);

  // In declaration order. Owns the synthetic tables, so it is declared before
  // `type_factory_` and outlives the ROW types that point at those tables.
  std::vector<std::unique_ptr<ElementTable>> element_tables_;
  // Keyed by lowercased alias.
  absl::flat_hash_map<std::string, ElementTable*> element_tables_by_alias_;
  // Owns the ROW types of navigation columns.
  TypeFactory type_factory_;
};

}  // namespace googlesql

#endif  // GOOGLESQL_ANALYZER_GRAPH_CROSS_ENTITY_CONTEXT_H_

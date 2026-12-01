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
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "googlesql/public/catalog.h"
#include "googlesql/public/property_graph.h"
#include "googlesql/public/simple_catalog.h"
#include "googlesql/public/types/annotation.h"
#include "googlesql/public/types/row_type.h"
#include "absl/algorithm/container.h"
#include "absl/container/flat_hash_map.h"
#include "absl/container/flat_hash_set.h"
#include "absl/memory/memory.h"
#include "absl/status/status.h"
#include "googlesql/base/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/string_view.h"
#include "absl/types/span.h"
#include "googlesql/base/map_util.h"
#include "googlesql/base/ret_check.h"

namespace googlesql {
namespace {

// Returns the attributes of a synthetic column. These columns do not exist in
// storage, so they are never writable.
SimpleColumn::Attributes SyntheticColumnAttributes() {
  return {.is_writable_column = false};
}

// Returns true if `columns` contains every column of `key`, so that matching
// on `columns` finds at most one row with that key. An empty key does not
// identify rows, so nothing covers it.
bool CoversKey(absl::Span<const std::string> columns,
               absl::Span<const std::string> key) {
  if (key.empty()) {
    return false;
  }
  absl::flat_hash_set<std::string> lowercased_columns;
  for (const std::string& column : columns) {
    lowercased_columns.insert(absl::AsciiStrToLower(column));
  }
  return absl::c_all_of(key, [&](absl::string_view key_column) {
    return lowercased_columns.contains(absl::AsciiStrToLower(key_column));
  });
}

}  // namespace

CrossEntityContext::ElementTable::ElementTable(absl::string_view alias,
                                               GraphElementTable::Kind kind)
    : alias(alias), kind(kind), table(std::make_unique<SimpleTable>(alias)) {}

const CrossEntityContext::Member* CrossEntityContext::ElementTable::FindMember(
    absl::string_view name) const {
  return googlesql_base::FindOrNull(members, absl::AsciiStrToLower(name));
}

absl::StatusOr<std::unique_ptr<CrossEntityContext>> CrossEntityContext::Create(
    absl::Span<const CrossEntityElementTableInfo> node_tables,
    absl::Span<const CrossEntityEdgeTableInfo> edge_tables) {
  auto context = absl::WrapUnique(new CrossEntityContext());

  // Every synthetic table is created before any navigation column, since a
  // navigation column's ROW type points at its neighbor's table.
  absl::flat_hash_map<std::string, const CrossEntityElementTableInfo*>
      node_tables_by_alias;
  for (const CrossEntityElementTableInfo& node_info : node_tables) {
    GOOGLESQL_RETURN_IF_ERROR(
        context->AddElementTable(node_info, GraphElementTable::Kind::kNode));
    node_tables_by_alias.emplace(absl::AsciiStrToLower(node_info.alias),
                                 &node_info);
  }
  for (const CrossEntityEdgeTableInfo& edge_info : edge_tables) {
    GOOGLESQL_RETURN_IF_ERROR(context->AddElementTable(edge_info.element_table,
                                             GraphElementTable::Kind::kEdge));
  }

  for (const CrossEntityEdgeTableInfo& edge_info : edge_tables) {
    ElementTable* edge =
        context->FindMutableElementTable(edge_info.element_table.alias);
    GOOGLESQL_RET_CHECK(edge != nullptr);
    const bool is_self_loop = googlesql_base::CaseEqual(
        edge_info.source.node_alias, edge_info.destination.node_alias);
    for (const CrossEntityEdgeTableInfo::Endpoint* endpoint :
         {&edge_info.source, &edge_info.destination}) {
      // A missing endpoint, or a reference to an undefined element table or to
      // one that is not a node table, is reported by the DDL resolver.
      const CrossEntityElementTableInfo* node_info = googlesql_base::FindPtrOrNull(
          node_tables_by_alias, absl::AsciiStrToLower(endpoint->node_alias));
      if (node_info == nullptr) {
        continue;
      }
      ElementTable* node = context->FindMutableElementTable(node_info->alias);
      GOOGLESQL_RET_CHECK(node != nullptr);

      std::optional<PathResolution::Outcome> node_to_edge;
      std::optional<PathResolution::Outcome> edge_to_node;
      if (is_self_loop) {
        node_to_edge = PathResolution::Outcome::kAmbiguousSelfLoop;
        edge_to_node = PathResolution::Outcome::kAmbiguousSelfLoop;
      } else {
        // N1: a node row matches at most one edge row.
        if (!CoversKey(endpoint->edge_columns,
                       edge_info.element_table.key_columns)) {
          node_to_edge = PathResolution::Outcome::kFanOut;
        }
        // N2: an edge row matches at most one node row.
        const std::vector<std::string>& node_columns =
            endpoint->node_columns.empty() ? node_info->key_columns
                                           : endpoint->node_columns;
        if (!CoversKey(node_columns, node_info->key_columns)) {
          edge_to_node = PathResolution::Outcome::kFanOut;
        }
      }
      GOOGLESQL_RETURN_IF_ERROR(context->AddNeighbor(*node, *edge, node_to_edge));
      GOOGLESQL_RETURN_IF_ERROR(context->AddNeighbor(*edge, *node, edge_to_node));
    }
  }
  return context;
}

absl::Status CrossEntityContext::AddElementTable(
    const CrossEntityElementTableInfo& info, GraphElementTable::Kind kind) {
  GOOGLESQL_RET_CHECK(!info.alias.empty());
  auto element_table = std::make_unique<ElementTable>(info.alias, kind);
  // Properties are recorded before any neighbor so that they hide neighbors
  // with the same name.
  for (const CrossEntityElementTableInfo::Property& property :
       info.properties) {
    GOOGLESQL_RET_CHECK(!property.name.empty());
    auto [it, inserted] = element_table->members.try_emplace(
        absl::AsciiStrToLower(property.name),
        Member{.kind = Member::Kind::kProperty});
    GOOGLESQL_RET_CHECK(inserted) << "Duplicate property " << property.name
                        << " of element table " << info.alias;
    if (property.type.has_value()) {
      GOOGLESQL_RET_CHECK(property.type->type != nullptr);
      auto column = std::make_unique<SimpleColumn>(info.alias, property.name,
                                                   *property.type,
                                                   SyntheticColumnAttributes());
      const Column* column_ptr = column.get();
      GOOGLESQL_RETURN_IF_ERROR(element_table->table->AddColumn(std::move(column)));
      it->second.column = column_ptr;
    }
  }
  GOOGLESQL_RET_CHECK(element_tables_by_alias_
                .emplace(absl::AsciiStrToLower(info.alias), element_table.get())
                .second)
      << "Duplicate element table alias " << info.alias;
  element_tables_.push_back(std::move(element_table));
  return absl::OkStatus();
}

absl::Status CrossEntityContext::AddNeighbor(
    ElementTable& from, const ElementTable& to,
    std::optional<PathResolution::Outcome> blocked_outcome) {
  auto [it, inserted] = from.members.try_emplace(
      absl::AsciiStrToLower(to.alias), Member{.target = &to});
  if (!inserted) {
    return absl::OkStatus();
  }
  Member& member = it->second;
  if (blocked_outcome.has_value()) {
    member.kind = Member::Kind::kBlockedNavigation;
    member.blocked_outcome = *blocked_outcome;
  } else {
    const RowType* row_type = nullptr;
    GOOGLESQL_RETURN_IF_ERROR(type_factory_.MakeRowType(to.table.get(),
                                              to.table->FullName(), &row_type));
    auto column = std::make_unique<SimpleColumn>(
        from.table->Name(), to.alias, row_type, SyntheticColumnAttributes());
    const Column* column_ptr = column.get();
    GOOGLESQL_RETURN_IF_ERROR(from.table->AddColumn(std::move(column)));
    member.kind = Member::Kind::kNavigation;
    member.column = column_ptr;
  }
  return absl::OkStatus();
}

const CrossEntityContext::ElementTable* CrossEntityContext::FindElementTable(
    absl::string_view alias) const {
  return googlesql_base::FindPtrOrNull(element_tables_by_alias_,
                            absl::AsciiStrToLower(alias));
}

CrossEntityContext::ElementTable* CrossEntityContext::FindMutableElementTable(
    absl::string_view alias) {
  return googlesql_base::FindPtrOrNull(element_tables_by_alias_,
                            absl::AsciiStrToLower(alias));
}

absl::StatusOr<CrossEntityContext::PathResolution>
CrossEntityContext::ResolvePath(absl::string_view host_alias,
                                absl::Span<const std::string> names) const {
  using Outcome = PathResolution::Outcome;
  const ElementTable* current = FindElementTable(host_alias);
  GOOGLESQL_RET_CHECK(current != nullptr) << "Unknown element table " << host_alias;
  GOOGLESQL_RET_CHECK(!names.empty());

  absl::flat_hash_set<const ElementTable*> visited = {current};
  PathResolution resolution;
  for (int i = 0; i < names.size(); ++i) {
    resolution.name_index = i;
    resolution.element_table_alias = current->alias;
    resolution.element_table_kind = current->kind;
    const Member* member = current->FindMember(names[i]);
    if (member == nullptr) {
      const ElementTable* named = FindElementTable(names[i]);
      if (named == nullptr) {
        resolution.outcome =
            i == 0 ? Outcome::kNotCrossEntity : Outcome::kNotFound;
      } else {
        resolution.outcome =
            visited.contains(named) ? Outcome::kRevisit : Outcome::kNotNeighbor;
      }
      return resolution;
    }
    switch (member->kind) {
      case Member::Kind::kProperty:
        if (i == 0) {
          resolution.outcome = Outcome::kNotCrossEntity;
        } else if (member->column == nullptr) {
          resolution.outcome = Outcome::kNotReferenceable;
        } else {
          resolution.outcome = Outcome::kOk;
          resolution.property_column = member->column;
        }
        return resolution;
      case Member::Kind::kBlockedNavigation:
        if (visited.contains(member->target)) {
          resolution.outcome = Outcome::kRevisit;
        } else {
          resolution.outcome = member->blocked_outcome;
        }
        return resolution;
      case Member::Kind::kNavigation:
        if (!visited.insert(member->target).second) {
          resolution.outcome = Outcome::kRevisit;
          return resolution;
        }
        resolution.navigation_columns.push_back(member->column);
        current = member->target;
        break;
    }
  }
  resolution.outcome = Outcome::kEndsAtElementTable;
  return resolution;
}

}  // namespace googlesql

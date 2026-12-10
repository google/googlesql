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

#ifndef GOOGLESQL_RESOLVED_AST_RESOLVED_AST_DESCRIPTOR_H_
#define GOOGLESQL_RESOLVED_AST_RESOLVED_AST_DESCRIPTOR_H_

#include <optional>
#include <vector>

#include "googlesql/resolved_ast/resolved_ast_descriptor_decls.h"  
#include "googlesql/resolved_ast/resolved_node.h"
#include "googlesql/resolved_ast/resolved_node_kind.pb.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/string_view.h"
#include "absl/types/span.h"

namespace googlesql {

struct ResolvedNodeDescriptor;

namespace resolved_ast_descriptor_internal {
absl::Status NoOpForEachChildNode(
    const ResolvedNode* node,
    absl::FunctionRef<absl::Status(const ResolvedNode*)> fn);
}  // namespace resolved_ast_descriptor_internal

// Ignorability mode for a Resolved AST field, corresponding to the Python
// constants IGNORABLE, NOT_IGNORABLE, and IGNORABLE_DEFAULT in
// gen_resolved_ast.py (no pre-existing C++ enum).
enum class FieldIgnorability {
  kIgnorable,
  kNotIgnorable,
  kIgnorableDefault,
};

// Static metadata describing one field declared on a ResolvedNode class
// (concrete or abstract), generated from gen_resolved_ast.py. Inherited fields
// on subclasses reference the defining class's `ResolvedFieldDescriptor`
// instance so `tag_id` and metadata remain unambiguous and deduplicated. Since
// subclasses share that instance, only metadata that cannot vary by subclass
// belongs here.
struct ResolvedFieldDescriptor {
  absl::string_view name;
  // The node descriptor of the class where this field is declared. `tag_id` is
  // unique within `defining_node`.
  const ResolvedNodeDescriptor* defining_node = nullptr;
  int tag_id = 0;
  bool is_vector = false;
  // True if the field (or each element when `is_vector` is true) is a
  // `ResolvedNode` pointer.
  bool is_node_type = false;
  FieldIgnorability ignorability = FieldIgnorability::kIgnorable;

  // Invokes `fn` for each child `ResolvedNode*` held in this field on `node`
  // (without marking fields accessed), skipping an unset singular field and
  // stopping at and returning the first non-OK status from `fn`. Defaults to a
  // no-op for non-node fields so callers do not need null checks.
  // Returns an INTERNAL error (GOOGLESQL_RET_CHECK failure) if `node` is null, if
  // `is_node_type` is true and `node` is not an instance of `defining_node`, or
  // if a vector node field contains a null element.
  absl::Status (*for_each_child_node)(
      const ResolvedNode* node,
      absl::FunctionRef<absl::Status(const ResolvedNode*)> fn) =
      &resolved_ast_descriptor_internal::NoOpForEachChildNode;

  // Returns the child `ResolvedNode*` held in this singular node field on
  // `node` (or nullptr if unset), without marking fields accessed.
  // Returns an INTERNAL error if `!is_node_type || is_vector`, if `node` is
  // null, or if `node` is not an instance of `defining_node`.
  absl::StatusOr<const ResolvedNode*> GetChildNode(
      const ResolvedNode* node) const;

  // Returns all child `ResolvedNode*` pointers held in this repeated node field
  // on `node` in order, without marking fields accessed.
  // Returns an INTERNAL error if `!is_node_type || !is_vector`, if `node` is
  // null, if `node` is not an instance of `defining_node`, or if the vector
  // contains a null element.
  absl::StatusOr<std::vector<const ResolvedNode*>> GetChildNodes(
      const ResolvedNode* node) const;
};

// Static metadata describing a ResolvedNode class (concrete or abstract).
struct ResolvedNodeDescriptor {
  // Concrete `ResolvedNodeKind`, or `std::nullopt` for abstract classes.
  std::optional<ResolvedNodeKind> kind;
  absl::string_view name;
  // Direct superclass descriptor, or nullptr only on `ResolvedNode`'s own
  // descriptor.
  const ResolvedNodeDescriptor* parent = nullptr;
  // Direct subclass descriptors.
  absl::Span<const ResolvedNodeDescriptor* const> subclasses;
  // Fields declared directly on this class. Virtual getters declared in
  // `extra_defs` (e.g. `ResolvedComputedColumnBase::expr()`) are not fields.
  absl::Span<const ResolvedFieldDescriptor> own_fields;
  // All fields on this class: inherited fields in root-to-leaf order, followed
  // by own fields, each in declaration order. Each entry points into its
  // defining class's `own_fields`.
  absl::Span<const ResolvedFieldDescriptor* const> all_fields;

  bool is_abstract() const { return !kind.has_value(); }
};

// Returns the static descriptor for concrete node kind `kind`, or nullptr if
// `kind` is not a valid concrete ResolvedNodeKind.
// For abstract classes (or compile-time lookup by C++ type), use
// `GetResolvedNodeDescriptor<NodeT>()`.
const ResolvedNodeDescriptor* GetResolvedNodeDescriptor(ResolvedNodeKind kind);

// Returns descriptors for all Resolved AST classes (concrete and abstract),
// starting with `ResolvedNode` and then in gen_resolved_ast.py declaration
// order, so every class appears after its superclass.
absl::Span<const ResolvedNodeDescriptor* const> GetAllResolvedNodeDescriptors();

}  // namespace googlesql

#endif  // GOOGLESQL_RESOLVED_AST_RESOLVED_AST_DESCRIPTOR_H_

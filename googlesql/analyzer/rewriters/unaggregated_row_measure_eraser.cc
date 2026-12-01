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

#include "googlesql/analyzer/rewriters/unaggregated_row_measure_eraser.h"

#include <memory>
#include <optional>
#include <utility>

#include "googlesql/common/type_visitors.h"
#include "googlesql/public/builtin_function.pb.h"
#include "googlesql/public/function.h"
#include "googlesql/public/types/annotation.h"
#include "googlesql/public/types/measure_type.h"
#include "googlesql/public/types/type.h"
#include "googlesql/public/types/type_factory.h"
#include "googlesql/public/value.h"
#include "googlesql/resolved_ast/resolved_ast.h"
#include "googlesql/resolved_ast/resolved_ast_rewrite_visitor.h"
#include "googlesql/resolved_ast/resolved_ast_visitor.h"
#include "googlesql/resolved_ast/resolved_column.h"
#include "googlesql/resolved_ast/resolved_node.h"
#include "googlesql/resolved_ast/rewrite_utils.h"
#include "absl/container/flat_hash_set.h"
#include "absl/status/status.h"
#include "googlesql/base/status_macros.h"
#include "absl/status/statusor.h"
#include "googlesql/base/ret_check.h"

namespace googlesql {
namespace {

// Returns the set of `MeasureType` pointers produced by measure-typed
// `ResolvedGetRowField` nodes under `root`, and enforces via `GOOGLESQL_RET_CHECK` that
// none of them are aggregated by `AGG(...)`.
//
// Because table and TVF scans allocate fresh `MeasureType` instances for
// projected columns while `ResolvedGetRowField` uses the catalog column's
// `MeasureType` pointer, the returned pointers identify row-sourced measures
// without colliding with scan-projected measure columns.
absl::StatusOr<absl::flat_hash_set<const MeasureType*>> CollectRowMeasureTypes(
    const ResolvedNode& root) {
  // Collects `MeasureType` pointers from every measure-typed
  // `ResolvedGetRowField` and every `FN_AGG` call visited.
  class Collector : public ResolvedASTVisitor {
   public:
    absl::Status VisitResolvedGetRowField(
        const ResolvedGetRowField* node) override {
      if (node->type()->IsMeasureType()) {
        target_measures_.insert(node->type()->AsMeasure());
      }
      return DefaultVisit(node);
    }

    absl::Status VisitResolvedAggregateFunctionCall(
        const ResolvedAggregateFunctionCall* node) override {
      if (node->function() != nullptr &&
          node->function()->IsGoogleSQLBuiltin(FN_AGG)) {
        GOOGLESQL_RET_CHECK_EQ(node->argument_list().size(), 1);
        const MeasureType* measure_type =
            node->argument_list()[0]->type()->AsMeasure();
        GOOGLESQL_RET_CHECK(measure_type != nullptr);
        agged_measures_.insert(measure_type);
      }
      return DefaultVisit(node);
    }

    absl::StatusOr<absl::flat_hash_set<const MeasureType*>>
    ValidateAndReleaseTargetMeasures() && {
      for (const MeasureType* measure_type : target_measures_) {
        GOOGLESQL_RET_CHECK(!agged_measures_.contains(measure_type))
            << "Cannot erase aggregated row-sourced measure: "
            << measure_type->DebugString();
      }
      return std::move(target_measures_);
    }

   private:
    // Distinct `MeasureType` pointers found on visited `ResolvedGetRowField`
    // nodes.
    absl::flat_hash_set<const MeasureType*> target_measures_;
    // Distinct `MeasureType` pointers aggregated by visited `FN_AGG` calls.
    absl::flat_hash_set<const MeasureType*> agged_measures_;
  };

  Collector collector;
  GOOGLESQL_RETURN_IF_ERROR(root.Accept(&collector));
  return std::move(collector).ValidateAndReleaseTargetMeasures();
}

// Returns true if `type` is in `target_measures` or is a composite type that
// transitively contains a `MeasureType` in `target_measures`.
bool ContainsTargetMeasure(
    const Type& type,
    const absl::flat_hash_set<const MeasureType*>& target_measures) {
  if (type.IsMeasureType()) {
    return target_measures.contains(type.AsMeasure());
  }
  for (const Type* component_type : type.ComponentTypes()) {
    if (ContainsTargetMeasure(*component_type, target_measures)) {
      return true;
    }
  }
  return false;
}

// Replaces any `MeasureType` in `target_measures_` with `STRUCT<>` and clears
// its type annotations, recursively reconstructing enclosing composite types.
class UnaggregatedRowMeasureTypeReplacer : public TypeRewriter {
 public:
  UnaggregatedRowMeasureTypeReplacer(
      const absl::flat_hash_set<const MeasureType*>& target_measures,
      TypeFactory& type_factory)
      : TypeRewriter(type_factory), target_measures_(target_measures) {}

  UnaggregatedRowMeasureTypeReplacer(
      const UnaggregatedRowMeasureTypeReplacer&) = delete;
  UnaggregatedRowMeasureTypeReplacer& operator=(
      const UnaggregatedRowMeasureTypeReplacer&) = delete;

  absl::StatusOr<AnnotatedType> PostVisit(
      AnnotatedType annotated_type) override {
    if (annotated_type.type->IsMeasureType() &&
        target_measures_.contains(annotated_type.type->AsMeasure())) {
      return AnnotatedType(types::EmptyStructType(),
                           /*annotation_map=*/nullptr);
    }
    return annotated_type;
  }

 private:
  // Set of unaggregated row-sourced `MeasureType` pointers to replace with
  // `STRUCT<>`. Outlives this visitor.
  const absl::flat_hash_set<const MeasureType*>& target_measures_;
};

// Rewrites `ResolvedGetRowField` nodes whose `MeasureType` is in
// `target_measures_` into `STRUCT<>` literals, and updates all `ResolvedColumn`
// and expression types propagating those `MeasureType` pointers to `STRUCT<>`.
class UnaggregatedRowMeasureRewriter : public ResolvedASTRewriteVisitor {
 public:
  UnaggregatedRowMeasureRewriter(
      const absl::flat_hash_set<const MeasureType*>& target_measures,
      TypeFactory& type_factory)
      : target_measures_(target_measures),
        type_replacer_(target_measures, type_factory) {}

  UnaggregatedRowMeasureRewriter(const UnaggregatedRowMeasureRewriter&) =
      delete;
  UnaggregatedRowMeasureRewriter& operator=(
      const UnaggregatedRowMeasureRewriter&) = delete;

 protected:
  absl::StatusOr<std::unique_ptr<const ResolvedNode>>
  PostVisitResolvedGetRowField(
      std::unique_ptr<const ResolvedGetRowField> node) override {
    // `PostVisitAnnotatedType` rewrites `node->type()` before this method runs,
    // so check the original type on the catalog column.
    const Type* column_type = node->column()->GetType();
    if (!column_type->IsMeasureType() ||
        !target_measures_.contains(column_type->AsMeasure())) {
      return node;
    }
    GOOGLESQL_RET_CHECK(node->type()->Equals(types::EmptyStructType()));
    GOOGLESQL_ASSIGN_OR_RETURN(Value empty_struct_value,
                     Value::MakeStruct(types::EmptyStructType(), {}));
    return MakeResolvedLiteral(types::EmptyStructType(),
                               std::move(empty_struct_value));
  }

  absl::StatusOr<ResolvedColumn> PostVisitResolvedColumn(
      const ResolvedColumn& column) override {
    if (!ContainsTargetMeasure(*column.type(), target_measures_)) {
      return column;
    }
    GOOGLESQL_ASSIGN_OR_RETURN(AnnotatedType rewritten_type,
                     type_replacer_.Visit(column.annotated_type()));
    return ResolvedColumn(column.column_id(), column.table_name_id(),
                          column.name_id(), rewritten_type);
  }

  absl::StatusOr<AnnotatedType> PostVisitAnnotatedType(
      const Type* type,
      std::optional<const AnnotationMap*> annotation_map) override {
    const AnnotationMap* input_annotation_map =
        annotation_map.has_value() ? *annotation_map : nullptr;
    if (type == nullptr || !ContainsTargetMeasure(*type, target_measures_)) {
      return AnnotatedType(type, input_annotation_map);
    }
    return type_replacer_.Visit(AnnotatedType(type, input_annotation_map));
  }

 private:
  // Set of unaggregated row-sourced `MeasureType` pointers to erase. Outlives
  // this visitor.
  const absl::flat_hash_set<const MeasureType*>& target_measures_;
  // Rewrites types and composite type annotations containing
  // `target_measures_`.
  UnaggregatedRowMeasureTypeReplacer type_replacer_;
};

}  // namespace

absl::StatusOr<std::unique_ptr<const ResolvedNode>> EraseRowMeasures(
    std::unique_ptr<const ResolvedNode> node, TypeFactory& type_factory) {
  GOOGLESQL_RET_CHECK(node != nullptr);
  GOOGLESQL_ASSIGN_OR_RETURN(absl::flat_hash_set<const MeasureType*> target_measures,
                   CollectRowMeasureTypes(*node));
  if (target_measures.empty()) {
    return node;
  }

  UnaggregatedRowMeasureRewriter rewriter(target_measures, type_factory);
  GOOGLESQL_ASSIGN_OR_RETURN(node, rewriter.VisitAll(std::move(node)));
  return PruneUnusedCorrelatedParameters(std::move(node));
}

}  // namespace googlesql

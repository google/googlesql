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

#include "googlesql/analyzer/annotation_propagator.h"

#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include "googlesql/common/errors.h"
#include "googlesql/common/sql_function_utils.h"
#include "googlesql/parser/ast_node.h"
#include "googlesql/parser/parse_tree_errors.h"
#include "googlesql/public/analyzer_options.h"
#include "googlesql/public/annotation/collation.h"
#include "googlesql/public/annotation/is_versioned.h"
#include "googlesql/public/annotation/vector_dims.h"
#include "googlesql/public/annotation/vector_encoding.h"
#include "googlesql/public/function.h"
#include "googlesql/public/options.pb.h"
#include "googlesql/public/types/annotation.h"
#include "googlesql/public/types/type_factory.h"
#include "googlesql/resolved_ast/resolved_ast.h"
#include "googlesql/resolved_ast/resolved_column.h"
#include "googlesql/resolved_ast/resolved_node.h"
#include "googlesql/resolved_ast/resolved_node_kind.pb.h"
#include "googlesql/base/check.h"
#include "absl/status/status.h"
#include "googlesql/base/status_macros.h"
#include "googlesql/base/ret_check.h"

namespace googlesql {

AnnotationPropagator::AnnotationPropagator(
    const AnalyzerOptions& analyzer_options, TypeFactory& type_factory)
    : analyzer_options_(analyzer_options), type_factory_(type_factory) {
  InitializeAnnotationSpecs(analyzer_options_);
}

void AnnotationPropagator::InitializeAnnotationSpecs(
    const AnalyzerOptions& analyzer_options) {
  if (!analyzer_options.language().LanguageFeatureEnabled(
          FEATURE_ANNOTATION_FRAMEWORK)) {
    return;
  }

  if (analyzer_options.language().LanguageFeatureEnabled(
          FEATURE_COLLATION_SUPPORT)) {
    owned_annotation_specs_.push_back(std::make_unique<CollationAnnotation>());
  }

  if (analyzer_options.language().LanguageFeatureEnabled(
          FEATURE_VERSION_AWARE_DML)) {
    owned_annotation_specs_.push_back(
        std::make_unique<IsVersionedAnnotation>());
  }

  if (analyzer_options.language().LanguageFeatureEnabled(FEATURE_VECTOR_TYPE)) {
    owned_annotation_specs_.push_back(std::make_unique<VectorDimsAnnotation>());
    owned_annotation_specs_.push_back(
        std::make_unique<VectorEncodingAnnotation>());
  }

  // Copy GoogleSQL annotation specs to combined_annotation_specs_
  for (const auto& annotation_spec : owned_annotation_specs_) {
    annotation_specs_.push_back(annotation_spec.get());
  }

  // Copy Engine Specific annotation specs to combined_annotation_specs_
  for (const auto& annotation_spec : analyzer_options.get_annotation_specs()) {
    annotation_specs_.push_back(annotation_spec);
  }
}

static absl::Status CheckAndPropagateAnnotationsImpl(
    const ResolvedNode* resolved_node,
    const std::vector<AnnotationSpec*>* annotation_specs,
    AnnotationMap* annotation_map) {
  for (AnnotationSpec* annotation_spec : *annotation_specs) {
    switch (resolved_node->node_kind()) {
      case RESOLVED_COLUMN_REF: {
        GOOGLESQL_RET_CHECK_FAIL()
            << "Should have propagated all annotations on ColumnRef";
      }
      case RESOLVED_ARGUMENT_REF: {
        // ResolvedArgRef passes through all annotations.
        // We should have already propagated them all directly, instead of
        // hitting this logic.
        // TODO: ResolvedColumnRef and probably CAST() to same type
        // (or same slot if part of a STRUCT if no associated type annotation
        // should be the same.)
        GOOGLESQL_RET_CHECK_FAIL() << "Should have propagated all annotations on ArgRef";
      }
      case RESOLVED_PARAMETER: {
        auto* parameter = resolved_node->GetAs<ResolvedParameter>();
        GOOGLESQL_RETURN_IF_ERROR(annotation_spec->CheckAndPropagateForParameter(
            *parameter, annotation_map));
      } break;
      case RESOLVED_GET_STRUCT_FIELD: {
        auto* get_struct_field = resolved_node->GetAs<ResolvedGetStructField>();
        GOOGLESQL_RETURN_IF_ERROR(annotation_spec->CheckAndPropagateForGetStructField(
            *get_struct_field, annotation_map));
      } break;
      case RESOLVED_GET_ROW_FIELD: {
        auto* get_row_field = resolved_node->GetAs<ResolvedGetRowField>();
        GOOGLESQL_RETURN_IF_ERROR(annotation_spec->CheckAndPropagateForGetRowField(
            *get_row_field, annotation_map));
      } break;
      case RESOLVED_MAKE_STRUCT: {
        GOOGLESQL_RET_CHECK(annotation_map->IsStructMap());
        auto* make_struct = resolved_node->GetAs<ResolvedMakeStruct>();
        GOOGLESQL_RETURN_IF_ERROR(annotation_spec->CheckAndPropagateForMakeStruct(
            *make_struct, annotation_map->AsStructMap()));
      } break;
      case RESOLVED_MAKE_MAP: {
        GOOGLESQL_RET_CHECK(annotation_map->IsStructMap());
        auto* make_map = resolved_node->GetAs<ResolvedMakeMap>();
        GOOGLESQL_RETURN_IF_ERROR(annotation_spec->CheckAndPropagateForMakeMap(
            *make_map, annotation_map->AsStructMap()));
      } break;
      case RESOLVED_FUNCTION_CALL: {
        auto* function_call = resolved_node->GetAs<ResolvedFunctionCall>();
        GOOGLESQL_RETURN_IF_ERROR(annotation_spec->CheckAndPropagateForFunctionCallBase(
            *function_call, annotation_map));
      } break;
      case RESOLVED_AGGREGATE_FUNCTION_CALL: {
        auto* function_call =
            resolved_node->GetAs<ResolvedAggregateFunctionCall>();
        GOOGLESQL_RETURN_IF_ERROR(annotation_spec->CheckAndPropagateForFunctionCallBase(
            *function_call, annotation_map));
      } break;
      case RESOLVED_ANALYTIC_FUNCTION_CALL: {
        auto* function_call =
            resolved_node->GetAs<ResolvedAnalyticFunctionCall>();
        GOOGLESQL_RETURN_IF_ERROR(annotation_spec->CheckAndPropagateForFunctionCallBase(
            *function_call, annotation_map));
      } break;
      case RESOLVED_ESTIMATOR_FUNCTION_CALL: {
        auto* function_call =
            resolved_node->GetAs<ResolvedEstimatorFunctionCall>();
        GOOGLESQL_RETURN_IF_ERROR(annotation_spec->CheckAndPropagateForFunctionCallBase(
            *function_call, annotation_map));
      } break;
      case RESOLVED_CAST: {
        auto* cast = resolved_node->GetAs<ResolvedCast>();
        GOOGLESQL_RETURN_IF_ERROR(
            annotation_spec->CheckAndPropagateForCast(*cast, annotation_map));
      } break;
      case RESOLVED_SUBQUERY_EXPR: {
        auto* subquery_expr = resolved_node->GetAs<ResolvedSubqueryExpr>();
        GOOGLESQL_RETURN_IF_ERROR(annotation_spec->CheckAndPropagateForSubqueryExpr(
            *subquery_expr, annotation_map));
      } break;
      default:
        break;
    }
  }
  return absl::OkStatus();
}

// Annotation propagation in SQL functions is defined to be exactly that outside
// of them. It is not to be customized by annotation specs.
static absl::Status PropagateAnnotationsForSqlFunctionCall(ResolvedExpr& expr) {
  GOOGLESQL_ASSIGN_OR_RETURN(
      std::optional<SqlFunctionBodyInfo> body_info,
      ExtractSqlFunctionBodyInfo(*expr.GetAs<ResolvedFunctionCallBase>()));
  GOOGLESQL_RET_CHECK(body_info.has_value());
  const ResolvedExpr* body_expr = body_info->body_expr;
  GOOGLESQL_RET_CHECK(body_expr != nullptr);
  const auto [resolved_type, annotations] = body_expr->annotated_type();

  // The resolved type must be identical except for annotations.
  // Any propagation errors (e.g. conflicting annotations) would have
  // already been reported.
  GOOGLESQL_RET_CHECK(expr.type()->Equivalent(resolved_type))
      << expr.type()->DebugString() << " vs " << resolved_type->DebugString();
  expr.set_type_annotation_map(annotations);
  return absl::OkStatus();
}

static absl::Status PropagateStatusWithErrorLocation(
    absl::Status status, const ASTNode* error_node) {
  if (!status.ok() && error_node != nullptr) {
    return StatusWithInternalErrorLocation(
        status, GetErrorLocationPoint(error_node,
                                      /*include_leftmost_child=*/false));
  }
  return status;
}

absl::Status AnnotationPropagator::CheckAndPropagateAnnotations(
    const ASTNode* error_node, ResolvedNode* resolved_node) {
  if (!analyzer_options_.language().LanguageFeatureEnabled(
          FEATURE_ANNOTATION_FRAMEWORK)) {
    return absl::OkStatus();
  }
  if (resolved_node->IsExpression()) {
    auto* expr = resolved_node->GetAs<ResolvedExpr>();

    if (expr->Is<ResolvedFunctionCallBase>() &&
        IsSqlDefined(expr->GetAs<ResolvedFunctionCallBase>()->function())) {
      return PropagateAnnotationsForSqlFunctionCall(*expr);
    }

    // TODO: support annotation for Proto and ExtendedType.
    if (expr->type()->IsProto() || expr->type()->IsExtendedType()) {
      return absl::OkStatus();
    }
    std::unique_ptr<AnnotationMap> annotation_map =
        AnnotationMap::Create(expr->type());
    GOOGLESQL_RETURN_IF_ERROR(PropagateStatusWithErrorLocation(
        CheckAndPropagateAnnotationsImpl(resolved_node, &annotation_specs_,
                                         annotation_map.get()),
        error_node));
    // It is possible that annotation_map is empty after all the propagation,
    // set type_annotation_map to nullptr in this case.
    if (annotation_map->Empty()) {
      expr->set_type_annotation_map(nullptr);
    } else {
      GOOGLESQL_ASSIGN_OR_RETURN(const AnnotationMap* type_factory_owned_map,
                       type_factory_.TakeOwnership(std::move(annotation_map)));
      expr->set_type_annotation_map(type_factory_owned_map);
    }
  } else if (resolved_node->Is<ResolvedSetOperationScan>()) {
    auto* set_operation_scan = resolved_node->GetAs<ResolvedSetOperationScan>();
    // Owns the pointers.
    std::vector<std::unique_ptr<AnnotationMap>> annotation_maps;
    std::vector<AnnotationMap*> annotation_map_ptrs;
    for (const ResolvedColumn& column : set_operation_scan->column_list()) {
      if (column.type()->IsProto() || column.type()->IsExtendedType()) {
        annotation_maps.push_back(nullptr);
        annotation_map_ptrs.push_back(nullptr);
      } else {
        annotation_maps.push_back(AnnotationMap::Create(column.type()));
        annotation_map_ptrs.push_back(annotation_maps.back().get());
      }
    }

    // Check and propagate the annotations for set operations for every
    // AnnotationSpec supported by the resolver.
    for (AnnotationSpec* annotation_spec : annotation_specs_) {
      GOOGLESQL_RETURN_IF_ERROR(PropagateStatusWithErrorLocation(
          annotation_spec->CheckAndPropagateForSetOperationScan(
              *set_operation_scan, annotation_map_ptrs),
          error_node));
    }

    std::vector<ResolvedColumn> annotated_column_list;
    annotated_column_list.reserve(set_operation_scan->column_list_size());
    for (int i = 0; i < set_operation_scan->column_list_size(); i++) {
      const ResolvedColumn& original_column =
          set_operation_scan->column_list(i);
      if (annotation_maps[i] == nullptr || annotation_maps[i]->Empty()) {
        annotated_column_list.push_back(original_column);
        continue;
      }

      GOOGLESQL_ASSIGN_OR_RETURN(
          const AnnotationMap* column_annotation_map,
          type_factory_.TakeOwnership(std::move(annotation_maps[i])));

      annotated_column_list.push_back(ResolvedColumn(
          original_column.column_id(), original_column.table_name_id(),
          original_column.name_id(),
          AnnotatedType(original_column.type(), column_annotation_map)));
    }
    set_operation_scan->set_column_list(std::move(annotated_column_list));
  } else if (resolved_node->Is<ResolvedRecursiveScan>()) {
    auto* recursive_scan = resolved_node->GetAs<ResolvedRecursiveScan>();
    GOOGLESQL_RETURN_IF_ERROR(CheckAndPropagateAnnotationsForRecursiveScan(recursive_scan,
                                                                 error_node));
  }
  return absl::OkStatus();
}

absl::Status AnnotationPropagator::CheckAndPropagateAnnotationsForRecursiveScan(
    ResolvedRecursiveScan* recursive_scan, const ASTNode* error_node) {
  if (!analyzer_options_.language().LanguageFeatureEnabled(
          FEATURE_COLLATION_IN_WITH_RECURSIVE)) {
    // Disable collation propagation through ResolvedRecursiveScan.
    for (const ResolvedSetOperationItem* item :
         {recursive_scan->non_recursive_term(),
          recursive_scan->recursive_term()}) {
      // The recursive_term can be null since we try to propagate annotations
      // earlier after non_recursive_term is resolved.
      if (item == nullptr) {
        continue;
      }
      for (const ResolvedColumn& output_column : item->output_column_list()) {
        if (CollationAnnotation::ExistsIn(
                output_column.type_annotation_map())) {
          return MakeSqlErrorAt(error_node)
                 << "Collation is not supported in recursive queries";
        }
      }
    }
  }
  // Owns the pointers.
  std::vector<std::unique_ptr<AnnotationMap>> annotation_maps;
  std::vector<AnnotationMap*> annotation_map_ptrs;
  for (const ResolvedColumn& column : recursive_scan->column_list()) {
    // Insert place holder for proto and extended type. We don't propagate
    // annotations for them.
    if (column.type()->IsProto() || column.type()->IsExtendedType()) {
      annotation_maps.push_back(nullptr);
      annotation_map_ptrs.push_back(nullptr);
    } else {
      annotation_maps.push_back(AnnotationMap::Create(column.type()));
      annotation_map_ptrs.push_back(annotation_maps.back().get());
    }
  }

  // Check and propagate the annotations for recursive scan for every
  // AnnotationSpec supported by the resolver.
  for (AnnotationSpec* annotation_spec : annotation_specs_) {
    GOOGLESQL_RETURN_IF_ERROR(PropagateStatusWithErrorLocation(
        annotation_spec->CheckAndPropagateForRecursiveScan(*recursive_scan,
                                                           annotation_map_ptrs),
        error_node));
  }

  std::vector<ResolvedColumn> annotated_column_list;
  annotated_column_list.reserve(recursive_scan->column_list_size());
  for (int i = 0; i < recursive_scan->column_list_size(); i++) {
    const ResolvedColumn& original_column = recursive_scan->column_list(i);
    if (annotation_maps[i] == nullptr || annotation_maps[i]->Empty()) {
      annotated_column_list.push_back(original_column);
      continue;
    }

    GOOGLESQL_ASSIGN_OR_RETURN(
        const AnnotationMap* column_annotation_map,
        type_factory_.TakeOwnership(std::move(annotation_maps[i])));

    annotated_column_list.push_back(ResolvedColumn(
        original_column.column_id(), original_column.table_name_id(),
        original_column.name_id(),
        AnnotatedType(original_column.type(), column_annotation_map)));
  }
  recursive_scan->set_column_list(std::move(annotated_column_list));
  return absl::OkStatus();
}

}  // namespace googlesql

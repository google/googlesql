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

#include "googlesql/analyzer/substitute.h"

#include <algorithm>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "googlesql/base/logging.h"
#include "googlesql/analyzer/analyzer_impl.h"
#include "googlesql/analyzer/analyzer_output_mutator.h"
#include "googlesql/common/errors.h"
#include "googlesql/common/internal_analyzer_options.h"
#include "googlesql/public/analyzer_options.h"
#include "googlesql/public/analyzer_output.h"
#include "googlesql/public/catalog.h"
#include "googlesql/public/function.h"
#include "googlesql/public/function.pb.h"
#include "googlesql/public/function_signature.h"
#include "googlesql/public/multi_catalog.h"
#include "googlesql/public/options.pb.h"
#include "googlesql/public/simple_catalog.h"
#include "googlesql/public/types/annotation.h"
#include "googlesql/public/types/type.h"
#include "googlesql/public/types/type_factory.h"
#include "googlesql/resolved_ast/column_factory.h"
#include "googlesql/resolved_ast/resolved_ast.h"
#include "googlesql/resolved_ast/resolved_ast_deep_copy_visitor.h"
#include "googlesql/resolved_ast/resolved_ast_rewrite_visitor.h"
#include "googlesql/resolved_ast/resolved_column.h"
#include "googlesql/resolved_ast/resolved_node.h"
#include "googlesql/resolved_ast/rewrite_utils.h"
#include "absl/cleanup/cleanup.h"
#include "absl/container/flat_hash_map.h"
#include "absl/container/flat_hash_set.h"
#include "absl/status/status.h"
#include "googlesql/base/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/string_view.h"
#include "absl/strings/substitute.h"
#include "absl/types/span.h"
#include "googlesql/base/map_util.h"
#include "googlesql/base/ret_check.h"

namespace googlesql {

namespace {

// A constant that represents the context_id used to build function signatures
// for lambda functions used in AnalyzeSubstitute.
static const int kSubstitutionLambdaContextId = -1000;

// A ColumnRefLayer represents the columns, keyed by column id, referred to by
// lambdas within a correlation scope. These references end up getting added to
// the parameter list of the enclosing correlation boundary.
// These ColumnRef pointers point to ColumnRefs in parameter_list of lambdas,
// and they are valid during the AnalyzeSubstitute call.
using ColumnRefLayer = absl::flat_hash_map<int, const ResolvedColumnRef*>;

// A visitor that manages replacement of column refs and columns in a lambda
// body ResolvedAST node. It replaces column refs with the
// corresponding arguments from the substitution template, and remaps columns
// not present in 'column_map' with new column ids based on 'column_factory'.
// This is separate from the VariableReplacementInserter to avoid unintended
// interactions.
// TODO: Migrate to ResolvedASTRewriteVisitor.
class ColumnRefReplacer : public ResolvedASTDeepCopyVisitor {
 public:
  // 'column_ref_map' is a map of column IDs to the column that should replace
  // references to that column ID. The column IDs will be the IDs of the
  // lambda's args columns. The ResolvedColumns will be the corresponding args
  // to the named lambda function from the expression.
  explicit ColumnRefReplacer(
      const absl::flat_hash_map<int, const ResolvedColumnRef*>& column_ref_map,
      ColumnReplacementMap& column_map, ColumnFactory& column_factory)
      : lambda_column_ref_map_(column_ref_map),
        column_map_(column_map),
        column_factory_(column_factory) {}

  absl::StatusOr<ResolvedColumn> CopyResolvedColumn(
      const ResolvedColumn& column) override {
    if (!column_map_.contains(column)) {
      column_map_[column] = column_factory_.MakeCol(
          column.table_name(), column.name(), column.annotated_type());
    }
    return column_map_[column];
  }

  absl::Status VisitResolvedColumnRef(const ResolvedColumnRef* node) override;

 private:
  const absl::flat_hash_map<int, const ResolvedColumnRef*>&
      lambda_column_ref_map_;
  // Map from the column ID in the input ResolvedAST to the column allocated
  // from column_factory_.
  ColumnReplacementMap& column_map_;

  // All ResolvedColumns in the copied ResolvedAST will have new column ids
  // allocated by column_factory_.
  ColumnFactory& column_factory_;
};

absl::Status ColumnRefReplacer::VisitResolvedColumnRef(
    const ResolvedColumnRef* node) {
  const ResolvedColumn& column = node->column();
  auto it = lambda_column_ref_map_.find(column.column_id());
  if (it == lambda_column_ref_map_.end()) {
    return CopyVisitResolvedColumnRef(node);
  }

  // Map lambda argument columns to columns that they are representing.
  // If either node or target_column is correlated, the new column ref is
  // correlated.
  const ResolvedColumnRef* target_column_ref = it->second;
  const ResolvedColumn& target_column = target_column_ref->column();
  PushNodeToStack(MakeResolvedColumnRef(
      target_column.type(), target_column,
      node->is_correlated() || target_column_ref->is_correlated()));
  return absl::OkStatus();
}

// This function makes a deep copy of the ResolvedAST 'node' associated with a
// lambda body. All of the ResolvedColumns beneath 'node' are replaced with new
// columns with IDs allocated by 'column_factory' or directly remapped if such a
// mapping exists in 'column_map'. All of the ResolvedColumnReferences beneath
// 'node' will be replaced according to 'column_ref_map', which is a map
// of lambda argument column IDs to the column references they represent in
// the overall query.
absl::StatusOr<std::unique_ptr<ResolvedExpr>> ReplaceColumnRefsAndRemapColumns(
    const ResolvedExpr* node,
    absl::flat_hash_map<int, const ResolvedColumnRef*>& column_ref_map,
    ColumnReplacementMap& column_map, ColumnFactory& column_factory) {
  ColumnRefReplacer column_map_replacer(column_ref_map, column_map,
                                        column_factory);
  GOOGLESQL_RETURN_IF_ERROR(node->Accept(&column_map_replacer));
  return column_map_replacer.ConsumeRootNode<ResolvedExpr>();
}

class VariableReplacementInserter : public ResolvedASTRewriteVisitor {
 public:
  // 'referenced_columns' is inserted into the parameter list for the
  // outermost subquery.
  //
  // This rewrite visitor does that replacement work. We use
  // AnalyzerOptions::lookup_expression_callback_ for in-place ResolvedExpr
  // substitution based on column name lookup. We use in-place substitution for
  // 'lambdas' as they need to be evaluated at the location specified by
  // 'expression'.
  VariableReplacementInserter(
      const std::vector<std::unique_ptr<const ResolvedColumnRef>>&
          referenced_columns,
      const absl::flat_hash_map<std::string, const ResolvedInlineLambda*>&
          lambdas,
      ColumnFactory* column_factory);

 protected:
  absl::Status EnterCorrelationScope(
      absl::Span<const std::unique_ptr<const ResolvedColumnRef>> parameter_list)
      override {
    active_scope_stack_.emplace_back();
    return absl::OkStatus();
  }

  absl::Status ExitCorrelationScope(
      std::vector<std::unique_ptr<const ResolvedColumnRef>>& parameter_list)
      override {
    GOOGLESQL_RET_CHECK(!active_scope_stack_.empty());
    ColumnRefLayer exited_layer = std::move(active_scope_stack_.back());
    active_scope_stack_.pop_back();
    if (!active_scope_stack_.empty()) {
      // Propagate column refs from the exited scope to the enclosing scope so
      // enclosing correlation boundaries also capture them.
      ColumnRefLayer& enclosing_layer = active_scope_stack_.back();
      for (const auto& [column_id, column_ref] : exited_layer) {
        enclosing_layer.insert({column_id, column_ref});
      }
    }

    const bool is_outermost = active_scope_stack_.empty();
    if (is_outermost) {
      // Add column refs in projected 'variables' to outermost SubqueryExpr.
      for (const auto& ref : referenced_columns_) {
        GOOGLESQL_ASSIGN_OR_RETURN(std::unique_ptr<ResolvedColumnRef> copy,
                         ResolvedASTDeepCopyVisitor::Copy(ref.get()));
        parameter_list.push_back(std::move(copy));
      }
    }

    if (exited_layer.empty()) {
      return absl::OkStatus();
    }

    // Build a set of added column ids to avoid duplicates.
    absl::flat_hash_set<int> added_column_id_set;
    for (const auto& ref : parameter_list) {
      added_column_id_set.emplace(ref->column().column_id());
    }

    std::vector<std::unique_ptr<const ResolvedColumnRef>> lambda_refs;
    for (const auto& [column_id, column_ref] : exited_layer) {
      if (!added_column_id_set.insert(column_id).second) {
        continue;
      }

      GOOGLESQL_ASSIGN_OR_RETURN(std::unique_ptr<ResolvedColumnRef> copy,
                       ResolvedASTDeepCopyVisitor::Copy(column_ref));
      if (!is_outermost) {
        copy->set_is_correlated(true);
      }
      lambda_refs.push_back(std::move(copy));
    }

    // Sort lambda column references to ensure deterministic parameter list
    // ordering.
    SortUniqueColumnRefs(lambda_refs);
    for (auto& ref : lambda_refs) {
      parameter_list.push_back(std::move(ref));
    }
    return absl::OkStatus();
  }

  absl::StatusOr<std::unique_ptr<const ResolvedNode>>
  PostVisitResolvedFunctionCall(
      std::unique_ptr<const ResolvedFunctionCall> node) override;

 private:
  const std::vector<std::unique_ptr<const ResolvedColumnRef>>&
      referenced_columns_;
  const absl::flat_hash_map<std::string, const ResolvedInlineLambda*>& lambdas_;

  // Active correlation scopes currently being visited. Each layer records
  // external `ResolvedColumnRef`s from `lambdas_` inlined within that scope
  // (which are not yet present in the template's `parameter_list`) so they can
  // be appended to `parameter_list` on scope exit and propagated to enclosing
  // correlation boundaries without pulling in non-lambda template parameters.
  std::vector<ColumnRefLayer> active_scope_stack_;

  ColumnFactory* column_factory_;
};

// This object holds options, catalog and type_factory so the interior functions
// don't each have to take them as params.
class ExpressionSubstitutor {
 public:
  ExpressionSubstitutor(AnalyzerOptions options, Catalog& catalog,
                        ColumnFactory* column_factory,
                        TypeFactory& type_factory);

  absl::StatusOr<std::unique_ptr<ResolvedExpr>> Substitute(
      absl::string_view expression,
      const absl::flat_hash_map<std::string, const ResolvedExpr*>& variables,
      const absl::flat_hash_map<std::string, const ResolvedInlineLambda*>&
          lambdas,
      AnnotatedType target_type);

 private:
  // Sets up the catalog with injected lambda functions.
  absl::Status SetupLambdasCatalog(
      const absl::flat_hash_map<std::string, const ResolvedInlineLambda*>&
          lambdas);

  AnalyzerOptions options_;
  TypeFactory& type_factory_;

  // The following are used to setup a catalog with lambda functions.
  // They are not initialized when there is no lambda involved.
  std::unique_ptr<SimpleCatalog> lambdas_catalog_;
  std::unique_ptr<MultiCatalog> multi_catalog_with_lambdas_;

  // Points the catalog in for methods of this class.
  // Points to the input catalog if there are no lambdas or the lazily
  // initialized multi_catalog_with_lambdas_ if there is any lambda.
  Catalog* catalog_;

  ColumnFactory* column_factory_;
};

ExpressionSubstitutor::ExpressionSubstitutor(AnalyzerOptions options,
                                             Catalog& catalog,
                                             ColumnFactory* column_factory,
                                             TypeFactory& type_factory)
    : options_(std::move(options)),
      type_factory_(type_factory),
      catalog_(&catalog),
      column_factory_(column_factory) {
  options_.set_parameter_mode(ParameterMode::PARAMETER_NAMED);

  // We expect options_ to come from the outer analysis of the overall query.
  // It would not be unusual for the analyzer to have some parameters, but we
  // don't need them here, because this API disallows expressions with
  // parameters.
  options_.clear_positional_query_parameters();
  options_.clear_query_parameters();

  // Do not record location info. The SQL is generated so any location info
  // returned would be meaningless to the end user.
  options_.set_record_parse_locations(false);
}

// Lambdas are invoked by name in the 'expression' parameter of
// AnalyzeSubstitute. Since these lambdas are not built in functions, a catalog
// has to be setup that injects these lambdas as named functions before
// analyzing the input expression.
absl::Status ExpressionSubstitutor::SetupLambdasCatalog(
    const absl::flat_hash_map<std::string, const ResolvedInlineLambda*>&
        lambdas) {
  lambdas_catalog_ = std::make_unique<SimpleCatalog>("lambdas_catalog");
  for (const auto& [name, lambda] : lambdas) {
    // The function group is set to 'SubstitutionLambda' to differentiate it
    // as an injected lambda function.
    auto lambda_function = std::make_unique<Function>(
        /*name=*/name, /*group=*/"SubstitutionLambda", Function::SCALAR,
        FunctionOptions());

    // When the lambda body has a type annotation map, that type annotation map
    // needs to be conveyed to the fake function we're creating as a body
    // placeholder.
    FunctionSignatureOptions signature_options;

    // Always set the custom callback. We already did the propagation, and know
    // the annotation of the output. More importantly, we cannot always express
    // the correct templated relationships in the general case.
    signature_options.set_compute_result_annotations_callback(
        [map = lambda->body()->type_annotation_map()](
            const ResolvedFunctionCallBase& call,
            TypeFactory& type_factory) -> absl::StatusOr<const AnnotationMap*> {
          return map;
        });

    // We add a signature for the injected lambda function with the following
    // properties. The context_id is set to kSubstitutionLambdaContextId
    // in order to differentiate it as an injected lambda function. The result
    // type is set to the type of the lambda body expression.
    lambda_function->AddSignature(FunctionSignature(
        /*result_type=*/{lambda->body()->type()},
        /*arguments=*/
        {{SignatureArgumentKind::ARG_KIND_EXPR_ARBITRARY,
          FunctionArgumentType::REPEATED}},
        /*context_id=*/kSubstitutionLambdaContextId, signature_options));
    lambdas_catalog_->AddOwnedFunction(std::move(lambda_function));
  }

  GOOGLESQL_RETURN_IF_ERROR(MultiCatalog::Create(catalog_->FullName(),
                                       {lambdas_catalog_.get(), catalog_},
                                       &multi_catalog_with_lambdas_));
  // Point the catalog in use to the new catalog.
  catalog_ = multi_catalog_with_lambdas_.get();

  return absl::OkStatus();
}

absl::StatusOr<std::unique_ptr<ResolvedExpr>> ExpressionSubstitutor::Substitute(
    absl::string_view expression,
    const absl::flat_hash_map<std::string, const ResolvedExpr*>& variables,
    const absl::flat_hash_map<std::string, const ResolvedInlineLambda*>&
        lambdas,
    AnnotatedType target_type) {
  // Set up catalog with function signatures added for each named lambda.
  if (!lambdas.empty()) {
    GOOGLESQL_RETURN_IF_ERROR(SetupLambdasCatalog(lambdas));
  }

  // This select list introduces the aliases for the 'variables' that are in
  // turn used in 'expression' as columns.
  std::vector<std::string> select_list;
  select_list.reserve(variables.size());

  // Any referenced column from 'select_list' will need to be inserted into
  // the outermost subquery in the resulting expression, so that it can be
  // used in the project scan.
  std::vector<std::unique_ptr<const ResolvedColumnRef>> referenced_columns;

  for (const auto& var : variables) {
    if (options_.expression_columns().find(var.first) !=
        options_.expression_columns().end()) {
      return MakeSqlError()
             << "name must not appear in both "
             << "AnalyzerOptions.expression_columns and "
             << "AnalyzeSubstitute variable parameter: " << var.first;
    }

    GOOGLESQL_RETURN_IF_ERROR(CollectColumnRefs(*var.second, &referenced_columns));

    // We represent each variable as a column in the inner query.
    // When resolving path expression, we will first look up the variables map
    // to get corresponding resolved expr processed by rewriter, then perform a
    // deep copy on the expression while marking all free columns as correlated.
    select_list.push_back(var.first);
  }

  // During resolution, each of the column placeholders that we set up in
  // 'select_list' will be replaced by the associated argument expression.
  InternalAnalyzerOptions::SetLookupExpressionCallback(
      options_,
      [&](absl::string_view column_name,
          std::unique_ptr<const ResolvedExpr>& expr) -> absl::Status {
        const ResolvedExpr* const* replaced_expr =
            googlesql_base::FindOrNull(variables, column_name);
        if (replaced_expr != nullptr) {
          // CorrelateColumnRefs calls a deep copy visitor internally and marks
          // all columns that are non-local to `replaced_expr` as correlated.
          GOOGLESQL_ASSIGN_OR_RETURN(expr, CorrelateColumnRefs(**replaced_expr));
        }
        return absl::OkStatus();
      });

  // We want sorted/unique column refs because these are going to end up
  // populating a expression subquery parameter list which must not have
  // duplicates.
  SortUniqueColumnRefs(referenced_columns);

  // Sort <select_list> so that the AST we generate is stable.
  std::sort(select_list.begin(), select_list.end());
  // Produces:
  // ( SELECT <expression> FROM ( SELECT <joined_select_list> ) )
  // The inner select sees the aliases introduced in the select list. After
  // analysis, we will replace the positional parameters with the
  // corresponding ResolvedExprs from variables.
  std::string sql;
  if (select_list.empty()) {
    sql = absl::StrCat("( SELECT ", expression, " )");
  } else {
    sql = absl::StrCat("( SELECT ", expression, " FROM ( SELECT ",
                       absl::StrJoin(select_list, ", "), " ) )");
  }

  // Without setting prune_unused_columns, the columns generated by rewritten
  // lambda functions, e.g. `$array.element#x` and
  // `$array_offset.off#y` in <column_list> section does not belong to
  // Resolver::referenced_column_access_ and will be removed from table scan by
  // Resolver::PruneColumnLists at the end of expression analysis.
  absl::Cleanup pruning_cleaner = [&, prune_unused_columns =
                                          options_.prune_unused_columns()] {
    options_.set_prune_unused_columns(prune_unused_columns);
  };
  options_.set_prune_unused_columns(false);

  // When Substitute calls InternalAnalyzeExpression, the resolver returns a
  // subtree with references to externally defined columns. Such a subtree will
  // fail to validate.
  // AnalyzerOptions::validate_resolved_ast_ needs to be disabled regardless of
  // what the original value of this global flag is.
  bool validate_ast = InternalAnalyzerOptions::GetValidateResolvedAST(options_);
  absl::Cleanup validator_cleaner = [&] {
    InternalAnalyzerOptions::SetValidateResolvedAST(options_, validate_ast);
  };
  InternalAnalyzerOptions::SetValidateResolvedAST(options_, false);
  std::unique_ptr<AnalyzerOutput> output;

  GOOGLESQL_ASSIGN_OR_RETURN(
      TypeModifiers type_modifiers,
      TypeModifiers::MakeTypeModifiers(target_type.annotation_map));

  GOOGLESQL_RETURN_IF_ERROR(InternalAnalyzeExpression(sql, options_, catalog_,
                                            &type_factory_, target_type.type,
                                            std::move(type_modifiers), &output))
      << "while parsing substitution sql: " << sql;

  GOOGLESQL_VLOG(1) << "Initial ast: " << output->resolved_expr()->DebugString();

  std::unique_ptr<const ResolvedNode> output_node =
      AnalyzerOutputMutator(output).release_output_node();
  GOOGLESQL_RET_CHECK(output_node != nullptr);
  VariableReplacementInserter replacer(referenced_columns, lambdas,
                                       column_factory_);
  GOOGLESQL_ASSIGN_OR_RETURN(std::unique_ptr<const ResolvedExpr> rewritten_expr,
                   replacer.VisitAll<ResolvedExpr>(std::move(output_node)));
  return std::unique_ptr<ResolvedExpr>(
      const_cast<ResolvedExpr*>(rewritten_expr.release()));
}

VariableReplacementInserter::VariableReplacementInserter(
    const std::vector<std::unique_ptr<const ResolvedColumnRef>>&
        referenced_columns,
    const absl::flat_hash_map<std::string, const ResolvedInlineLambda*>&
        lambdas,
    ColumnFactory* column_factory)
    : referenced_columns_(referenced_columns),
      lambdas_(lambdas),
      column_factory_(column_factory) {}

absl::StatusOr<std::unique_ptr<const ResolvedNode>>
VariableReplacementInserter::PostVisitResolvedFunctionCall(
    std::unique_ptr<const ResolvedFunctionCall> node) {
  if (lambdas_.empty()) {
    return node;
  }
  // We use a function group name of "SubstitutionLambda" and a
  // fixed context_id to denote lambda functions present
  // in the substitution template that were added to the catalog.
  bool is_lambda_function =
      node->function()->signatures().size() == 1 &&
      node->function()->signatures()[0].context_id() ==
          kSubstitutionLambdaContextId &&
      node->function()->GetGroup() == "SubstitutionLambda";
  if (!is_lambda_function) {
    return node;
  }

  auto it = lambdas_.find(node->function()->Name());
  GOOGLESQL_RET_CHECK(it != lambdas_.end())
      << "No lambda named " << node->function()->Name() << " is found";
  const ResolvedInlineLambda* lambda = it->second;

  // Record lambda column refs for the enclosing correlation scope.
  // The recorded ColumnRefs will be put into parameter_list of the enclosing
  // correlation boundary.
  GOOGLESQL_RET_CHECK(!active_scope_stack_.empty()) << node->DebugString();
  ColumnRefLayer& ref_layer = active_scope_stack_.back();
  for (const auto& ref : lambda->parameter_list()) {
    ref_layer.emplace(ref->column().column_id(), ref.get());
  }

  GOOGLESQL_RET_CHECK_GE(node->argument_list_size(), lambda->argument_list_size());
  // Build map from lambda argument column to column reference in
  // the substitution SQL.
  absl::flat_hash_map<int, const ResolvedColumnRef*> lambda_columns_map;
  for (int i = 0; i < lambda->argument_list_size(); i++) {
    GOOGLESQL_RET_CHECK(node->argument_list(i)->Is<ResolvedColumnRef>())
        << absl::Substitute(
               "All lambda arguments must be ColumnRef, but got $0 for "
               "argument $1 of node $2",
               node->argument_list(i)->node_kind_string(), i,
               node->DebugString());
    const ResolvedColumnRef* substitution_column =
        node->argument_list(i)->GetAs<ResolvedColumnRef>();
    lambda_columns_map.emplace(lambda->argument_list(i).column_id(),
                               substitution_column);
  }

  // We want to make sure not to copy any correlated columns
  // external to the node, as that would result in an invalid reference.
  ColumnReplacementMap column_map;
  GOOGLESQL_ASSIGN_OR_RETURN(absl::flat_hash_set<ResolvedColumn> correlated_columns,
                   GetCorrelatedColumnSet(*lambda->body()));
  for (const ResolvedColumn& correlated_column : correlated_columns) {
    column_map.emplace(correlated_column, correlated_column);
  }

  // We also want to exclude copying of ResolvedColumns underlying the column
  // references associated with the lambda argument column from above.
  // By adding these to ColumnReplacementMap we can avoid modification.
  for (const auto& [_, column_ref] : lambda_columns_map) {
    column_map.emplace(column_ref->column(), column_ref->column());
  }

  return ReplaceColumnRefsAndRemapColumns(lambda->body(), lambda_columns_map,
                                          column_map, *column_factory_);
}

}  // namespace

absl::Status ExpectAnalyzeSubstituteSuccess(
    googlesql_base::StatusBuilder status_builder) {
  GOOGLESQL_RET_CHECK_OK(status_builder) << "Unexpected error in AnalyzeSubstitute()";
  return status_builder;
}

absl::StatusOr<std::unique_ptr<ResolvedExpr>> AnalyzeSubstitute(
    AnalyzerOptions options, Catalog& catalog, TypeFactory& type_factory,
    absl::string_view expression,
    const absl::flat_hash_map<std::string, const ResolvedExpr*>& variables,
    const absl::flat_hash_map<std::string, const ResolvedInlineLambda*>&
        lambdas,
    AnnotatedType target_type) {
  constexpr absl::string_view arenas_msg =
      "AnalyzeSubstitute: All arenas and the column sequence number must be "
      "set on the input options, and they must be the same arenas used to "
      "generate the variables and lambdas. Otherwise, the result of "
      "substitution will be subtly broken";
  GOOGLESQL_RET_CHECK(options.id_string_pool()) << arenas_msg;
  GOOGLESQL_RET_CHECK(options.arena()) << arenas_msg;
  GOOGLESQL_RET_CHECK(options.column_id_sequence_number()) << arenas_msg;

  ColumnFactory column_factory(0, options.id_string_pool().get(),
                               options.column_id_sequence_number());

  // Don't rewrite 'expression' when we analyze it.
  // We don't need to reset the rewriters here as 'option' is copied from
  // main Analyzer pass already. Substitutor is the end of the current pass.
  options.set_enabled_rewrites({});
  return ExpressionSubstitutor(std::move(options), catalog, &column_factory,
                               type_factory)
      .Substitute(expression, variables, lambdas, target_type);
}

}  // namespace googlesql

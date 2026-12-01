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

#include "googlesql/analyzer/rewriters/sql_function_inliner.h"

#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include "googlesql/common/errors.h"
#include "googlesql/common/sql_function_utils.h"
#include "googlesql/public/analyzer_options.h"
#include "googlesql/public/analyzer_output_properties.h"
#include "googlesql/public/catalog.h"
#include "googlesql/public/function.h"
#include "googlesql/public/function_signature.h"
#include "googlesql/public/rewriter_interface.h"
#include "googlesql/public/sql_tvf.h"
#include "googlesql/public/table_valued_function.h"
#include "googlesql/public/types/annotation.h"
#include "googlesql/public/types/type_factory.h"
#include "googlesql/public/value.h"
#include "googlesql/resolved_ast/column_factory.h"
#include "googlesql/resolved_ast/resolved_ast.h"
#include "googlesql/resolved_ast/resolved_ast_builder.h"
#include "googlesql/resolved_ast/resolved_ast_enums.pb.h"
#include "googlesql/resolved_ast/resolved_ast_helper.h"
#include "googlesql/resolved_ast/resolved_ast_rewrite_visitor.h"
#include "googlesql/resolved_ast/resolved_column.h"
#include "googlesql/resolved_ast/resolved_node.h"
#include "googlesql/resolved_ast/resolved_node_kind.pb.h"
#include "googlesql/resolved_ast/rewrite_utils.h"
#include "absl/base/no_destructor.h"
#include "absl/base/nullability.h"
#include "absl/container/flat_hash_map.h"
#include "absl/container/flat_hash_set.h"
#include "absl/status/status.h"
#include "googlesql/base/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/string_view.h"
#include "googlesql/base/ret_check.h"

namespace googlesql {
namespace {

// Maps argument names to non-owning replacement pointers across all three
// inliners (pointees must outlive ResolvedArgumentRefReplacer::Replace):
// - ResolvedComputedColumn*: bound argument column (UDF WITH binding or UDA
//   pre-aggregate projection) referenced via a ColumnRef
// - ResolvedExpr*: substituted scalar expression (UDA non-aggregate
//   literal/parameter/argument_ref, or TVF scalar subquery template)
// - ResolvedWithEntry*: TVF table argument CTE entry
// - ResolvedFunctionArgument*: function-typed parameter (inline lambda or
//   forwarded function reference)
using ArgReplacement =
    std::variant<const ResolvedComputedColumn*, const ResolvedExpr*,
                 const ResolvedWithEntry*, const ResolvedFunctionArgument*>;
using ArgNameToNodeMap =
    absl::flat_hash_map</*argument_name=*/std::string, ArgReplacement>;

// Returns true if `gen_arg` is a function-typed argument supported by inlining
// (an inline lambda or a forwarded FUNCTION parameter). Returns an internal
// error if `gen_arg` is a non-parameter function reference.
absl::StatusOr<bool> IsSupportedFunctionTypedArg(
    const ResolvedFunctionArgument& gen_arg) {
  if (gen_arg.inline_lambda() != nullptr) {
    return true;
  }
  if (gen_arg.function_ref() != nullptr) {
    const Function* fn = gen_arg.function_ref()->function();
    GOOGLESQL_RET_CHECK(fn != nullptr && fn->IsFunctionTypedParameter())
        << "Passing non-parameter function references as SQL function "
           "arguments is not supported by the inliner.";
    return true;
  }
  return false;
}

// Finalizes an inlined function or lambda call expression:
// 1. Wraps only `body` (not `with_bindings`) in IFERROR(..., NULL) for SAFE
//    error mode.
// 2. Packages any `with_bindings` around `body` in a ResolvedWithExpr.
// 3. Attaches the original call's type annotations to the outermost expression.
absl::StatusOr<std::unique_ptr<const ResolvedExpr>> BuildInlinedCallExpr(
    const ResolvedFunctionCallBuilder& call_builder,
    std::unique_ptr<const ResolvedExpr> body,
    std::vector<std::unique_ptr<const ResolvedComputedColumn>> with_bindings,
    FunctionCallBuilder* /*absl_nullable*/ fn_builder) {
  if (call_builder.error_mode() == ResolvedFunctionCall::SAFE_ERROR_MODE) {
    GOOGLESQL_RET_CHECK_NE(fn_builder, nullptr);
    GOOGLESQL_RETURN_IF_ERROR(fn_builder->CheckCatalogSupportsSafeMode(
        call_builder.function()->Name()));
    Value null_value = Value::Null(body->type());
    GOOGLESQL_ASSIGN_OR_RETURN(
        body,
        fn_builder->IfError(std::move(body), MakeResolvedLiteral(null_value)));
  }

  const AnnotationMap* annotation_map = call_builder.type_annotation_map();
  if (!with_bindings.empty()) {
    std::unique_ptr<ResolvedWithExpr> with_expr =
        MakeResolvedWithExpr(std::move(with_bindings), std::move(body));
    if (annotation_map != nullptr) {
      with_expr->set_type_annotation_map(annotation_map);
    }
    return with_expr;
  }
  if (annotation_map != nullptr) {
    const_cast<ResolvedExpr*>(body.get())
        ->set_type_annotation_map(annotation_map);
  }
  return body;
}

// Replaces scalar, relation, and function-typed parameter references inside a
// copied SQL UDF, TVF, or UDA body using `argument_map`, followed by outer
// column correlation fixup across nested scopes.
class ResolvedArgumentRefReplacer : public ResolvedASTRewriteVisitor {
 public:
  // Substitutes all parameter references from `argument_map` in `body` and
  // fixes up outer column correlation. `fn_builder` must be non-null when
  // `argument_map` can contain `ResolvedFunctionArgument*` entries (needed for
  // SAFE-mode lambda calls). If `referenced_fn_args` is non-null, inserts the
  // names of function-typed parameters referenced in `body`.
  template <typename T>
  static absl::StatusOr<std::unique_ptr<const std::remove_const_t<T>>> Replace(
      std::unique_ptr<T> body, const ArgNameToNodeMap& argument_map,
      ColumnFactory& column_factory,
      FunctionCallBuilder* /*absl_nullable*/ fn_builder = nullptr,
      absl::flat_hash_set<std::string>* /*absl_nullable*/ referenced_fn_args =
          nullptr) {
    using NodeT = std::remove_const_t<T>;
    ResolvedArgumentRefReplacer replacer(argument_map, column_factory,
                                         fn_builder);
    GOOGLESQL_ASSIGN_OR_RETURN(std::unique_ptr<const NodeT> replaced,
                     replacer.VisitAll<NodeT>(std::move(body)));
    if (referenced_fn_args != nullptr) {
      referenced_fn_args->insert(replacer.referenced_fn_args_.begin(),
                                 replacer.referenced_fn_args_.end());
    }
    return CorrelateOuterColumns(std::move(replaced),
                                 std::move(replacer.outer_columns_));
  }

 private:
  ResolvedArgumentRefReplacer(const ArgNameToNodeMap& argument_map,
                              ColumnFactory& column_factory,
                              FunctionCallBuilder* /*absl_nullable*/ fn_builder)
      : argument_map_(argument_map),
        column_factory_(column_factory),
        fn_builder_(fn_builder) {}

  // Initializes a ColumnReplacementMap that preserves a lambda's outer
  // parameter column IDs while allowing its own argument and internal columns
  // to be remapped to fresh IDs, and records those outer parameters for
  // correlation fixup.
  ColumnReplacementMap PreserveLambdaParameters(
      const ResolvedInlineLambda* /*absl_nullable*/ lambda) {
    ColumnReplacementMap column_map;
    if (lambda != nullptr) {
      for (const auto& param : lambda->parameter_list()) {
        column_map[param->column()] = param->column();
        outer_columns_[param->column()] |= param->is_correlated();
      }
    }
    return column_map;
  }

  absl::Status CheckNotInEmbeddedWith() const {
    if (with_entry_depth_ > 0) {
      return absl::UnimplementedError(
          "SQL defined functions that contain argument references inside "
          "embedded WITH clauses are not implemented.");
    }
    return absl::OkStatus();
  }

  // Looks up a function-typed parameter in `argument_map_`, rejects references
  // inside embedded WITH clauses, and records the parameter as referenced.
  // Returns nullptr if `function` is not a function-typed parameter of the
  // function currently being inlined.
  absl::StatusOr<const ResolvedFunctionArgument* /*absl_nullable*/>
  LookupAndRecordFunctionArg(const Function* /*absl_nullable*/ function) {
    if (function == nullptr || !function->IsFunctionTypedParameter()) {
      return nullptr;
    }
    auto it = argument_map_.find(function->Name());
    if (it == argument_map_.end()) {
      // May be a FUNCTION parameter of an enclosing function scope rather than
      // the function currently being inlined.
      return nullptr;
    }
    const auto* fn_arg =
        std::get_if<const ResolvedFunctionArgument*>(&it->second);
    GOOGLESQL_RET_CHECK(fn_arg != nullptr && *fn_arg != nullptr)
        << "Unexpected argument kind for function-typed parameter: "
        << function->Name();
    GOOGLESQL_RETURN_IF_ERROR(CheckNotInEmbeddedWith());
    referenced_fn_args_.insert(function->Name());
    return *fn_arg;
  }

  absl::Status PreVisitResolvedWithEntry(
      const ResolvedWithEntry& node) override {
    with_entry_depth_++;
    return absl::OkStatus();
  }

  absl::StatusOr<std::unique_ptr<const ResolvedNode>>
  PostVisitResolvedWithEntry(
      std::unique_ptr<const ResolvedWithEntry> node) override {
    with_entry_depth_--;
    return node;
  }

  absl::StatusOr<std::unique_ptr<const ResolvedNode>>
  PostVisitResolvedArgumentRef(
      std::unique_ptr<const ResolvedArgumentRef> node) override {
    // Function argument references will be ResolvedArgumentRef when a
    // function's body is resolved as part of the CREATE FUNCTION statement.
    return ReplaceScalarArgument(node->name());
  }

  absl::StatusOr<std::unique_ptr<const ResolvedNode>>
  PostVisitResolvedExpressionColumn(
      std::unique_ptr<const ResolvedExpressionColumn> node) override {
    // Function argument references will be ResolvedExpressionColumn when a
    // function's body is resolved using AnalyzeExpressionForAssignmentToType.
    return ReplaceScalarArgument(node->name());
  }

  // Central dispatch for scalar argument replacement.
  absl::StatusOr<std::unique_ptr<const ResolvedNode>> ReplaceScalarArgument(
      absl::string_view arg_name) {
    GOOGLESQL_RETURN_IF_ERROR(CheckNotInEmbeddedWith());

    auto it = argument_map_.find(arg_name);
    GOOGLESQL_RET_CHECK(it != argument_map_.end())
        << "Unresolved parameter reference without argument map: " << arg_name;
    if (const auto* computed_col =
            std::get_if<const ResolvedComputedColumn*>(&it->second);
        computed_col != nullptr) {
      // Used for UDF WITH bindings and UDA pre-aggregate projections: emit a
      // ColumnRef and track the column for outer correlation fixup.
      GOOGLESQL_RET_CHECK_NE(*computed_col, nullptr);
      const ResolvedColumn& col = (*computed_col)->column();
      outer_columns_.try_emplace(col, /*is_already_correlated=*/false);
      return MakeResolvedColumnRef(col, /*is_correlated=*/false);
    }
    const auto* expr = std::get_if<const ResolvedExpr*>(&it->second);
    GOOGLESQL_RET_CHECK(expr != nullptr && *expr != nullptr)
        << "Unexpected argument kind for parameter: " << arg_name;
    // Used for TVF scalar argument subquery templates and UDA NOT AGGREGATE
    // arguments. Identity-map free outer column references (e.g., Cast FORMAT
    // or AT TIME ZONE clauses) so CopyResolvedASTAndRemapColumns keeps their
    // IDs while assigning fresh IDs to internally defined columns (e.g., TVF
    // subquery scans), and record them for correlation fixup.
    GOOGLESQL_ASSIGN_OR_RETURN(absl::flat_hash_set<const ResolvedColumnRef*> free_refs,
                     CollectFreeColumnRefs(**expr));
    ColumnReplacementMap remap;
    for (const ResolvedColumnRef* ref : free_refs) {
      remap[ref->column()] = ref->column();
      outer_columns_[ref->column()] |= ref->is_correlated();
    }
    return CopyResolvedASTAndRemapColumns(**expr, column_factory_, remap);
  }

  // Replaces ResolvedRelationArgumentScan nodes for TVF table arguments with a
  // CTE scan referencing the argument's WITH entry.
  absl::StatusOr<std::unique_ptr<const ResolvedNode>>
  PostVisitResolvedRelationArgumentScan(
      std::unique_ptr<const ResolvedRelationArgumentScan> node) override {
    auto it = argument_map_.find(node->name());
    GOOGLESQL_RET_CHECK(it != argument_map_.end())
        << "Unresolved relation argument scan: " << node->name();
    const auto* with_entry = std::get_if<const ResolvedWithEntry*>(&it->second);
    GOOGLESQL_RET_CHECK(with_entry != nullptr && *with_entry != nullptr)
        << "Unexpected argument kind for relation argument scan: "
        << node->name();
    return MakeResolvedWithRefScan(node->column_list(),
                                   (*with_entry)->with_query_name());
  }

  // Replaces calls to function-typed parameters by either retargeting the call
  // to an outer function parameter or inlining the concrete lambda body.
  absl::StatusOr<std::unique_ptr<const ResolvedNode>>
  PostVisitResolvedFunctionCall(
      std::unique_ptr<const ResolvedFunctionCall> node) override {
    GOOGLESQL_ASSIGN_OR_RETURN(const ResolvedFunctionArgument* fn_arg,
                     LookupAndRecordFunctionArg(node->function()));
    if (fn_arg == nullptr) {
      return node;
    }
    const ResolvedInlineLambda* lambda = fn_arg->inline_lambda();
    if (lambda == nullptr) {
      // Forwarded FUNCTION parameter: retarget the call to the outer parameter.
      GOOGLESQL_RET_CHECK_NE(fn_arg->function_ref(), nullptr);
      return ToBuilder(std::move(node))
          .set_function(fn_arg->function_ref()->function())
          .Build();
    }

    GOOGLESQL_RET_CHECK_EQ(lambda->argument_list_size(), node->argument_list_size());
    ColumnReplacementMap column_map = PreserveLambdaParameters(lambda);
    auto call_builder = ToBuilder(std::move(node));
    std::vector<std::unique_ptr<const ResolvedExpr>> actual_args =
        call_builder.release_argument_list();

    std::vector<std::unique_ptr<const ResolvedComputedColumn>> with_bindings;
    with_bindings.reserve(lambda->argument_list_size());
    for (int i = 0; i < lambda->argument_list_size(); ++i) {
      GOOGLESQL_RET_CHECK_NE(actual_args[i], nullptr);
      ResolvedColumn arg_col = column_factory_.MakeCol(
          "$inlined_lambda", lambda->argument_list()[i].name(),
          actual_args[i]->annotated_type());
      column_map[lambda->argument_list()[i]] = arg_col;
      with_bindings.push_back(
          MakeResolvedComputedColumn(arg_col, std::move(actual_args[i])));
    }

    GOOGLESQL_ASSIGN_OR_RETURN(std::unique_ptr<ResolvedExpr> body,
                     CopyResolvedASTAndRemapColumns(
                         *lambda->body(), column_factory_, column_map));
    return BuildInlinedCallExpr(call_builder, std::move(body),
                                std::move(with_bindings), fn_builder_);
  }

  // Replaces function-typed parameter references passed as arguments to other
  // functions (e.g. array_transform(arr, FUNCTION f)).
  absl::StatusOr<std::unique_ptr<const ResolvedNode>>
  PostVisitResolvedFunctionArgument(
      std::unique_ptr<const ResolvedFunctionArgument> node) override {
    GOOGLESQL_ASSIGN_OR_RETURN(
        const ResolvedFunctionArgument* fn_arg,
        LookupAndRecordFunctionArg(node->function_ref() != nullptr
                                       ? node->function_ref()->function()
                                       : nullptr));
    if (fn_arg == nullptr) {
      return node;
    }

    // Remap lambda arguments and internal columns to ensure unique column IDs
    // across multiple forwardings of the same lambda while preserving outer
    // captured parameter column IDs.
    ColumnReplacementMap column_map =
        PreserveLambdaParameters(fn_arg->inline_lambda());
    return CopyResolvedASTAndRemapColumns(*fn_arg, column_factory_, column_map);
  }

  // Parameter name -> replacement map for the function currently being inlined.
  const ArgNameToNodeMap& argument_map_;
  ColumnFactory& column_factory_;
  FunctionCallBuilder* /*absl_nullable*/ fn_builder_;
  // Outer columns from bound scalar arguments or substituted inline lambda
  // captures. The bool is true when the column is already correlated in the
  // caller's scope (so top-level references stay correlated, rather than only
  // references inside nested subqueries or lambdas).
  absl::flat_hash_map<ResolvedColumn, /*is_already_correlated=*/bool>
      outer_columns_;
  // Names of function-typed parameters from `argument_map_` that were actually
  // referenced in the body; callers compare this count against the number of
  // passed function arguments to detect dropped lambdas whose captured
  // correlated parameters may need pruning.
  absl::flat_hash_set<std::string> referenced_fn_args_;
  // Tracks depth inside embedded WITH entries (CTEs). Argument references and
  // function-typed parameters inside a CTE are rejected because the substituted
  // expression or lambda may reference columns from outside the CTE, and CTE
  // subqueries cannot be correlated. WITH(...) expressions are not affected.
  // TODO: Relax this once correlated CTEs are supported.
  int with_entry_depth_ = 0;
};

// Helper function that checks to see if a ResolvedFunctionCall is a call to a
// function that may be inlined. If the function call is inlinable, returns the
// extracted SQL function body info; otherwise returns std::nullopt.
absl::StatusOr<std::optional<SqlFunctionBodyInfo>>
ExtractInlinableSqlFunctionBodyInfo(const ResolvedFunctionCall* call) {
  const Function* function = call->function();
  GOOGLESQL_RET_CHECK(function != nullptr);
  GOOGLESQL_ASSIGN_OR_RETURN(std::optional<SqlFunctionBodyInfo> body_info,
                   ExtractSqlFunctionBodyInfo(*call));
  if (!body_info.has_value()) {
    // Not a SQL-defined function; return early so hints on non-SQL functions
    // are not rejected below.
    return std::nullopt;
  }
  if (call->hint_list_size() > 0) {
    // Function inlining leaves no place to attach function call hints. It's not
    // clear that inlining a function call with hints is the right thing to do.
    return absl::UnimplementedError(
        absl::StrCat("Hinted calls to SQL defined function '", function->Name(),
                     "' are not supported."));
  }
  return body_info;
}

// A visitor that inlines scalar SQL UDFs by replacing each call with a
// ResolvedWithExpr binding scalar arguments once around the substituted callee
// body (wrapping the body in IFERROR for SAFE calls).
class SqlFunctionInlineVisitor : public ResolvedASTRewriteVisitor {
 public:
  SqlFunctionInlineVisitor(const AnalyzerOptions& analyzer_options,
                           Catalog& catalog, ColumnFactory& column_factory,
                           TypeFactory& type_factory,
                           CteQueryNameGenerator& cte_name_generator)
      : column_factory_(column_factory),
        fn_builder_(analyzer_options, catalog, type_factory),
        cte_name_generator_(cte_name_generator) {}

  // Returns true if any inlined call passed a function-typed argument that was
  // never referenced in the callee body, which can leave unused correlated
  // parameters in enclosing scopes.
  bool has_unreferenced_fn_arg() const { return has_unreferenced_fn_arg_; }

 private:
  absl::StatusOr<std::unique_ptr<const ResolvedNode>>
  PostVisitResolvedFunctionCall(
      std::unique_ptr<const ResolvedFunctionCall> node) override {
    GOOGLESQL_ASSIGN_OR_RETURN(std::optional<SqlFunctionBodyInfo> info,
                     ExtractInlinableSqlFunctionBodyInfo(node.get()));
    if (!info.has_value()) {
      return node;
    }
    GOOGLESQL_RET_CHECK_NE(info->body_expr, nullptr)
        << "No function expression supplied with resolved call to SQL "
        << "function " << node->DebugString();

    GOOGLESQL_ASSIGN_OR_RETURN(std::vector<std::string> arg_names,
                     GetSqlFunctionArgumentNames(node->function()));
    const bool use_generic = node->generic_argument_list_size() > 0;
    const int num_args = use_generic ? node->generic_argument_list_size()
                                     : node->argument_list_size();
    GOOGLESQL_RET_CHECK_EQ(num_args, arg_names.size());

    // The input function body is potentially owned by a catalog or some other
    // component. Copy the body so that its column ids are compatible with the
    // invoking query and the expression is locally owned.
    ColumnReplacementMap column_map;
    GOOGLESQL_ASSIGN_OR_RETURN(std::unique_ptr<ResolvedExpr> body_expr,
                     CopyResolvedASTAndRemapColumns(
                         *info->body_expr, column_factory_, column_map));

    // Disambiguate any CTEs defined locally within the callee's body to prevent
    // them from capturing outer CTE references when arguments or closures
    // (such as lambdas) are substituted into the callee.
    GOOGLESQL_RETURN_IF_ERROR(RemapCteNames(body_expr.get(), cte_name_generator_));

    auto call_builder = ToBuilder(std::move(node));
    // Nullary functions return without recursing into `body_expr` so nested
    // nullary calls peel one layer per outer rewriter pass (preserving
    // configured rewriter iteration limits). Non-nullary calls below recurse
    // immediately via VisitAll so nested calls inside substituted bodies and
    // lambdas are inlined within the same pass.
    if (arg_names.empty()) {
      return BuildInlinedCallExpr(call_builder, std::move(body_expr),
                                  /*with_bindings=*/{}, &fn_builder_);
    }

    // Package the call's arguments into `arg_map` for body substitution:
    // function-typed arguments go directly into `arg_map`, while scalar
    // arguments are bound into `with_expr_bindings` so each is evaluated once.
    std::vector<std::unique_ptr<const ResolvedExpr>> args =
        call_builder.release_argument_list();
    std::vector<std::unique_ptr<const ResolvedFunctionArgument>> generic_args =
        call_builder.release_generic_argument_list();

    ArgNameToNodeMap arg_map;
    int num_fn_args = 0;
    std::vector<std::unique_ptr<const ResolvedComputedColumn>>
        with_expr_bindings;
    with_expr_bindings.reserve(num_args);

    const std::string inlined_table_name =
        absl::StrCat("$inlined_", call_builder.function()->Name());
    for (int i = 0; i < num_args; ++i) {
      const std::string& arg_name = arg_names[i];
      std::unique_ptr<const ResolvedExpr> actual_arg;
      if (use_generic) {
        const ResolvedFunctionArgument* gen_arg = generic_args[i].get();
        GOOGLESQL_ASSIGN_OR_RETURN(bool is_fn_arg, IsSupportedFunctionTypedArg(*gen_arg));
        if (is_fn_arg) {
          arg_map[arg_name] = gen_arg;
          ++num_fn_args;
          continue;
        }
        actual_arg = ToBuilder(std::move(generic_args[i])).release_expr();
      } else {
        actual_arg = std::move(args[i]);
      }

      GOOGLESQL_RET_CHECK_NE(actual_arg, nullptr);
      ResolvedColumn arg_column = column_factory_.MakeCol(
          inlined_table_name, arg_name, actual_arg->annotated_type());
      with_expr_bindings.push_back(
          MakeResolvedComputedColumn(arg_column, std::move(actual_arg)));
      arg_map[arg_name] = with_expr_bindings.back().get();
    }

    // Rewrite the function body so that it references the columns in
    // with_expr_bindings rather than having ResolvedArgumentRefs, and
    // substitutes function-typed parameters.
    absl::flat_hash_set<std::string> referenced_fn_args;
    GOOGLESQL_ASSIGN_OR_RETURN(std::unique_ptr<const ResolvedExpr> inlined_body,
                     ResolvedArgumentRefReplacer::Replace(
                         std::move(body_expr), arg_map, column_factory_,
                         &fn_builder_, &referenced_fn_args));
    if (referenced_fn_args.size() < num_fn_args) {
      has_unreferenced_fn_arg_ = true;
    }

    // Inline nested function calls in the callee body. Arguments in
    // with_expr_bindings were already visited bottom-up in the caller scope.
    GOOGLESQL_ASSIGN_OR_RETURN(inlined_body,
                     VisitAll<ResolvedExpr>(std::move(inlined_body)));

    return BuildInlinedCallExpr(call_builder, std::move(inlined_body),
                                std::move(with_expr_bindings), &fn_builder_);
  }

  ColumnFactory& column_factory_;
  FunctionCallBuilder fn_builder_;
  CteQueryNameGenerator& cte_name_generator_;
  bool has_unreferenced_fn_arg_ = false;
};

// A visitor that replaces calls to SQL TVFs with the resolved function body:
//
// SELECT ... FROM MyTvf() AS t;
// ~~>
// SELECT ... FROM (tvf_query) AS t;
class SqlTableFunctionInlineVisitor : public ResolvedASTRewriteVisitor {
 public:
  explicit SqlTableFunctionInlineVisitor(ColumnFactory& column_factory)
      : column_factory_(column_factory) {}

 private:
  absl::StatusOr<std::unique_ptr<const ResolvedNode>> PostVisitResolvedTVFScan(
      std::unique_ptr<const ResolvedTVFScan> scan) override {
    const TableValuedFunction* tvf = scan->tvf();
    GOOGLESQL_RET_CHECK_NE(tvf, nullptr)
        << "Expected ResolvedTVFScan to have non-null function";
    if (!tvf->Is<SQLTableValuedFunctionInterface>()) {
      return scan;
    }
    if (scan->hint_list_size() > 0) {
      // Function inlining leaves no place to hang function call hints. Unlike
      // hinted scalar UDFs (which return UnimplementedError), hinted TVFs
      // silently skip inlining.
      return scan;
    }

    // Extract the TVF body query from either a concrete or templated TVF.
    const ResolvedScan* query = nullptr;
    if (tvf->Is<SQLTableValuedFunction>()) {
      query = tvf->GetAs<SQLTableValuedFunction>()->query();
    } else {
      GOOGLESQL_RET_CHECK(scan->signature()->Is<TemplatedSQLTVFSignature>());
      query = scan->signature()
                  ->GetAs<TemplatedSQLTVFSignature>()
                  ->resolved_templated_query()
                  ->query();
    }
    GOOGLESQL_RET_CHECK_NE(query, nullptr);

    // Copy the TVF body and remap its output columns to match `scan`, wrapping
    // in ResolvedExecuteAsRoleScan for SQL_SECURITY_DEFINER.
    // TODO: Decide what to do in the case of UNSPECIFIED, to be
    // consistent with VIEWs and the desired behavior.
    const bool is_security_definer =
        tvf->sql_security() ==
        ResolvedCreateStatementEnums::SQL_SECURITY_DEFINER;
    ColumnReplacementMap column_map;
    std::vector<ResolvedColumn> target_columns =
        is_security_definer
            ? CreateReplacementColumns(column_factory_, scan->column_list(),
                                       column_map)
            : scan->column_list();
    GOOGLESQL_ASSIGN_OR_RETURN(
        std::unique_ptr<const ResolvedScan> body_scan,
        ReplaceScanColumns(column_factory_, *query, scan->column_index_list(),
                           target_columns));
    if (is_security_definer) {
      GOOGLESQL_ASSIGN_OR_RETURN(body_scan,
                       CreateResolvedExecuteAsRoleScan(
                           column_factory_, column_map, std::move(body_scan),
                           /*original_inlined_view=*/nullptr, tvf));
    }

    if (scan->argument_list_size() == 0) {
      return body_scan;
    }

    const std::vector<std::string>& argument_names =
        tvf->GetAs<SQLTableValuedFunctionInterface>()->GetArgumentNames();
    GOOGLESQL_RET_CHECK_EQ(argument_names.size(), scan->argument_list_size());

    // The inlined TVF will become a subquery that contains one CTE query per
    // table argument and one CTE query that computes all scalar arguments with
    // as-if-once semantics.
    std::vector<std::unique_ptr<const ResolvedWithEntry>> with_entry_list;
    std::vector<std::unique_ptr<const ResolvedComputedColumn>> scalar_arg_exprs;
    std::vector<ResolvedColumn> scalar_arg_columns;
    // Unannotated copies of `scalar_arg_columns` used in scalar subquery
    // templates (see TODO below).
    std::vector<ResolvedColumn> template_columns;
    ArgNameToNodeMap arg_map;
    const std::string scan_name = absl::StrCat("$inlined_", tvf->Name());

    // Validate arguments (rejecting unsupported kinds and column references)
    // and partition them into table CTEs and shared scalar CTE columns.
    std::vector<std::unique_ptr<const ResolvedFunctionArgument>> arguments =
        ToBuilder(std::move(scan)).release_argument_list();
    for (int i = 0; i < arguments.size(); ++i) {
      const std::string& arg_name = argument_names[i];
      if (arguments[i]->scan() == nullptr && arguments[i]->expr() == nullptr) {
        return absl::UnimplementedError(
            absl::StrCat("TVF argument #", i + 1, " ('", arg_name,
                         "') is not an argument kind supported by inlining."));
      }
      std::vector<std::unique_ptr<const ResolvedColumnRef>> column_refs;
      GOOGLESQL_RETURN_IF_ERROR(CollectColumnRefs(*arguments[i], &column_refs));
      if (!column_refs.empty()) {
        return absl::UnimplementedError(absl::StrCat(
            "TVF arguments that reference columns are not supported. Arg #",
            i + 1, " ('", arg_name, "') references column '",
            column_refs[0]->column().name(), "'."));
      }

      auto arg_builder = ToBuilder(std::move(arguments[i]));
      if (arg_builder.scan() != nullptr) {
        // Wrap relation/table arguments in a WITH CTE entry.
        with_entry_list.emplace_back(
            MakeResolvedWithEntry(arg_name, arg_builder.release_scan()));
        arg_map[arg_name] = with_entry_list.back().get();
      } else {
        // Collect scalar argument expressions into a shared CTE row.
        std::unique_ptr<const ResolvedExpr> arg_expr =
            arg_builder.release_expr();
        ResolvedColumn arg_column = column_factory_.MakeCol(
            scan_name, arg_name, arg_expr->annotated_type());
        scalar_arg_exprs.push_back(
            MakeResolvedComputedColumn(arg_column, std::move(arg_expr)));
        scalar_arg_columns.push_back(arg_column);
        // TODO: Use arg_column.annotated_type() and propagate
        // type annotations on the scalar subquery expression.
        template_columns.emplace_back(arg_column.column_id(),
                                      arg_column.table_name_id(),
                                      arg_column.name_id(), arg_column.type());
      }
    }

    // Build a template scalar subquery `(SELECT col FROM scalars_cte_name)` for
    // each scalar argument; ResolvedArgumentRefReplacer copies and remaps its
    // columns to fresh IDs at each reference site in the TVF body.
    std::vector<std::unique_ptr<const ResolvedExpr>> scalar_arg_templates;
    if (!scalar_arg_exprs.empty()) {
      const std::string scalars_cte_name =
          absl::StrCat(scan_name, "_scalar_args");
      scalar_arg_templates.reserve(template_columns.size());
      for (const ResolvedColumn& col : template_columns) {
        scalar_arg_templates.push_back(MakeResolvedSubqueryExpr(
            col.type(), ResolvedSubqueryExpr::SCALAR,
            /*parameter_list=*/{}, /*in_expr=*/nullptr,
            MakeResolvedProjectScan(
                {col}, /*expr_list=*/{},
                MakeResolvedWithRefScan(template_columns, scalars_cte_name))));
        arg_map[col.name()] = scalar_arg_templates.back().get();
      }
      with_entry_list.emplace_back(MakeResolvedWithEntry(
          scalars_cte_name,
          MakeResolvedProjectScan(std::move(scalar_arg_columns),
                                  std::move(scalar_arg_exprs),
                                  MakeResolvedSingleRowScan())));
    }

    // Rewrite the function body so that scalar argument references are replaced
    // by scalar subqueries scanning the scalars_cte_name CTE and table argument
    // scans become CTE references.
    GOOGLESQL_ASSIGN_OR_RETURN(body_scan,
                     ResolvedArgumentRefReplacer::Replace(
                         std::move(body_scan), arg_map, column_factory_));

    GOOGLESQL_RET_CHECK(!with_entry_list.empty());
    std::vector<ResolvedColumn> columns = body_scan->column_list();
    return MakeResolvedWithScan(std::move(columns), std::move(with_entry_list),
                                std::move(body_scan), /*recursive=*/false);
  }

  ColumnFactory& column_factory_;
};

// Returns true if `call` (or any of its nested group-by aggregate functions)
// contains a nested SQL-defined function. Does not check `call` itself.
absl::StatusOr<bool> ContainsNestedSqlDefinedFunction(
    const ResolvedAggregateFunctionCall& call) {
  for (const auto& nested_agg : call.group_by_aggregate_list()) {
    GOOGLESQL_RET_CHECK(nested_agg->expr()->Is<ResolvedAggregateFunctionCall>());
    const auto* nested_agg_call =
        nested_agg->expr()->GetAs<ResolvedAggregateFunctionCall>();
    if (IsSqlDefined(nested_agg_call->function())) {
      return true;
    }
    GOOGLESQL_ASSIGN_OR_RETURN(bool contains_nested,
                     ContainsNestedSqlDefinedFunction(*nested_agg_call));
    if (contains_nested) {
      return true;
    }
  }
  return false;
}

// Checks if `call` is a SQL-defined aggregate function and returns its body
// metadata for inlining. Returns std::nullopt if neither `call` nor any
// nested aggregate is SQL-defined; returns an error if inlining is required
// but unsupported.
absl::StatusOr<std::optional<SqlFunctionBodyInfo>>
ExtractInlineableAggregateInfo(const ResolvedAggregateFunctionCall& call) {
  GOOGLESQL_ASSIGN_OR_RETURN(bool contains_nested,
                   ContainsNestedSqlDefinedFunction(call));
  if (contains_nested) {
    return MakeSqlErrorAtStart(call.GetParseLocationRangeOrNULL())
           << "SQL function inliner cannot inline aggregate function "
           << call.function()->SQLName() << " with nested UDA";
  }
  GOOGLESQL_ASSIGN_OR_RETURN(std::optional<SqlFunctionBodyInfo> info,
                   ExtractSqlFunctionBodyInfo(call));
  if (!info.has_value()) {
    return std::nullopt;
  }
  // TODO: Support SAFE mode calls using IFERROR.
  // TODO: Decide semantics for the remaining modifiers before
  // inlining.
  const std::pair<bool, absl::string_view> unsupported_modifiers[] = {
      {call.error_mode() == ResolvedFunctionCall::SAFE_ERROR_MODE,
       "SAFE mode modifier"},
      {call.distinct(), "DISTINCT modifier"},
      {call.limit() != nullptr, "LIMIT modifier"},
      {call.order_by_item_list_size() > 0, "ORDER BY modifier"},
      {call.having_modifier() != nullptr, "HAVING modifier"},
      {call.null_handling_modifier() ==
           ResolvedNonScalarFunctionCallBase::RESPECT_NULLS,
       "RESPECT NULLS modifier"},
      {call.null_handling_modifier() ==
           ResolvedNonScalarFunctionCallBase::IGNORE_NULLS,
       "IGNORE NULLS modifier"},
      {!call.group_by_list().empty(), "GROUP BY modifier"},
      {call.where_expr() != nullptr, "WHERE filter modifier"},
      {call.having_expr() != nullptr, "HAVING filter modifier"},
  };
  for (const auto& [is_present, modifier_name] : unsupported_modifiers) {
    if (is_present) {
      return MakeSqlErrorAtStart(call.GetParseLocationRangeOrNULL())
             << "SQL function inliner cannot inline aggregate function "
             << call.function()->SQLName() << " with " << modifier_name;
    }
  }
  GOOGLESQL_RET_CHECK_NE(info->body_expr, nullptr);
  GOOGLESQL_RET_CHECK_NE(info->aggregate_expression_list, nullptr);
  return info;
}

// A visitor that inlines SQL-defined aggregate functions (UDAs) by rewriting
// each enclosing ResolvedAggregateScan into an optional pre-aggregate
// ProjectScan (for per-row aggregate arguments), the AggregateScan with
// promoted internal aggregates, and a post-aggregate ProjectScan (for the
// UDA body expressions). Rejects SQL UDAs in aggregation-threshold and PIVOT
// scans.
class SqlAggregateFunctionInlineVisitor : public ResolvedASTRewriteVisitor {
 public:
  SqlAggregateFunctionInlineVisitor(const AnalyzerOptions& analyzer_options,
                                    Catalog& catalog,
                                    ColumnFactory& column_factory,
                                    TypeFactory& type_factory,
                                    CteQueryNameGenerator& cte_name_generator)
      : column_factory_(column_factory),
        fn_builder_(analyzer_options, catalog, type_factory),
        cte_name_generator_(cte_name_generator) {}

  // Returns true if any inlined call passed a function-typed argument that was
  // never referenced in the callee body, which can leave unused correlated
  // parameters in enclosing scopes.
  bool has_unreferenced_fn_arg() const { return has_unreferenced_fn_arg_; }

 private:
  // Inlines a single SQL-defined aggregate call by splitting its arguments
  // into pre-aggregate projections and non-aggregate arguments, promoting the
  // body's internal aggregates into `new_aggregates`/`new_aggr_col_list`, and
  // returning the post-aggregate computed column.
  absl::StatusOr<std::unique_ptr<const ResolvedComputedColumn>>
  InlineAggregateCall(
      const SqlFunctionBodyInfo& info,
      std::unique_ptr<const ResolvedComputedColumnBase> computed_aggr,
      std::vector<std::unique_ptr<const ResolvedComputedColumn>>&
          pre_aggregate_exprs,
      std::vector<std::unique_ptr<const ResolvedComputedColumnBase>>&
          new_aggregates,
      std::vector<ResolvedColumn>& new_aggr_col_list) {
    GOOGLESQL_RET_CHECK(info.body_expr != nullptr);
    GOOGLESQL_RET_CHECK(info.aggregate_expression_list != nullptr);
    GOOGLESQL_RET_CHECK(computed_aggr->Is<ResolvedComputedColumn>());
    GOOGLESQL_RET_CHECK(computed_aggr->expr() != nullptr &&
              computed_aggr->expr()->Is<ResolvedAggregateFunctionCall>());
    auto computed_builder = ToBuilder(
        GetAsResolvedNode<ResolvedComputedColumn>(std::move(computed_aggr)));
    auto aggr_builder =
        ToBuilder(GetAsResolvedNode<ResolvedAggregateFunctionCall>(
            computed_builder.release_expr()));

    // Calls with lambda or FUNCTION reference arguments store all arguments in
    // `generic_argument_list`. Keep both `generic_args` and `aggr_args` alive
    // until the body has been rewritten so borrowed `ArgNameToNodeMap`
    // pointers stay valid.
    std::vector<std::unique_ptr<const ResolvedFunctionArgument>> generic_args =
        aggr_builder.release_generic_argument_list();
    std::vector<std::unique_ptr<const ResolvedExpr>> aggr_args =
        aggr_builder.release_argument_list();
    const bool use_generic = !generic_args.empty();
    const size_t num_args =
        use_generic ? generic_args.size() : aggr_args.size();
    const FunctionSignature& signature = aggr_builder.signature();

    ArgNameToNodeMap aggregate_args;
    ArgNameToNodeMap non_aggregate_args;
    int num_fn_args = 0;

    GOOGLESQL_ASSIGN_OR_RETURN(std::vector<std::string> arg_names,
                     GetSqlFunctionArgumentNames(aggr_builder.function()));
    // This logic assumes no repeated args.
    GOOGLESQL_RET_CHECK_EQ(arg_names.size(), num_args);
    const std::string inlined_table_name =
        absl::StrCat("$inlined_", aggr_builder.function()->Name());
    for (size_t i = 0; i < num_args; ++i) {
      const std::string& arg_name = arg_names[i];
      if (use_generic) {
        const ResolvedFunctionArgument* gen_arg = generic_args[i].get();
        GOOGLESQL_ASSIGN_OR_RETURN(bool is_fn_arg, IsSupportedFunctionTypedArg(*gen_arg));
        if (is_fn_arg) {
          aggregate_args.emplace(arg_name, gen_arg);
          non_aggregate_args.emplace(arg_name, gen_arg);
          ++num_fn_args;
          continue;
        }
        GOOGLESQL_RET_CHECK_NE(gen_arg->expr(), nullptr)
            << "Unsupported generic argument to SQL aggregate function: "
            << gen_arg->DebugString();
      }
      if (signature.arguments()[i].options().is_not_aggregate()) {
        // If we ever extend non-aggregate args beyond these types, the
        // rewriter will need to change to accommodate as-if-evaluated-once
        // semantics. The ResolvedAST is not expressive enough for that right
        // now without introducing an artificial array construction above the
        // aggregation which some query optimizers would not remove. The
        // expressive power that is needed is a lateral join with a single row
        // table on the LHS.
        const ResolvedExpr* arg_expr =
            use_generic ? generic_args[i]->expr() : aggr_args[i].get();
        const ResolvedExpr* without_cast = arg_expr;
        // LINT.IfChange(non_aggregate_args_def)
        while (without_cast->node_kind() == RESOLVED_CAST) {
          without_cast = without_cast->GetAs<ResolvedCast>()->expr();
        }
        ResolvedNodeKind expr_kind = without_cast->node_kind();
        GOOGLESQL_RET_CHECK(expr_kind == RESOLVED_LITERAL ||
                  expr_kind == RESOLVED_PARAMETER ||
                  expr_kind == RESOLVED_ARGUMENT_REF);
        // LINT.ThenChange(../expr_resolver_helper.cc:non_aggregate_args_def)
        // Non-aggregate args can be used in both the post-aggregate expression
        // and the internal aggregate functions.
        non_aggregate_args.emplace(arg_name, arg_expr);
        aggregate_args.emplace(arg_name, arg_expr);
      } else {
        // Aggregate arguments are evaluated per input row in a pre-aggregate
        // ProjectScan.
        std::unique_ptr<const ResolvedExpr> arg_expr =
            use_generic ? ToBuilder(std::move(generic_args[i])).release_expr()
                        : std::move(aggr_args[i]);
        ResolvedColumn new_arg_column = column_factory_.MakeCol(
            inlined_table_name, arg_name, arg_expr->annotated_type());
        pre_aggregate_exprs.push_back(
            MakeResolvedComputedColumn(new_arg_column, std::move(arg_expr)));
        aggregate_args.emplace(arg_name, pre_aggregate_exprs.back().get());
      }
    }

    // SQL-defined aggregates have any aggregations internal to the function
    // body already factored out. Promote those aggregations into the rewritten
    // AggregateScan while sharing `body_column_map` so references to them in
    // the post-aggregate body automatically remap to the new column IDs.
    ColumnReplacementMap body_column_map;
    absl::flat_hash_set<std::string> referenced_fn_args;
    for (const auto& aggr_computed_col : *info.aggregate_expression_list) {
      GOOGLESQL_ASSIGN_OR_RETURN(
          auto new_aggr_computed_col,
          CopyResolvedASTAndRemapColumns(*aggr_computed_col, column_factory_,
                                         body_column_map));
      // Disambiguate CTEs defined in the UDA body only when function-typed
      // arguments are present, so non-lambda UDAs with recursive CTEs remain
      // unaffected.
      if (num_fn_args > 0) {
        GOOGLESQL_RETURN_IF_ERROR(
            RemapCteNames(new_aggr_computed_col.get(), cte_name_generator_));
      }
      GOOGLESQL_ASSIGN_OR_RETURN(
          std::unique_ptr<const ResolvedComputedColumnBase> replaced_aggr,
          ResolvedArgumentRefReplacer::Replace(
              std::move(new_aggr_computed_col), aggregate_args, column_factory_,
              &fn_builder_, &referenced_fn_args));
      new_aggr_col_list.push_back(replaced_aggr->column());
      new_aggregates.push_back(std::move(replaced_aggr));
    }

    GOOGLESQL_ASSIGN_OR_RETURN(std::unique_ptr<ResolvedExpr> post_aggregate_body,
                     CopyResolvedASTAndRemapColumns(
                         *info.body_expr, column_factory_, body_column_map));
    if (num_fn_args > 0) {
      GOOGLESQL_RETURN_IF_ERROR(
          RemapCteNames(post_aggregate_body.get(), cte_name_generator_));
    }
    GOOGLESQL_ASSIGN_OR_RETURN(auto post_aggregate_expr,
                     ResolvedArgumentRefReplacer::Replace(
                         std::move(post_aggregate_body), non_aggregate_args,
                         column_factory_, &fn_builder_, &referenced_fn_args));
    if (referenced_fn_args.size() < num_fn_args) {
      has_unreferenced_fn_arg_ = true;
    }
    return MakeResolvedComputedColumn(computed_builder.column(),
                                      std::move(post_aggregate_expr));
  }

  absl::StatusOr<std::unique_ptr<const ResolvedNode>>
  PostVisitResolvedAggregateScan(
      std::unique_ptr<const ResolvedAggregateScan> node) override {
    std::vector<std::optional<SqlFunctionBodyInfo>> inline_infos;
    inline_infos.reserve(node->aggregate_list_size());
    bool has_inlinable = false;
    for (const auto& column : node->aggregate_list()) {
      GOOGLESQL_RET_CHECK(column->Is<ResolvedComputedColumnImpl>());
      GOOGLESQL_RET_CHECK(column->expr()->Is<ResolvedAggregateFunctionCall>());
      GOOGLESQL_ASSIGN_OR_RETURN(
          std::optional<SqlFunctionBodyInfo> info,
          ExtractInlineableAggregateInfo(
              *column->expr()->GetAs<ResolvedAggregateFunctionCall>()));
      has_inlinable |= info.has_value();
      inline_infos.push_back(std::move(info));
    }
    if (!has_inlinable) {
      return node;
    }

    auto aggr_builder = ToBuilder(std::move(node));
    // The post-aggregation ProjectScan preserves the input AggregateScan's
    // output column list; the rewritten AggregateScan replaces inlined UDA
    // output columns with their promoted internal aggregate columns.
    std::vector<ResolvedColumn> post_aggregate_column_list =
        aggr_builder.column_list();
    std::unique_ptr<const ResolvedScan> input_scan =
        aggr_builder.release_input_scan();
    std::vector<std::unique_ptr<const ResolvedComputedColumnBase>>
        old_aggregates = aggr_builder.release_aggregate_list();

    std::vector<std::unique_ptr<const ResolvedComputedColumn>>
        pre_aggregate_exprs;
    std::vector<std::unique_ptr<const ResolvedComputedColumnBase>>
        new_aggregates;
    std::vector<ResolvedColumn> new_aggr_col_list;
    std::vector<std::unique_ptr<const ResolvedComputedColumn>>
        post_aggregate_exprs;
    absl::flat_hash_set<ResolvedColumn> inlined_aggr_cols;

    for (int i = 0; i < old_aggregates.size(); ++i) {
      if (!inline_infos[i].has_value()) {
        new_aggregates.push_back(std::move(old_aggregates[i]));
        continue;
      }
      inlined_aggr_cols.insert(old_aggregates[i]->column());
      GOOGLESQL_ASSIGN_OR_RETURN(
          std::unique_ptr<const ResolvedComputedColumn> post_aggr,
          InlineAggregateCall(*inline_infos[i], std::move(old_aggregates[i]),
                              pre_aggregate_exprs, new_aggregates,
                              new_aggr_col_list));
      post_aggregate_exprs.push_back(std::move(post_aggr));
    }

    for (const ResolvedColumn& col : post_aggregate_column_list) {
      if (!inlined_aggr_cols.contains(col)) {
        new_aggr_col_list.push_back(col);
      }
    }

    if (!pre_aggregate_exprs.empty()) {
      std::vector<ResolvedColumn> pre_aggregate_cols =
          input_scan->column_list();
      for (const auto& expr : pre_aggregate_exprs) {
        pre_aggregate_cols.push_back(expr->column());
      }
      input_scan = MakeResolvedProjectScan(std::move(pre_aggregate_cols),
                                           std::move(pre_aggregate_exprs),
                                           std::move(input_scan));
    }

    return ResolvedProjectScanBuilder()
        .set_input_scan(std::move(aggr_builder)
                            .set_input_scan(std::move(input_scan))
                            .set_aggregate_list(std::move(new_aggregates))
                            .set_column_list(std::move(new_aggr_col_list)))
        .set_expr_list(std::move(post_aggregate_exprs))
        .set_column_list(std::move(post_aggregate_column_list))
        .Build();
  }

  absl::StatusOr<std::unique_ptr<const ResolvedNode>>
  PostVisitResolvedAggregationThresholdAggregateScan(
      std::unique_ptr<const ResolvedAggregationThresholdAggregateScan> node)
      override {
    for (const auto& computed_column : node->aggregate_list()) {
      GOOGLESQL_RET_CHECK(computed_column->Is<ResolvedComputedColumnImpl>());
      const ResolvedExpr* expr = computed_column->expr();
      if (expr->Is<ResolvedAggregateFunctionCall>() &&
          IsSqlDefined(
              expr->GetAs<ResolvedAggregateFunctionCall>()->function())) {
        return MakeSqlErrorAtStart(expr->GetParseLocationRangeOrNULL())
               << "Aggregation threshold is not supported with user defined "
                  "aggregate function";
      }
    }
    return node;
  }

  absl::StatusOr<std::unique_ptr<const ResolvedNode>>
  PostVisitResolvedPivotScan(
      std::unique_ptr<const ResolvedPivotScan> node) override {
    for (const auto& expr : node->pivot_expr_list()) {
      GOOGLESQL_RET_CHECK(expr->Is<ResolvedAggregateFunctionCall>());
      // Use ExtractInlineableAggregateInfo (rather than IsSqlDefined) so
      // nested-UDA and unsupported-modifier errors surface before the generic
      // PIVOT error.
      GOOGLESQL_ASSIGN_OR_RETURN(std::optional<SqlFunctionBodyInfo> info,
                       ExtractInlineableAggregateInfo(
                           *expr->GetAs<ResolvedAggregateFunctionCall>()));
      if (info.has_value()) {
        return absl::InvalidArgumentError(
            "SQL-defined aggregate functions are not supported in PIVOT");
      }
    }
    return node;
  }

  ColumnFactory& column_factory_;
  FunctionCallBuilder fn_builder_;
  CteQueryNameGenerator& cte_name_generator_;
  bool has_unreferenced_fn_arg_ = false;
};

// Rewriter wrapper shared by the scalar UDF and aggregate UDA inlining
// visitors.
template <typename VisitorT>
class SqlInlinerRewriter : public Rewriter {
 public:
  explicit SqlInlinerRewriter(absl::string_view name) : name_(name) {}

  absl::StatusOr<std::unique_ptr<const ResolvedNode>> Rewrite(
      const AnalyzerOptions& options, std::unique_ptr<const ResolvedNode> input,
      Catalog& catalog, TypeFactory& type_factory,
      AnalyzerOutputProperties& output_properties) const override {
    GOOGLESQL_RET_CHECK(options.column_id_sequence_number() != nullptr);
    ColumnFactory column_factory(0, options.id_string_pool().get(),
                                 options.column_id_sequence_number());
    // Seed with every CTE name in the statement so that inlined CTE names do
    // not collide with existing ones.
    CteQueryNameGenerator cte_name_generator;
    GOOGLESQL_RETURN_IF_ERROR(input->Accept(&cte_name_generator));
    VisitorT rewriter(options, catalog, column_factory, type_factory,
                      cte_name_generator);
    GOOGLESQL_ASSIGN_OR_RETURN(std::unique_ptr<const ResolvedNode> result,
                     rewriter.VisitAll(std::move(input)));
    // Dropping an unreferenced function-typed parameter can leave correlated
    // columns captured by its lambda unused in enclosing parameter lists.
    if (rewriter.has_unreferenced_fn_arg()) {
      GOOGLESQL_ASSIGN_OR_RETURN(result,
                       PruneUnusedCorrelatedParameters(std::move(result)));
    }
    return result;
  }

  std::string Name() const override { return name_; }

 private:
  std::string name_;
};

class SqlTvfInliner : public Rewriter {
 public:
  absl::StatusOr<std::unique_ptr<const ResolvedNode>> Rewrite(
      const AnalyzerOptions& options, std::unique_ptr<const ResolvedNode> input,
      Catalog& catalog, TypeFactory& type_factory,
      AnalyzerOutputProperties& output_properties) const override {
    GOOGLESQL_RET_CHECK(options.column_id_sequence_number() != nullptr);
    ColumnFactory column_factory(0, options.id_string_pool().get(),
                                 options.column_id_sequence_number());
    return SqlTableFunctionInlineVisitor(column_factory)
        .VisitAll(std::move(input));
  }

  std::string Name() const override { return "SqlTvfInliner"; }
};

}  // namespace

const Rewriter* GetSqlFunctionInliner() {
  static const absl::NoDestructor<SqlInlinerRewriter<SqlFunctionInlineVisitor>>
      kRewriter("SqlFunctionInliner");
  return kRewriter.get();
}

const Rewriter* GetSqlTvfInliner() {
  static const absl::NoDestructor<SqlTvfInliner> kRewriter;
  return kRewriter.get();
}

const Rewriter* GetSqlAggregateInliner() {
  static const absl::NoDestructor<
      SqlInlinerRewriter<SqlAggregateFunctionInlineVisitor>>
      kRewriter("SqlUdaInliner");
  return kRewriter.get();
}

}  // namespace googlesql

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

#ifndef GOOGLESQL_RESOLVED_AST_VALIDATOR_H_
#define GOOGLESQL_RESOLVED_AST_VALIDATOR_H_

#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "googlesql/public/analyzer_options.h"
#include "googlesql/public/catalog.h"
#include "googlesql/public/function_signature.h"
#include "googlesql/public/language_options.h"
#include "googlesql/public/options.pb.h"
#include "googlesql/public/property_graph.h"
#include "googlesql/public/table_valued_function.h"
#include "googlesql/public/templated_sql_function.h"
#include "googlesql/public/types/annotation.h"
#include "googlesql/public/types/type.h"
#include "googlesql/public/with_modifier_mode.h"
#include "googlesql/resolved_ast/resolved_ast.h"
#include "googlesql/resolved_ast/resolved_ast_enums.pb.h"
#include "googlesql/resolved_ast/resolved_column.h"
#include "googlesql/resolved_ast/resolved_node.h"
#include "googlesql/base/case.h"
#include "gtest/gtest_prod.h"
#include "absl/container/flat_hash_map.h"
#include "absl/container/flat_hash_set.h"
#include "absl/flags/declare.h"
#include "absl/flags/flag.h"
#include "googlesql/base/check.h"
#include "absl/status/status.h"
#include "absl/strings/string_view.h"
#include "absl/types/span.h"
#include "google/protobuf/descriptor.h"
#include "googlesql/base/status.h"
#include "googlesql/base/status_builder.h"

// Default for ValidatorOptions::validate_column_visibility.
ABSL_DECLARE_FLAG(bool, googlesql_validate_resolved_ast_column_visibility);

namespace googlesql {

class RowType;

// Options to disable certain validations. Options are used to retroactively
// add validations of invariants even if some client code still needs to be
// cleaned up. A non-default ValidatorOptions in client code signals a cleanup
// is needed to resolve broken invariants.
struct ValidatorOptions {
  // When set to false disables checking that all parameter columns of a
  // ResolvedSubquery are referenced somewhere in that subquery.
  bool validate_no_unreferenced_subquery_params = true;

  // This specifies the set of allowed hints and options, their expected
  // types, and whether to give errors on unrecognized names.
  // See the class definition for details. Currently only anonymization options
  // are checked.
  // TODO: Add validation for non anonymization options and hints.
  AllowedHintsAndOptions allowed_hints_and_options;

  // If true, also check that every column reference is visible where it
  // occurs, using the column visibility annotations in gen_resolved_ast.py
  // (see "ResolvedColumn visibility" there). This runs a generated
  // ColumnVisibilityChecker on each statement or standalone expression, before
  // the hand-written validation.
  bool validate_column_visibility =
      absl::GetFlag(FLAGS_googlesql_validate_resolved_ast_column_visibility);
};

// Used to validate generated Resolved AST structures.
//  * verifies that any column reference  within the resolved tree should be
//    either from the column_list of one of the child nodes of the parent scan
//    or columns added in this node.
class Validator {
 public:
  Validator();
  explicit Validator(const LanguageOptions& language_options,
                     ValidatorOptions validator_options = {});
  Validator(const Validator&) = delete;
  Validator& operator=(const Validator&) = delete;
  ~Validator();

  absl::Status ValidateResolvedStatement(const ResolvedStatement* statement);

  absl::Status ValidateStandaloneResolvedExpr(const ResolvedExpr* expr);

 private:
  FRIEND_TEST(ValidatorTest, InvalidDynamicGraphGetElementProperty);
  FRIEND_TEST(ValidatorTest, CaseInsensitiveDynamicGraphGetElementProperty);

  // Which ArgumentKinds are allowed in the current expression.
  // Set using scoped VarSetters for field `allowed_argument_kinds_`.
  typedef absl::flat_hash_set<ResolvedArgumentDefEnums::ArgumentKind>
      ArgumentKindSet;

  // Validate a statement.
  // `in_multi_stmt` indicates this is a sub-statement inside a
  // ResolvedMultiStmt.
  absl::Status ValidateResolvedStatement(const ResolvedStatement* statement,
                                         bool in_multi_stmt);

  // Called at the end of each entry point, ValidateResolvedStatement() and
  // ValidateStandaloneExpr().
  // `in_multi_stmt` indicates this is being called for a sub-statement inside a
  // ResolvedMultiStmt, where some partial state should remain.
  absl::Status ValidateFinalState(bool in_multi_stmt = false);

  // Statements.
  absl::Status ValidateResolvedStatementInternal(
      const ResolvedStatement* statement);
  absl::Status ValidateResolvedQueryStmt(const ResolvedQueryStmt* query);
  absl::Status ValidateResolvedTerminalQueryStmt(
      const ResolvedTerminalQueryStmt* stmt);
  absl::Status ValidateResolvedGeneralizedQueryStmt(
      const ResolvedGeneralizedQueryStmt* query);
  absl::Status ValidateResolvedGeneralizedQuerySubpipeline(
      const ResolvedGeneralizedQuerySubpipeline* subpipeline,
      const ResolvedScan* input_scan);
  absl::Status ValidateResolvedMultiStmt(const ResolvedMultiStmt* multi);
  absl::Status ValidateCreateWithEntryStmt(
      const ResolvedCreateWithEntryStmt* stmt);
  absl::Status ValidateResolvedCreateDatabaseStmt(
      const ResolvedCreateDatabaseStmt* stmt);
  absl::Status ValidateResolvedIndexStmt(const ResolvedCreateIndexStmt* stmt);
  absl::Status ValidateResolvedCreateModelStmt(
      const ResolvedCreateModelStmt* stmt);
  absl::Status ValidateResolvedCreateSnapshotTableStmt(
      const ResolvedCreateSnapshotTableStmt* stmt);
  absl::Status ValidateResolvedCreateTableStmt(
      const ResolvedCreateTableStmt* stmt);
  absl::Status ValidateResolvedCloneDataSource(const ResolvedScan* source,
                                               const Table* target = nullptr);
  absl::Status ValidateSingleCloneDataSource(const ResolvedScan* source,
                                             const Table* target);
  absl::Status ValidateResolvedGeneratedColumnInfo(
      const ResolvedColumnDefinition* column_definition);

  // When <skip_check_type_match> is true, skip checking that the identity
  // column attribute types match the column type. This is used when validating
  // ALTER COLUMN IF EXIST column SET GENERATED.
  absl::Status ValidateResolvedIdentityColumnInfo(
      const Type* column_type,
      const ResolvedIdentityColumnInfo* identity_column_info,
      bool skip_check_type_match = false);
  absl::Status ValidateResolvedCreateTableAsSelectStmtBase(
      const ResolvedCreateTableAsSelectStmtBase* stmt);
  absl::Status ValidateResolvedCreateTableAsSelectStmt(
      const ResolvedCreateTableAsSelectStmt* stmt);
  absl::Status ValidateResolvedCreateViewBase(
      const ResolvedCreateViewBase* stmt);
  absl::Status ValidateResolvedCreateViewStmt(
      const ResolvedCreateViewStmt* stmt);
  absl::Status ValidateResolvedCreateLiveTableStmt(
      const ResolvedCreateLiveTableStmt* stmt);
  absl::Status ValidateResolvedCreateLiveTableAsSelectStmt(
      const ResolvedCreateLiveTableAsSelectStmt* stmt);
  absl::Status ValidateResolvedCreateMaterializedViewStmt(
      const ResolvedCreateMaterializedViewStmt* stmt);
  absl::Status ValidateResolvedCreateApproxViewStmt(
      const ResolvedCreateApproxViewStmt* stmt);
  absl::Status ValidateResolvedCreateExternalTableStmt(
      const ResolvedCreateExternalTableStmt* stmt);
  absl::Status ValidateResolvedCreatePrivilegeRestrictionStmt(
      const ResolvedCreatePrivilegeRestrictionStmt* stmt);
  absl::Status ValidateResolvedCreateRowAccessPolicyStmt(
      const ResolvedCreateRowAccessPolicyStmt* stmt);
  absl::Status ValidateResolvedCreateDataPolicyStmt(
      const ResolvedCreateDataPolicyStmt* stmt);
  absl::Status ValidateResolvedCreateConnectionStmt(
      const ResolvedCreateConnectionStmt* stmt);
  absl::Status ValidateResolvedCreateConstantStmt(
      const ResolvedCreateConstantStmt* stmt);
  absl::Status ValidateResolvedCreateFunctionStmt(
      const ResolvedCreateFunctionStmt* stmt);
  absl::Status ValidateResolvedCreateTableFunctionStmt(
      const ResolvedCreateTableFunctionStmt* stmt);
  absl::Status ValidateResolvedCreateProcedureStmt(
      const ResolvedCreateProcedureStmt* stmt);
  absl::Status ValidateResolvedCreateEntityStmt(
      const ResolvedCreateEntityStmt* stmt);
  absl::Status ValidateResolvedAlterEntityStmt(
      const ResolvedAlterEntityStmt* stmt);
  absl::Status ValidateResolvedCloneDataStmt(const ResolvedCloneDataStmt* stmt);
  absl::Status ValidateResolvedExportDataStmt(
      const ResolvedExportDataStmt* stmt);
  absl::Status ValidateResolvedExportModelStmt(
      const ResolvedExportModelStmt* stmt);
  absl::Status ValidateResolvedExportMetadataStmt(
      const ResolvedExportMetadataStmt* stmt);
  absl::Status ValidateResolvedCallStmt(const ResolvedCallStmt* stmt);
  absl::Status ValidateResolvedDefineTableStmt(
      const ResolvedDefineTableStmt* stmt);
  absl::Status ValidateResolvedDescribeStmt(const ResolvedDescribeStmt* stmt);
  absl::Status ValidateResolvedShowStmt(const ResolvedShowStmt* stmt);
  absl::Status ValidateResolvedBeginStmt(const ResolvedBeginStmt* stmt);
  absl::Status ValidateResolvedSetTransactionStmt(
      const ResolvedSetTransactionStmt* stmt);
  absl::Status ValidateResolvedCommitStmt(const ResolvedCommitStmt* stmt);
  absl::Status ValidateResolvedRollbackStmt(const ResolvedRollbackStmt* stmt);
  absl::Status ValidateResolvedStartBatchStmt(
      const ResolvedStartBatchStmt* stmt);
  absl::Status ValidateResolvedRunBatchStmt(const ResolvedRunBatchStmt* stmt);
  absl::Status ValidateResolvedAbortBatchStmt(
      const ResolvedAbortBatchStmt* stmt);
  absl::Status ValidateResolvedUndropStmt(const ResolvedUndropStmt* stmt);
  absl::Status ValidateResolvedDropStmt(const ResolvedDropStmt* stmt);
  absl::Status ValidateResolvedDropMaterializedViewStmt(
      const ResolvedDropMaterializedViewStmt* stmt);
  absl::Status ValidateResolvedDropFunctionStmt(
      const ResolvedDropFunctionStmt* stmt);
  absl::Status ValidateResolvedDropTableFunctionStmt(
      const ResolvedDropTableFunctionStmt* stmt);
  absl::Status ValidateResolvedDropPrivilegeRestrictionStmt(
      const ResolvedDropPrivilegeRestrictionStmt* stmt);
  absl::Status ValidateResolvedDropRowAccessPolicyStmt(
      const ResolvedDropRowAccessPolicyStmt* stmt);
  absl::Status ValidateResolvedDropSnapshotTableStmt(
      const ResolvedDropSnapshotTableStmt* stmt);
  absl::Status ValidateResolvedDropIndexStmt(const ResolvedDropIndexStmt* stmt);
  absl::Status ValidateResolvedGrantStmt(const ResolvedGrantStmt* stmt);
  absl::Status ValidateResolvedRevokeStmt(const ResolvedRevokeStmt* stmt);
  absl::Status ValidateResolvedAlterPrivilegeRestrictionStmt(
      const ResolvedAlterPrivilegeRestrictionStmt* stmt);
  absl::Status ValidateResolvedAlterRowAccessPolicyStmt(
      const ResolvedAlterRowAccessPolicyStmt* stmt);
  absl::Status ValidateResolvedAlterAllRowAccessPoliciesStmt(
      const ResolvedAlterAllRowAccessPoliciesStmt* stmt);
  absl::Status ValidateResolvedAlterTableSetOptionsStmt(
      const ResolvedAlterTableSetOptionsStmt* stmt);
  absl::Status ValidateResolvedAlterIndexStmt(
      const ResolvedAlterIndexStmt* stmt);
  absl::Status ValidateResolvedRenameStmt(const ResolvedRenameStmt* stmt);
  absl::Status ValidateResolvedImportStmt(const ResolvedImportStmt* stmt);
  absl::Status ValidateResolvedModuleStmt(const ResolvedModuleStmt* stmt);
  absl::Status ValidateResolvedAnalyzeStmt(const ResolvedAnalyzeStmt* stmt);
  absl::Status ValidateResolvedAssertStmt(const ResolvedAssertStmt* stmt);
  absl::Status ValidateResolvedAssignmentStmt(
      const ResolvedAssignmentStmt* stmt);

  // DML Statements, which can also be used as nested operations inside UPDATEs.
  // When used nested, they take a non-NULL <array_element_column>.
  absl::Status ValidateResolvedInsertStmt(
      const ResolvedInsertStmt* stmt,
      const ResolvedColumn* array_element_column = nullptr);
  absl::Status ValidateResolvedInsertColumnUsingItem(
      const ResolvedInsertColumnUsingItem* item,
      const ResolvedColumn& target_column, const ResolvedColumn& input_column);
  absl::Status ValidateResolvedDeleteStmt(
      const ResolvedDeleteStmt* stmt,
      const ResolvedColumn* array_element_column = nullptr);
  absl::Status ValidateResolvedUpdateStmt(
      const ResolvedUpdateStmt* stmt,
      const ResolvedColumn* array_element_column = nullptr);

  // Can occur as a child of a ResolvedUpdateStmt, ResolvedMergeWhen,
  // ResolvedOnConflictClause, or ResolvedUpdateItemElement. In the last case,
  // <element_column> is non-NULL.
  absl::Status ValidateResolvedUpdateItem(const ResolvedUpdateItem* item,
                                          bool allow_nested_statements,
                                          const ResolvedColumn* element_column);

  // <subscripted_target_type> is the type of the target being subscripted, i.e.
  // the target type of the parent ResolvedUpdateItem.
  absl::Status ValidateResolvedUpdateItemElement(
      const ResolvedUpdateItemElement* item,
      const ResolvedColumn& element_column,
      const Type* subscripted_target_type);

  // Merge statement is not supported in nested-DML.
  absl::Status ValidateResolvedMergeStmt(const ResolvedMergeStmt* stmt);
  absl::Status ValidateResolvedMergeWhen(const ResolvedMergeWhen* merge_when);

  absl::Status ValidateResolvedTruncateStmt(const ResolvedTruncateStmt* stmt);

  // Templated common code for all DML statements.
  template <class STMT>
  absl::Status ValidateResolvedDMLStmt(
      const STMT* stmt, const ResolvedColumn* array_element_column);

  // Validation calls for various subtypes of ResolvedScan operations.
  absl::Status ValidateResolvedScan(const ResolvedScan* scan);
  absl::Status ValidateResolvedAggregateScanBase(
      const ResolvedAggregateScanBase* scan);
  absl::Status ValidateResolvedAggregateScan(const ResolvedAggregateScan* scan);
  absl::Status ValidateResolvedAnonymizedAggregateScan(
      const ResolvedAnonymizedAggregateScan* scan);
  absl::Status ValidateResolvedDifferentialPrivacyAggregateScan(
      const ResolvedDifferentialPrivacyAggregateScan* scan);
  absl::Status ValidateResolvedAggregationThresholdAggregateScan(
      const ResolvedAggregationThresholdAggregateScan* scan);
  absl::Status ValidateResolvedTableScan(const ResolvedTableScan* scan);

  // Performs the following validations for measure columns:
  // 1. FEATURE_ENABLE_MEASURES is enabled.
  // 2. The table supports NumColumns and GetColumn(i).
  // 3. If a measure column does not have column-level row identity columns,
  //    the table must have table-level row identity columns.
  absl::Status ValidateMeasureColumns(const ResolvedScan* scan,
                                      const Table* table);
  absl::Status ValidateResolvedJoinScan(const ResolvedJoinScan* scan);
  absl::Status ValidateResolvedArrayScan(const ResolvedArrayScan* scan);
  absl::Status ValidateTableNameArrayPathArrayScan(
      const ResolvedArrayScan* node);
  absl::Status ValidateResolvedFilterScan(const ResolvedFilterScan* scan);
  absl::Status ValidateResolvedSetOperationScan(
      const ResolvedSetOperationScan* set_op_scan);
  absl::Status ValidateResolvedSetOperationItem(
      const ResolvedSetOperationItem* input_item,
      const ResolvedColumnList& output_column_list);
  absl::Status ValidateResolvedProjectScan(const ResolvedProjectScan* scan);
  absl::Status ValidateTableValuedFunction(const TableValuedFunction* tvf);
  absl::Status ValidateResolvedTVFScan(
      const ResolvedTVFScan* resolved_tvf_scan);
  absl::Status ValidateResolvedExecuteAsRoleScan(
      const ResolvedExecuteAsRoleScan* scan);
  absl::Status ValidateResolvedRelationArgumentScan(
      const ResolvedRelationArgumentScan* arg_ref);
  absl::Status ValidateResolvedOrderByScan(const ResolvedOrderByScan* scan);
  absl::Status ValidateResolvedLimitOffsetScan(
      const ResolvedLimitOffsetScan* scan);
  absl::Status ValidateResolvedAnalyticScan(const ResolvedAnalyticScan* scan);
  absl::Status ValidateResolvedSampleScan(const ResolvedSampleScan* scan);
  absl::Status ValidateResolvedUnsetArgumentScan(
      const ResolvedUnsetArgumentScan* scan, bool allow_unset_argument_scan);
  absl::Status ValidateResolvedAlignScan(const ResolvedAlignScan* scan);
  absl::Status ValidateResolvedWithinBoundExpr(
      const ResolvedWithinBoundExpr* within_bound_expr);
  absl::Status ValidateResolvedWithinBounds(
      const ResolvedWithinBounds* within_bounds);

  // For a scan with is_ordered=true, validate that this scan can legally
  // produce ordered output.
  absl::Status ValidateResolvedScanOrdering(const ResolvedScan* scan);

  absl::Status ValidateResolvedWithScan(const ResolvedWithScan* scan);

  absl::Status ValidateResolvedWithRefScan(const ResolvedWithRefScan* scan);

  absl::Status ValidateGroupRowsScan(const ResolvedGroupRowsScan* scan);

  absl::Status ValidateResolvedReturningClause(
      const ResolvedReturningClause* returning);

  absl::Status ValidateResolvedOnConflictClause(
      const ResolvedOnConflictClause* on_conflict_clause);

  absl::Status ValidateOrderByAndLimitClausesOfAggregateFunctionCall(
      const std::set<ResolvedColumn>* input_scan_visible_columns,
      const ResolvedAggregateFunctionCall* aggregate_function_call);

  // Validates aggregate-scan-specific `context_shift` invariants when
  // `input_scan_visible_columns` is non-null:
  // - `aggregate_function_call` must be the builtin `AGG` function.
  // - Every `original_column` in `shifted_column_list` must be rooted at a
  //   `ResolvedColumnRef` (not a `ResolvedExpressionColumn`).
  // - Every free `ResolvedColumnRef` in `context_shift` must be non-correlated
  //   and present in `input_scan_visible_columns` (excluding `group_by_list`
  //   columns that `ResolvedAggregateScanBase::aggregate_list` exposes for
  //   multi-level aggregates).
  //
  // Input:
  // - `input_scan_visible_columns`: Visible columns from the enclosing scan's
  //   `input_scan`. If nullptr, this check is skipped.
  // - `aggregate_function_call`: Non-null aggregate call to check. No-op when
  //   `context_shift()` is nullptr.
  absl::Status ValidateAggregateScanContextShift(
      const std::set<ResolvedColumn>* input_scan_visible_columns,
      const ResolvedAggregateFunctionCall* aggregate_function_call);

  absl::Status ValidateResolvedAggregateComputedColumn(
      const ResolvedComputedColumnImpl* computed_column,
      const std::set<ResolvedColumn>* input_scan_visible_columns,
      const std::set<ResolvedColumn>& available_side_effect_columns);

  absl::Status ValidateResolvedExpr(const ResolvedExpr* expr);

  absl::Status ValidateTypeParametersOfResolvedType(
      const Type* type, const TypeParameters& type_parameters);

  absl::Status ValidateResolvedAggregateFunctionCall(
      const ResolvedAggregateFunctionCall* aggregate_function);

  absl::Status ValidateResolvedAnalyticFunctionCall(
      const ResolvedAnalyticFunctionCall* call);

  absl::Status ValidateResolvedEstimatorFunctionCall(
      const ResolvedEstimatorFunctionCall* call);

  absl::Status ValidateResolvedMakeStruct(const ResolvedMakeStruct* expr);

  absl::Status ValidateResolvedMakeMap(const ResolvedMakeMap* expr);

  absl::Status ValidateResolvedGetProtoFieldExpr(
      const ResolvedGetProtoField* get_proto_field);

  absl::Status ValidateResolvedGetJsonFieldExpr(
      const ResolvedGetJsonField* get_json_field);

  absl::Status ValidateResolvedGetVariantFieldExpr(
      const ResolvedGetVariantField* get_variant_field);

  absl::Status ValidateResolvedGetRowFieldExpr(
      const ResolvedGetRowField* get_row_field);

  absl::Status ValidateResolvedFlatten(const ResolvedFlatten* flatten);
  absl::Status ValidateResolvedFlattenedArg(
      const ResolvedFlattenedArg* flattened_arg);
  absl::Status ValidateResolvedArraySortExpr(
      const ResolvedArraySortExpr* array_sort);

  absl::Status ValidateResolvedReplaceField(
      const ResolvedReplaceField* replace_field);

  absl::Status ValidateResolvedGetProtoOneof(
      const ResolvedGetProtoOneof* get_proto_oneof);

  absl::Status ValidateResolvedInlineLambda(
      const ResolvedInlineLambda* resolved_lambda);

  // Validates the non-null AT clause of an aggregate function call. Allows
  // either `ResolvedColumnRef` or `ResolvedExpressionColumn` as the root of
  // `original_column`; query-level aggregate scans further restrict to
  // `ResolvedColumnRef` in `ValidateAggregateScanContextShift`.
  absl::Status ValidateResolvedContextShift(
      const ResolvedContextShift* context_shift);

  absl::Status ValidateResolvedSubqueryExpr(
      const ResolvedSubqueryExpr* resolved_subquery_expr);

  absl::Status ValidateResolvedWithExpr(
      const ResolvedWithExpr* resolved_with_expr);

  absl::Status ValidateResolvedExprList(
      absl::Span<const std::unique_ptr<const ResolvedExpr>> expr_list);

  absl::Status ValidateResolvedFunctionArgumentList(
      absl::Span<const std::unique_ptr<const ResolvedFunctionArgument>>
          expr_list);

  absl::Status ValidateResolvedComputedColumn(
      const ResolvedComputedColumnBase* computed_column);

  absl::Status ValidateGroupingFunctionCallList(
      absl::Span<const std::unique_ptr<const ResolvedGroupingCall>>
          grouping_call_list,
      const std::set<ResolvedColumn>& group_by_columns);

  absl::Status ValidateResolvedComputedColumnList(
      absl::Span<const std::unique_ptr<const ResolvedComputedColumn>>
          computed_column_list);
  absl::Status ValidateResolvedComputedColumnList(
      absl::Span<const std::unique_ptr<const ResolvedComputedColumnBase>>
          computed_column_list);

  absl::Status ValidateResolvedOutputColumn(
      const ResolvedOutputColumn* output_column);

  absl::Status ValidateResolvedOutputColumnList(
      absl::Span<const std::unique_ptr<const ResolvedOutputColumn>>
          output_column_list,
      bool is_value_table);

  absl::Status ValidateResolvedOutputSchema(
      const ResolvedOutputSchema* output_schema);

  absl::Status ValidateResolvedCreateSchemaStmt(
      const ResolvedCreateSchemaStmt* stmt);

  absl::Status ValidateResolvedCreateExternalSchemaStmt(
      const ResolvedCreateExternalSchemaStmt* stmt);

  absl::Status ValidateResolvedCreateTableStmtBase(
      const ResolvedCreateTableStmtBase* stmt,
      std::set<ResolvedColumn>* visible_columns);

  absl::Status ValidateResolvedCast(const ResolvedCast* resolved_cast);

  absl::Status ValidateResolvedConstant(
      const ResolvedConstant* resolved_constant);

  absl::Status ValidateResolvedFilterField(
      const ResolvedFilterField* filter_field);

  absl::Status ValidateTemplatedSqlFunctionCall(
      const Function* function, const TemplatedSQLFunctionCall& templated_info,
      const FunctionSignature& signature,
      const ArgumentKindSet& allowed_argument_kinds);

  absl::Status ValidateResolvedFunctionCallBase(
      const ResolvedFunctionCallBase* resolved_function_call);

  absl::Status ValidateArgumentAliases(
      const FunctionSignature& signature,
      absl::Span<const std::unique_ptr<const ResolvedFunctionArgument>>
          arguments);

  absl::Status ValidateOptionsList(
      absl::Span<const std::unique_ptr<const ResolvedOption>> list);

  template <class MapType>
  absl::Status ValidateOptionsList(
      absl::Span<const std::unique_ptr<const ResolvedOption>> list,
      const MapType& allowed_options, absl::string_view option_type);

  absl::Status ValidateHintList(
      absl::Span<const std::unique_ptr<const ResolvedOption>> list);

  absl::Status ValidateResolvedTableAndColumnInfo(
      const ResolvedTableAndColumnInfo* table_and_column_info);

  absl::Status ValidateResolvedTableAndColumnInfoList(
      absl::Span<const std::unique_ptr<const ResolvedTableAndColumnInfo>>
          table_and_column_info_list);

  absl::Status ValidateCollateExpr(const ResolvedExpr* resolved_collate);

  absl::Status ValidateColumnAnnotations(
      const ResolvedColumnAnnotations* annotations);

  absl::Status ValidateUpdatedAnnotations(
      const ResolvedColumnAnnotations* annotations);

  absl::Status ValidateColumnDefinitions(
      absl::Span<const std::unique_ptr<const ResolvedColumnDefinition>>
          column_definitions,
      std::set<ResolvedColumn>* visible_columns);

  // When <skip_check_type_match> is true, skip checking default value type
  // can be coerced to column type. This is used when validating ALTER COLUMN IF
  // EXIST column SET DEFAULT.
  absl::Status ValidateResolvedColumnDefaultValue(
      const ResolvedColumnDefaultValue* default_value, const Type* column_type,
      bool skip_check_type_match = false);

  absl::Status ValidatePercentArgument(const ResolvedExpr* expr);

  // Verifies that only one of the parameter name and position is set.
  absl::Status ValidateResolvedParameter(
      const ResolvedParameter* resolved_param);

  absl::Status ValidateResolvedArgumentRef(
      const googlesql::ResolvedArgumentRef* arg_ref);

  absl::Status ValidateResolvedFunctionRef(
      const ResolvedFunctionRef* function_ref);

  absl::Status ValidateResolvedExpressionColumn(
      const ResolvedExpressionColumn* expression_column);

  absl::Status ValidateResolvedFunctionArgument(
      const ResolvedFunctionArgument* resolved_arg,
      bool allow_unset_argument_scan = false);

  // Validates TVF relation argument schema against the required input schema
  // in function signature.
  absl::Status ValidateRelationSchemaInResolvedFunctionArgument(
      const TVFRelation& required_input_schema,
      const TVFRelation& input_relation,
      const ResolvedFunctionArgument* resolved_arg);

  absl::Status CheckColumnIsPresentInColumnSet(
      const ResolvedColumn& column,
      const std::set<ResolvedColumn>& visible_columns);

  // Runs the generated ColumnVisibilityChecker on `root`, if
  // `validate_column_visibility` is enabled. When `visible_columns` is
  // non-null, it overrides the default empty initial visible column set at
  // `root`.
  absl::Status CheckColumnVisibility(
      const ResolvedNode* root,
      const absl::flat_hash_set<ResolvedColumn>* visible_columns = nullptr);

  // Formats a validation error, with a tree dump of `root` annotated at the
  // node where the error was found.
  absl::Status MakeValidationFailedError(const ResolvedNode* root,
                                         const absl::Status& status);

  // Verifies that the scan column list only contains column from the visible
  // set.
  absl::Status CheckColumnList(
      const ResolvedScan* scan,
      const absl::flat_hash_set<ResolvedColumn>& visible_columns);

  absl::Status AddColumnList(const ResolvedColumnList& column_list,
                             std::set<ResolvedColumn>* visible_columns);
  absl::Status AddColumnList(
      const ResolvedColumnList& column_list,
      absl::flat_hash_set<ResolvedColumn>* visible_columns);
  absl::Status AddColumnFromComputedColumn(
      const ResolvedComputedColumnBase* computed_column,
      absl::flat_hash_set<ResolvedColumn>* visible_columns = nullptr);
  absl::Status AddColumnsFromComputedColumnList(
      absl::Span<const std::unique_ptr<const ResolvedComputedColumn>>
          computed_column_list,
      absl::flat_hash_set<ResolvedColumn>* visible_columns = nullptr);
  absl::Status AddColumnsFromComputedColumnList(
      absl::Span<const std::unique_ptr<const ResolvedComputedColumnBase>>
          computed_column_list,
      absl::flat_hash_set<ResolvedColumn>* visible_columns = nullptr);

  absl::Status ValidateResolvedOrderByItem(const ResolvedOrderByItem* item);

  absl::Status ValidateResolvedAnalyticFunctionGroup(
      const ResolvedAnalyticFunctionGroup* group);

  absl::Status ValidateResolvedWindowPartitioning(
      const ResolvedWindowPartitioning* partition_by);

  absl::Status ValidateResolvedWindowOrdering(
      const ResolvedWindowOrdering* order_by);

  absl::Status ValidateResolvedWindowFrame(
      const ResolvedWindowOrdering* window_ordering,
      const ResolvedWindowFrame* window_frame);

  absl::Status ValidateResolvedWindowFrameExpr(
      const ResolvedWindowOrdering* window_ordering,
      const ResolvedWindowFrame::FrameUnit& frame_unit,
      const ResolvedWindowFrameExpr* window_frame_expr);

  absl::Status ValidateResolvedWindowFrameExprType(
      const ResolvedWindowFrame::FrameUnit& frame_unit,
      const ResolvedExpr* window_ordering_expr,
      const ResolvedExpr& window_frame_expr);

  absl::Status ValidateResolvedAlterObjectStmt(
      const ResolvedAlterObjectStmt* stmt);

  absl::Status ValidateResolvedAlterAction(const ResolvedAlterAction* action);

  absl::Status ValidateAlterIndexActions(const ResolvedAlterObjectStmt* stmt);

  absl::Status ValidateResolvedExecuteImmediateStmt(
      const ResolvedExecuteImmediateStmt* stmt);

  absl::Status ValidateResolvedRecursiveScan(const ResolvedRecursiveScan* scan);

  absl::Status ValidateResolvedRecursiveRefScan(
      const ResolvedRecursiveRefScan* scan);

  absl::Status ValidateResolvedRecursionDepthModifier(
      const ResolvedRecursionDepthModifier* modifier,
      const ResolvedColumnList& recursion_column_list);

  absl::Status ValidateResolvedMatchRecognizeScan(
      const ResolvedMatchRecognizeScan* scan);

  absl::Status ValidateMatchRecognizeVariableName(absl::string_view name);

  absl::Status ValidateResolvedMatchRecognizePatternExpr(
      const ResolvedMatchRecognizePatternExpr* pattern,
      const absl::flat_hash_set<absl::string_view>& available_variable_names);

  absl::Status ValidateResolvedMatchRecognizePatternOperation(
      const ResolvedMatchRecognizePatternOperation* operation,
      const absl::flat_hash_set<absl::string_view>& available_variable_names);

  absl::Status ValidateResolvedMatchRecognizePatternQuantification(
      const ResolvedMatchRecognizePatternQuantification* quantification,
      const absl::flat_hash_set<absl::string_view>& available_variable_names);

  absl::Status ValidateResolvedPivotScan(const ResolvedPivotScan* scan);

  absl::Status ValidateResolvedUnpivotScan(const ResolvedUnpivotScan* scan);

  absl::Status ValidateResolvedDescribeScan(const ResolvedDescribeScan* scan);

  absl::Status ValidateResolvedStaticDescribeScan(
      const ResolvedStaticDescribeScan* scan);

  absl::Status ValidateResolvedAssertScan(const ResolvedAssertScan* scan);

  absl::Status ValidateResolvedLogScan(const ResolvedLogScan* scan);

  absl::Status ValidateResolvedPipeIfScan(const ResolvedPipeIfScan* scan);

  absl::Status ValidateResolvedFinishScan(const ResolvedFinishScan* scan);

  absl::Status ValidateResolvedPipeForkScan(const ResolvedPipeForkScan* scan);

  absl::Status ValidateResolvedPipeTeeScan(const ResolvedPipeTeeScan* scan);

  absl::Status ValidateResolvedInsertScan(const ResolvedInsertScan* scan);

  absl::Status ValidateResolvedPipeExportDataScan(
      const ResolvedPipeExportDataScan* scan);

  absl::Status ValidateResolvedPipeCreateTableScan(
      const ResolvedPipeCreateTableScan* scan);

  absl::Status ValidateResolvedUpdateScan(const ResolvedUpdateScan* scan);

  absl::Status ValidateResolvedDeleteScan(const ResolvedDeleteScan* scan);

  absl::Status ValidateResolvedSubpipeline(
      const ResolvedSubpipeline* subpipeline, bool input_is_ordered);

  absl::Status ValidateResolvedSubpipelineInputScan(
      const ResolvedSubpipelineInputScan* scan);

  absl::Status ValidateResolvedSubpipelineStmt(
      const ResolvedSubpipelineStmt* subpipeline_stmt);

  absl::Status ValidateResolvedStatementWithPipeOperatorsStmt(
      const ResolvedStatementWithPipeOperatorsStmt* stmt);

  absl::Status ValidateResolvedWithPartitionColumns(
      const ResolvedWithPartitionColumns* with_partition_columns,
      std::set<ResolvedColumn>* visible_columns);

  absl::Status ValidateResolvedForeignKey(
      const ResolvedForeignKey* foreign_key,
      std::vector<const Type*> column_types,
      absl::flat_hash_set<std::string>* constraint_names);

  absl::Status ValidateResolvedPrimaryKey(
      const std::vector<const Type*>& resolved_column_types,
      const ResolvedPrimaryKey* primary_key,
      absl::flat_hash_set<std::string>* constraint_names);

  absl::Status ValidateAddForeignKeyAction(
      const ResolvedAddConstraintAction* action,
      absl::flat_hash_set<std::string>* constraint_names);

  absl::Status ValidateResolvedAuxLoadDataPartitionFilter(
      const ResolvedAuxLoadDataPartitionFilter* partition_filter);

  absl::Status ValidateResolvedAuxLoadDataStmt(
      const ResolvedAuxLoadDataStmt* stmt);
  // Start of Graph related validations.
  // Note that all names are treated as case-insensitive within graph queries.

  absl::Status ValidateResolvedCreatePropertyGraphStmt(
      const ResolvedCreatePropertyGraphStmt* stmt);

  absl::Status ValidateResolvedCreatePropertyGraphTypeStmt(
      const ResolvedCreatePropertyGraphTypeStmt* stmt);

  // Validates a single node or edge element type of a property graph type.
  // 'all_node_type_name_set' holds the names of all node types declared in the
  // statement (used to check edge FROM/TO references); 'all_label_name_set'
  // holds all label names declared on the statement.
  // REQUIRES: The underlying string_views for both sets must be valid for the
  // lifetime of the call.
  absl::Status ValidateResolvedGraphElementType(
      const ResolvedGraphElementType* element_type, bool is_edge_type,
      const absl::flat_hash_set<
          absl::string_view, googlesql_base::StringViewCaseHash,
          googlesql_base::StringViewCaseEqual>& all_node_type_name_set,
      const absl::flat_hash_set<
          absl::string_view, googlesql_base::StringViewCaseHash,
          googlesql_base::StringViewCaseEqual>& all_label_name_set);

  // REQUIRES: The underlying string_views for 'node_table_scan_map',
  // 'all_label_name_set' and 'all_property_name_set' must be valid for the
  // lifetime of the call. Similar for the remaining functions below.
  absl::Status ValidateResolvedGraphElementTable(
      const ResolvedGraphElementTable* element_table,
      const absl::flat_hash_map<absl::string_view, const ResolvedScan*,
                                googlesql_base::StringViewCaseHash,
                                googlesql_base::StringViewCaseEqual>&
          node_table_scan_map,
      const absl::flat_hash_set<
          absl::string_view, googlesql_base::StringViewCaseHash,
          googlesql_base::StringViewCaseEqual>& all_label_name_set,
      const absl::flat_hash_map<
          absl::string_view, AnnotatedType, googlesql_base::StringViewCaseHash,
          googlesql_base::StringViewCaseEqual>& all_property_name_set);

  absl::Status ValidateResolvedGraphNodeTableReference(
      const ResolvedGraphNodeTableReference* node_reference,
      const absl::flat_hash_map<absl::string_view, const ResolvedScan*,
                                googlesql_base::StringViewCaseHash,
                                googlesql_base::StringViewCaseEqual>&
          node_table_scan_map);

  absl::Status ValidateResolvedGraphElementLabel(
      const ResolvedGraphElementLabel* label,
      const absl::flat_hash_map<
          absl::string_view, AnnotatedType, googlesql_base::StringViewCaseHash,
          googlesql_base::StringViewCaseEqual>& property_dcl_name_set);

  absl::Status ValidateResolvedGraphPropertyDefinition(
      const ResolvedGraphPropertyDefinition* property_definition,
      const absl::flat_hash_map<
          absl::string_view, AnnotatedType, googlesql_base::StringViewCaseHash,
          googlesql_base::StringViewCaseEqual>& all_property_name_set);

  absl::Status ValidateResolvedGraphDynamicLabelSpecification(
      const ResolvedGraphDynamicLabelSpecification* label_specification,
      bool is_node_table);

  absl::Status ValidateResolvedGraphDynamicPropertiesSpecification(
      const ResolvedGraphDynamicPropertiesSpecification*
          property_specification);

  absl::Status ValidateResolvedGraphTableScan(
      const ResolvedGraphTableScan* scan);

  absl::Status ValidateResolvedGraphElementScan(
      const ResolvedGraphElementScan* scan);

  absl::Status ValidateResolvedGraphNodeScan(const ResolvedGraphNodeScan* scan);

  absl::Status ValidateResolvedGraphEdgeScan(const ResolvedGraphEdgeScan* scan);

  absl::Status ValidateResolvedGraphPathScan(const ResolvedGraphPathScan* scan);

  absl::Status ValidateResolvedGraphScan(const ResolvedGraphScan* scan);

  absl::Status ValidateResolvedGraphLinearScan(
      const ResolvedGraphLinearScan* scan);

  absl::Status ValidateLastGraphLinearOperator(const ResolvedScan* scan);

  absl::Status ValidateTopLevelGraphLinearScanStructure(
      const ResolvedGraphLinearScan* scan);

  absl::Status ValidateInnerGraphLinearScanStructure(
      const ResolvedGraphLinearScan* scan);

  absl::Status ValidateGraphSetOperationScanStructure(
      const ResolvedSetOperationScan* scan);

  absl::Status ValidateResolvedGraphRefScan(const ResolvedGraphRefScan* scan);

  absl::Status ValidateResolvedGraphCallScan(const ResolvedGraphCallScan* scan);

  absl::Status ValidateResolvedGraphGetElementProperty(
      const ResolvedGraphGetElementProperty* get_element_prop_expr);

  absl::Status ValidateResolvedGraphDMLPropertyItem(
      const ResolvedGraphDMLPropertyItem* node);

  absl::Status ValidateEdgeEndpointProperties(
      const GraphElementType* endpoint_element_type,
      const GraphNodeTable* expected_node_table,
      absl::string_view endpoint_type);

  absl::Status ValidateResolvedGraphInsertElement(
      const ResolvedGraphInsertElement* node);

  absl::Status ValidateResolvedGraphInsertScan(
      const ResolvedGraphInsertScan* scan);

  absl::Status ValidateResolvedGraphUpdateElement(
      const ResolvedGraphUpdateElement* node);

  absl::Status ValidateResolvedGraphUpdateScan(
      const ResolvedGraphUpdateScan* scan);

  absl::Status ValidateResolvedGraphDeleteScan(
      const ResolvedGraphDeleteScan* scan);

  absl::Status ValidateResolvedGraphPathPatternQuantifier(
      const ResolvedGraphPathPatternQuantifier* quantifier);

  absl::Status ValidateResolvedGraphPathSearchPrefix(
      const ResolvedGraphPathSearchPrefix* search_prefix);

  absl::Status ValidateResolvedGraphLabelExpr(
      const ResolvedGraphLabelExpr* expr);

  absl::Status ValidateResolvedGraphLabel(const ResolvedGraphLabel* expr);

  absl::Status ValidateResolvedGraphUpdateLabel(
      const ResolvedGraphLabel* label,
      ResolvedGraphUpdateElement::LabelUpdateMode mode);

  absl::Status ValidateResolvedGraphWildCardLabel(
      const ResolvedGraphWildCardLabel* expr);

  absl::Status ValidateResolvedGraphLabelNaryExpr(
      const ResolvedGraphLabelNaryExpr* expr);

  absl::Status ValidateResolvedGraphElementIdentifier(
      const ResolvedGraphElementIdentifier* argument, bool is_edge);

  absl::Status ValidateResolvedGraphElementProperty(
      const ResolvedGraphElementProperty* argument);

  absl::Status ValidateResolvedGraphMakeElement(
      const ResolvedGraphMakeElement* make_graph_element);

  absl::Status ValidateResolvedArrayAggregate(
      const ResolvedArrayAggregate* array_aggregate);

  absl::Status ValidateResolvedGraphIsLabeledPredicate(
      const ResolvedGraphIsLabeledPredicate* predicate);

  absl::Status ValidateGraphPathMode(const ResolvedGraphPathMode* path_mode);

  // End of Graph related validations.

  absl::Status ValidateResolvedBarrierScan(const ResolvedBarrierScan* scan);

  absl::Status ValidateResolvedUpdateConstructor(
      const ResolvedUpdateConstructor* update_constructor);

  // Validates that the type of `update_item_column` matches `leaf_field`, the
  // final field of the item's `proto_field_path`: the element type when
  // `operation` is UPDATE_MANY and `leaf_field` is repeated, and the field's
  // type otherwise. Only the TypeKind, and for protos and enums the
  // descriptor, is checked, since the validator has no TypeFactory.
  absl::Status ValidateUpdateItemColumnType(
      const ResolvedColumn& update_item_column,
      const google::protobuf::FieldDescriptor* leaf_field,
      ResolvedUpdateFieldItem::Operation operation);

  // Validates that <expr> is a valid expression of bool type.
  absl::Status ValidateBoolExpr(const ResolvedExpr* expr);

  // Validates group threshold expression for differential privacy scans (called
  // k threshold expression in ResolvedAnonymizedAggregateScan).
  absl::Status ValidateGroupSelectionThresholdExpr(
      const ResolvedExpr* group_threshold_expr,
      absl::Span<const std::unique_ptr<const ResolvedOption>> scan_options,
      absl::string_view expression_name);

  // Validates the group selection threshold expression for differential privacy
  // scans (called k threshold expression in ResolvedAnonymizedAggregateScan).
  // Compared to ValidateGroupSelectionThresholdExpr above, the assumption is
  // that specification of `min_privacy_units_per_group` led to a rewriting of
  // this expression.
  absl::Status ValidateGroupSelectionThresholdExprWithMinPrivacyUnitsPerGroup(
      const ResolvedExpr* group_threshold_expr,
      const std::unique_ptr<const ResolvedOption>&
          min_privacy_units_per_group_option,
      absl::string_view expression_name);

  // Validates the group selection threshold expression for differential
  // privacy scans (called k threshold expression in
  // ResolvedAnonymizedAggregateScan). Compared to
  // ValidateGroupSelectionThresholdExpr above, this function assumes (or else
  // returns an error) that rewriting of the group selection threshold
  // expression was not needed (for example because the
  // min_privacy_units_per_group was not specified).
  absl::Status
  ValidateGroupSelectionThresholdExprWithoutMinPrivacyUnitsPerGroup(
      const ResolvedExpr* group_threshold_expr,
      absl::string_view expression_name);

  // Validates GroupingSet and grouping columns are empty.
  // This is only for the nodes that don't have grouping sets implemented yet.
  absl::Status ValidateGroupingSetListAreEmpty(
      absl::Span<const std::unique_ptr<const ResolvedGroupingSetBase>>
          grouping_set_list,
      absl::Span<const std::unique_ptr<const ResolvedColumnRef>>
          rollup_column_list);

  // Validates and extracts grouping set columns from the grouping set base.
  // `grouping_set_base` should be a ResolvedGroupingSet, ResolvedGroupingCube,
  // or ResolvedGroupingRollup.
  absl::Status ValidateAndExtractNonCompositeGroupingSetColumns(
      const std::set<ResolvedColumn>& group_by_columns,
      const ResolvedGroupingSetBase* grouping_set_base,
      std::set<ResolvedColumn>* grouping_sets_all_columns);

  // Validates and extracts grouping set columns from the grouping
  // set base. `grouping_set_base` could be ResolvedGroupingSetList,
  // ResolvedGroupingSet, ResolvedGroupingCube, or ResolvedGroupingRollup.
  absl::Status ValidateAndExtractGroupingSetColumns(
      const std::set<ResolvedColumn>& group_by_columns,
      const ResolvedGroupingSetBase* grouping_set_base,
      std::set<ResolvedColumn>* grouping_sets_all_columns);

  // Validates GroupingSet and grouping columns based on grouping conditions.
  absl::Status ValidateGroupingSetList(
      absl::Span<const std::unique_ptr<const ResolvedGroupingSetBase>>
          grouping_set_list,
      absl::Span<const std::unique_ptr<const ResolvedColumnRef>>
          rollup_column_list,
      absl::Span<const std::unique_ptr<const ResolvedComputedColumn>>
          group_by_list);

  // Checks that <expr> contains only ColumnRefs, GetProtoField, GetStructField
  // and GetJsonField expressions. Sets 'ref' to point to the leaf
  // ResolvedColumnRef.
  absl::Status CheckExprIsPath(const ResolvedExpr* expr,
                               const ResolvedColumnRef** ref);

  // Validates whether <expr> is a literal or a parameter. In either case, it
  // should be of type int64. <context_msg> represents where this validation
  // happens.
  absl::Status ValidateArgumentIsInt64(const ResolvedExpr* expr,
                                       bool validate_constant_nonnegative,
                                       absl::string_view context_msg);

  absl::Status ValidateGenericArgumentsAgainstConcreteArguments(
      const ResolvedFunctionCallBase* resolved_function_call,
      const FunctionSignature& signature);

  // Validates that CheckUniqueColumnId() was never previously called with the
  // same column id as that of <column>.
  absl::Status CheckUniqueColumnId(const ResolvedColumn& column);

  // Check that `column` was previously marked as created
  // (with CheckUniqueColumnId).
  absl::Status CheckColumnIdWasCreated(const ResolvedColumn& column);

  absl::Status ValidateCompatibleSchemaForClone(const Table* source,
                                                const Table* target);

  absl::Status CheckFunctionArgumentType(
      const FunctionArgumentTypeList& argument_type_list,
      absl::string_view statement_type);

  // Validates the function-typed (lambda) arguments in the signature of a
  // CREATE [AGGREGATE | TABLE] FUNCTION statement: they require
  // FEATURE_UDF_LAMBDA_ARGUMENTS and a SQL body.
  absl::Status ValidateFunctionTypedArguments(
      const FunctionSignature& signature, absl::string_view language);

  // Validates that the <proto_field_path> is a valid path for a proto starting
  // with <base_proto_name>.
  absl::Status ValidateProtoFieldPath(
      absl::string_view base_proto_name,
      const std::vector<const google::protobuf::FieldDescriptor*>& proto_field_path);

  // Validates that the aggregate scan has no multi-level aggregates. Used for
  // Anonymized / Differential Privacy / Aggregation Threshold aggregate scans.
  absl::Status ValidateAggregateScanHasNoMultiLevelAggregates(
      const ResolvedAggregateScanBase* scan);
  // Validates that the aggregate scan has no `AGG` function calls. Used for
  // Anonymized / Differential Privacy / Aggregation Threshold aggregate scans.
  absl::Status ValidateAggregateScanHasNoAggFunctionCall(
      const ResolvedAggregateScanBase* scan);

  // Validates that the given feature is enabled for WITH modifier.
  absl::Status ValidateFeatureIsEnabledForWithModifier(LanguageFeature feature,
                                                       WithModifierMode mode);

  absl::Status ValidateResolvedCreateSequenceStmt(
      const ResolvedCreateSequenceStmt* stmt);

  absl::Status ValidateResolvedConnectionKeyValuePair(
      const ResolvedConnectionKeyValuePair* kv_pair);

  absl::Status ValidateResolvedConnectionList(
      const ResolvedConnectionList* connection_list);

  // Validates that the type of a column and the corresponding resolved_column
  // are 'equivalent'.
  //
  // Note for measure types (and potentially other function types), the
  // equivalence in this context does not refer to the behavior described by the
  // googlesql::type::Equivalent method, but a notion of equivalence specific
  // to the type. See the implementation of this method for details.
  absl::Status ValidateTableColumnTypeEquality(
      const Column& column, const ResolvedColumn& resolved_column,
      absl::string_view table_name, absl::string_view column_name);

  // Replacement for ::googlesql_base::InternalErrorBuilder(), which also records the
  // context of the error for use in the tree dump.
  googlesql_base::StatusBuilder InternalErrorBuilder() {
    RecordContext();
    return ::googlesql_base::InternalErrorBuilder();
  }

  std::string RecordContext();
  std::string FormatTemplatedCallStack() const;

  // Clears internal Validator state from prior validation.
  // `in_multi_stmt` indicates this is being called for a sub-statement inside a
  // ResolvedMultiStmt, where we want only a partial reset.
  void Reset(bool in_multi_stmt = false);

  // Helper class to push a node onto the context stack in the constructor and
  // pop the same node off the context stack in the destructor.
  //
  // An instance of this class should be created at the start of each
  // ValidateXXX() function. If an error occurs, the top of the stack, at the
  // point of the failed VALIDATOR_RET_CHECK() indicates the subtree that failed
  // validation, and will be emphasized in the tree dump.
  class PushErrorContext {
   public:
    PushErrorContext(Validator* validator, const ResolvedNode* node)
        : validator_(validator), node_(node) {
      if (node != nullptr) {
        validator->context_stack_.push_back(node);
      }
    }
    ~PushErrorContext() {
      if (node_ != nullptr) {
        ABSL_DCHECK(!validator_->context_stack_.empty());
        ABSL_DCHECK_EQ(validator_->context_stack_.back(), node_);
        validator_->context_stack_.pop_back();
      }
    }

   private:
    Validator* validator_;
    const ResolvedNode* node_;
  };

  // RAII helper to track the stack of templated function or TVF calls
  // during validation. This stack is used to provide a "call stack" in error
  // messages when validation fails inside a templated function or TVF body.
  class PushTemplatedCall {
   public:
    PushTemplatedCall(Validator* validator, const Function* function,
                      const FunctionSignature* signature,
                      const ResolvedNode* body_node)
        : validator_(validator) {
      validator_->templated_call_stack_.push_back(
          {function, signature, nullptr, nullptr, body_node});
    }

    PushTemplatedCall(Validator* validator, const TableValuedFunction* tvf,
                      const TVFSignature* signature,
                      const ResolvedNode* body_node)
        : validator_(validator) {
      validator_->templated_call_stack_.push_back(
          {nullptr, nullptr, tvf, signature, body_node});
    }
    ~PushTemplatedCall() { validator_->templated_call_stack_.pop_back(); }

   private:
    Validator* validator_;
  };

  struct RecursiveScanInfo {
    explicit RecursiveScanInfo(const ResolvedRecursiveScan* scan) {
      this->scan = scan;
    }

    const ResolvedRecursiveScan* scan;
    bool saw_recursive_ref = false;
  };

  // Options that disable validation of certain invariants.
  const ValidatorOptions options_;

  ArgumentKindSet allowed_argument_kinds_;

  // This points to the current CREATE TABLE FUNCTION statement being validated,
  // or null if no such statement is currently being validated.
  const ResolvedCreateTableFunctionStmt* current_create_table_function_stmt_ =
      nullptr;

  const LanguageOptions language_options_;

  // True if we are validating a ResolvedGeneralizedQueryStmt.
  bool in_generalized_query_stmt_ = false;

  // A stack of ResolvedRecursiveScans we are currently inside the recursive
  // term of. Used to ensure that each ResolvedRecursiveRefScan matches up
  // with a ResolvedRecursiveScan.
  std::vector<RecursiveScanInfo> nested_recursive_scans_;

  // State used while validating a ResolvedSubpipeline.
  struct SubpipelineInfo {
    explicit SubpipelineInfo(bool input_is_ordered)
        : is_ordered(input_is_ordered) {}

    bool is_ordered;
    bool saw_subpipeline_input_scan = false;
  };

  // Stack of subpipelines being validated.
  std::vector<SubpipelineInfo> subpipeline_info_stack_;

  struct TemplatedCallInfo {
    const Function* function = nullptr;
    const FunctionSignature* function_signature = nullptr;

    const TableValuedFunction* tvf = nullptr;
    const TVFSignature* tvf_signature = nullptr;

    const ResolvedNode* body_node = nullptr;
  };

  // Stack of templated call sites (functions or TVFs) that led to the body
  // currently being validated.
  std::vector<TemplatedCallInfo> templated_call_stack_;

  // List of column ids seen so far. Used to ensure that every unique column
  // has a distinct id.
  absl::flat_hash_set<int> column_ids_seen_;

  // Lists of RowType pointers seen being 'created' so far. Used to ensure that
  // each RowType created by certain node types has a unique type pointer.
  // `seen_unique_row_types_` tracks the seen RowTypes from nodes which need to
  // produce a unique RowType (TableScan and GetRowField).
  // `seen_nonunique_row_types_` tracks the seen RowTypes from nodes which are
  // allowed to produce duplicate RowType pointers (TvfScan).
  absl::flat_hash_set<const RowType*> seen_unique_row_types_;
  absl::flat_hash_set<const RowType*> seen_nonunique_row_types_;

  // RowType produced by a TableScan cannot produce a nested ROW type. Track
  // both to check the opposite set any time we see one or the other.
  absl::flat_hash_set<const RowType*> seen_row_types_from_tablescan_;
  absl::flat_hash_set<const RowType*> seen_row_types_producing_nested_;

  // List of side effect columns that are yet to be consumed by a
  // $with_side_effects() call. At the end of validation, this list must be
  // empty.
  absl::flat_hash_set<int> unconsumed_side_effect_columns_;

  // The node at the top of the stack is the innermost node being validated.
  std::vector<const ResolvedNode*> context_stack_;

  // The list of WITH definitions that are currently visible.
  // Later definitions (in inner scopes) are added on the end of the vector.
  std::vector<const ResolvedWithEntry*> visible_with_entries_;

  // If validation fails, this is set to the innermost element being validated
  // (context_stack_.back()) at the point of the error. This allows the record
  // of the node that caused the error to be retained, even as various helper
  // functions terminate. At the root level (ValidateStandaloneExpression()/
  // ValidateResolvedStatement()), this node will be annotated in the tree dump.
  //
  // If no validation error has yet occurred, this value is nullptr.
  const ResolvedNode* error_context_ = nullptr;

  // If a validation error occurred while validating a templated function call
  // body, this is set to that body's node. The templated function call body is
  // not part of the AST being validated, so we need to store this node in order
  // to match the location of `error_context_` when reporting the error.
  const ResolvedNode* inner_templated_body_node_ = nullptr;

  // If a validation error occurred while validating a templated body, this is
  // set to the formatted call stack and is printed in the error message.
  std::string templated_call_stack_string_;

  // True if a preceding scan in an enclosing GraphLinearScan is available to be
  // referenced by a ResolvedGraphRefScan.
  bool has_graph_ref_input_ = false;

  // If true, disallow references to AGGREGATE ResolvedArgumentRefs.
  // This is set to true when validating arguments to a multi-level aggregate
  // function call, or the ORDER BY clause of a multi-level aggregate function
  // call.
  bool disallow_aggregate_resolved_arg_refs_ = false;

  // If true, disallow ExpressionColumns.
  // This is set to true when validating arguments to a multi-level aggregate
  // function call, or the ORDER BY clause of a multi-level aggregate function
  // call.
  bool disallow_expression_columns_ = false;

  // If true, then we are currently validating a templated TVF call. There is
  // legacy code that doesn't require templated TVFs to produce a value table
  // with an anonymous column, so we skip validation to maintain compatibility.
  bool in_templated_tvf_call_ = false;

  // MATCH_RECOGNIZE state, in order to convert back access to internal columns
  // to calls to special functions, e.g. MATCH_NUMBER().
  struct MatchRecognizeState {
    ResolvedColumn match_number_column;
    ResolvedColumn match_row_number_column;
    ResolvedColumn classifier_column;
  };
  std::optional<MatchRecognizeState> match_recognize_state_;
};

}  // namespace googlesql

#endif  // GOOGLESQL_RESOLVED_AST_VALIDATOR_H_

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

#include "googlesql/public/table_name_resolver.h"

#include <any>
#include <initializer_list>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "googlesql/analyzer/string_literal_table_alias.h"
#include "googlesql/common/thread_stack.h"
#include "googlesql/parser/parse_tree.h"
#include "googlesql/parser/parse_tree_errors.h"
#include "googlesql/parser/parse_tree_visitor.h"
#include "googlesql/public/analyzer.h"
#include "googlesql/public/analyzer_options.h"
#include "googlesql/public/analyzer_output.h"
#include "googlesql/public/catalog.h"
#include "googlesql/public/language_options.h"
#include "googlesql/public/options.pb.h"
#include "googlesql/public/parse_helpers.h"
#include "googlesql/public/types/type_factory.h"
#include "googlesql/resolved_ast/resolved_node_kind.pb.h"
#include "absl/algorithm/container.h"
#include "absl/cleanup/cleanup.h"
#include "absl/container/flat_hash_set.h"
#include "googlesql/base/check.h"
#include "absl/status/status.h"
#include "googlesql/base/status_macros.h"
#include "absl/strings/ascii.h"
#include "absl/strings/str_split.h"
#include "absl/strings/string_view.h"
#include "googlesql/base/map_util.h"
#include "googlesql/base/ret_check.h"

// TODO This implementation probably doesn't cover all edge cases for
// table name extraction.  It should be tested more and tuned for the final
// name scoping rules once those are implemented in the full resolver.

namespace googlesql {
namespace table_name_resolver {
namespace {

#define RETURN_ERROR_IF_OUT_OF_STACK_SPACE()                      \
  GOOGLESQL_RETURN_IF_NOT_ENOUGH_STACK(                           \
      "Out of stack space due to deeply nested query expression " \
      "during table name extraction")

// Parse-tree visitor that extracts referenced table names (and optionally TVF
// names and FOR SYSTEM_TIME AS OF expressions) from a statement or script.
//
// Built on DefaultParseTreeStatusVisitor so newly added clauses, expressions,
// and AST node kinds are traversed automatically instead of being silently
// skipped. Standard SQL statements that do not require custom table-path
// extraction, scoping, or subtree skipping are handled generically in
// DefaultVisit via GetStatementKind().
//
// Each instance should be used only once.
class TableNameResolver : public DefaultParseTreeStatusVisitor {
 public:
  // `<*analyzer_options>` must outlive the created TableNameResolver and have
  // all arenas initialized. If `type_factory` and `catalog` are non-null, they
  // must outlive the created TableNameResolver as well.
  TableNameResolver(absl::string_view sql,
                    const AnalyzerOptions* analyzer_options,
                    TypeFactory* type_factory, Catalog* catalog,
                    TableNamesSet* table_names,
                    TableResolutionTimeInfoMap* table_resolution_time_info_map,
                    TableNamesSet* tvf_names,
                    StringLiteralTableNamesSet* string_literal_table_names)
      : sql_(sql),
        analyzer_options_(analyzer_options),
        for_system_time_as_of_feature_enabled_(
            analyzer_options->language().LanguageFeatureEnabled(
                FEATURE_FOR_SYSTEM_TIME_AS_OF)),
        type_factory_(type_factory),
        catalog_(catalog),
        table_names_(table_names),
        tvf_names_(tvf_names),
        string_literal_table_names_(string_literal_table_names),
        table_resolution_time_info_map_(table_resolution_time_info_map) {
    ABSL_DCHECK(analyzer_options_->AllArenasAreInitialized());
  }

  TableNameResolver(const TableNameResolver&) = delete;
  TableNameResolver& operator=(const TableNameResolver&) = delete;

  absl::Status FindTableNamesAndTemporalReferences(
      const ASTStatement& statement);

  absl::Status FindTableNames(const ASTScript& script);

 private:
  using AliasSet = absl::flat_hash_set<std::string>;  // Always lowercase.

  // RAII helper that saves and restores `visible_aliases_` and
  // `external_visible_aliases_` (moving them back on destruction).
  class AliasScope {
   public:
    // Saves the current aliases and installs `visible` and `external`.
    AliasScope(TableNameResolver* resolver, AliasSet visible, AliasSet external)
        : resolver_(resolver),
          saved_visible_(std::move(resolver->visible_aliases_)),
          saved_external_(std::move(resolver->external_visible_aliases_)) {
      resolver_->visible_aliases_ = std::move(visible);
      resolver_->external_visible_aliases_ = std::move(external);
    }

    // Saves a copy of the current aliases without modifying them.
    explicit AliasScope(TableNameResolver* resolver)
        : resolver_(resolver),
          saved_visible_(resolver->visible_aliases_),
          saved_external_(resolver->external_visible_aliases_) {}

    AliasScope(const AliasScope&) = delete;
    AliasScope& operator=(const AliasScope&) = delete;

    ~AliasScope() {
      resolver_->visible_aliases_ = std::move(saved_visible_);
      resolver_->external_visible_aliases_ = std::move(saved_external_);
    }

    const AliasSet& saved_visible() const { return saved_visible_; }
    const AliasSet& saved_external() const { return saved_external_; }

   private:
    TableNameResolver* resolver_;
    AliasSet saved_visible_;
    AliasSet saved_external_;
  };

  absl::Status DefaultVisit(const ASTNode* node, std::any& output) override;

  // Statement visitors for statements requiring custom table-path extraction,
  // scoping, feature/kind checks, or subtree skipping. All other SQL statements
  // are handled generically in DefaultVisit via GetStatementKind().
  absl::Status VisitASTSubpipelineStatement(
      const ASTSubpipelineStatement* statement, std::any& output) override;
  absl::Status VisitASTHintedStatement(const ASTHintedStatement* statement,
                                       std::any& output) override;
  absl::Status VisitASTStatementWithPipeOperators(
      const ASTStatementWithPipeOperators* statement,
      std::any& output) override;
  absl::Status VisitASTCreateIndexStatement(
      const ASTCreateIndexStatement* statement, std::any& output) override;
  absl::Status VisitASTAlterIndexStatement(
      const ASTAlterIndexStatement* statement, std::any& output) override;
  absl::Status VisitASTCreateExternalSchemaStatement(
      const ASTCreateExternalSchemaStatement* statement,
      std::any& output) override;
  absl::Status VisitASTCreateLiveTableStatement(
      const ASTCreateLiveTableStatement* statement, std::any& output) override;
  absl::Status VisitASTCreateTableStatement(
      const ASTCreateTableStatement* statement, std::any& output) override;
  absl::Status VisitASTCreateModelStatement(
      const ASTCreateModelStatement* statement, std::any& output) override;
  absl::Status VisitASTCreateViewStatement(
      const ASTCreateViewStatement* statement, std::any& output) override;
  absl::Status VisitASTCreateMaterializedViewStatement(
      const ASTCreateMaterializedViewStatement* statement,
      std::any& output) override;
  absl::Status VisitASTCreateApproxViewStatement(
      const ASTCreateApproxViewStatement* statement, std::any& output) override;
  absl::Status VisitASTCreatePrivilegeRestrictionStatement(
      const ASTCreatePrivilegeRestrictionStatement* statement,
      std::any& output) override;
  absl::Status VisitASTCreateRowAccessPolicyStatement(
      const ASTCreateRowAccessPolicyStatement* statement,
      std::any& output) override;
  absl::Status VisitASTCreateTableFunctionStatement(
      const ASTCreateTableFunctionStatement* statement,
      std::any& output) override;
  absl::Status VisitASTCreateProcedureStatement(
      const ASTCreateProcedureStatement* statement, std::any& output) override;
  absl::Status VisitASTCloneDataStatement(
      const ASTCloneDataStatement* statement, std::any& output) override;
  absl::Status VisitASTExportDataStatement(
      const ASTExportDataStatement* statement, std::any& output) override;
  absl::Status VisitASTDeleteStatement(const ASTDeleteStatement* statement,
                                       std::any& output) override;
  absl::Status VisitASTTruncateStatement(const ASTTruncateStatement* statement,
                                         std::any& output) override;
  absl::Status VisitASTDropPrivilegeRestrictionStatement(
      const ASTDropPrivilegeRestrictionStatement* statement,
      std::any& output) override;
  absl::Status VisitASTInsertStatement(const ASTInsertStatement* statement,
                                       std::any& output) override;
  absl::Status VisitASTUpdateStatement(const ASTUpdateStatement* statement,
                                       std::any& output) override;
  absl::Status VisitASTMergeStatement(const ASTMergeStatement* statement,
                                      std::any& output) override;
  absl::Status VisitASTAlterPrivilegeRestrictionStatement(
      const ASTAlterPrivilegeRestrictionStatement* statement,
      std::any& output) override;
  absl::Status VisitASTAlterRowAccessPolicyStatement(
      const ASTAlterRowAccessPolicyStatement* statement,
      std::any& output) override;
  absl::Status VisitASTAlterAllRowAccessPoliciesStatement(
      const ASTAlterAllRowAccessPoliciesStatement* statement,
      std::any& output) override;
  absl::Status VisitASTAlterExternalSchemaStatement(
      const ASTAlterExternalSchemaStatement* statement,
      std::any& output) override;
  absl::Status VisitASTAlterTableStatement(
      const ASTAlterTableStatement* statement, std::any& output) override;
  absl::Status VisitASTVariableDeclaration(
      const ASTVariableDeclaration* statement, std::any& output) override;
  absl::Status VisitASTSingleAssignment(const ASTSingleAssignment* statement,
                                        std::any& output) override;
  absl::Status VisitASTAssignmentFromStruct(
      const ASTAssignmentFromStruct* statement, std::any& output) override;
  absl::Status VisitASTRaiseStatement(const ASTRaiseStatement* statement,
                                      std::any& output) override;

  // Query expression visitors.
  absl::Status VisitASTQuery(const ASTQuery* query, std::any& output) override;
  absl::Status VisitASTSelect(const ASTSelect* select,
                              std::any& output) override;
  absl::Status VisitASTSetOperation(const ASTSetOperation* set_operation,
                                    std::any& output) override;
  absl::Status VisitASTAliasedQueryExpression(
      const ASTAliasedQueryExpression* aliased_query,
      std::any& output) override;
  absl::Status VisitASTFromQuery(const ASTFromQuery* from_query,
                                 std::any& output) override;
  absl::Status VisitASTTableClause(const ASTTableClause* table_clause,
                                   std::any& output) override;
  absl::Status VisitASTGqlGraphPatternQuery(
      const ASTGqlGraphPatternQuery* graph_pattern_query,
      std::any& output) override;
  absl::Status VisitASTGqlLinearOpsQuery(
      const ASTGqlLinearOpsQuery* linear_ops_query, std::any& output) override;

  // Table expression visitors.
  absl::Status VisitASTTablePathExpression(
      const ASTTablePathExpression* table_ref, std::any& output) override;
  absl::Status VisitASTGroupRows(const ASTGroupRows* group_rows,
                                 std::any& output) override;
  absl::Status VisitASTJoin(const ASTJoin* join, std::any& output) override;
  absl::Status VisitASTParenthesizedJoin(
      const ASTParenthesizedJoin* parenthesized_join,
      std::any& output) override;
  absl::Status VisitASTTableSubquery(const ASTTableSubquery* table_subquery,
                                     std::any& output) override;
  absl::Status VisitASTTVF(const ASTTVF* tvf, std::any& output) override;
  absl::Status VisitASTCloneDataSource(const ASTCloneDataSource* data_source,
                                       std::any& output) override;
  absl::Status VisitASTCopyDataSource(const ASTCopyDataSource* data_source,
                                      std::any& output) override;
  absl::Status VisitASTGraphTableQuery(const ASTGraphTableQuery* graph_query,
                                       std::any& output) override;

  // Scoping, pipe, and auxiliary table-reference visitors.
  absl::Status VisitASTWithClause(const ASTWithClause* with_clause,
                                  std::any& output) override;
  absl::Status VisitASTSubpipeline(const ASTSubpipeline* subpipeline,
                                   std::any& output) override;
  absl::Status VisitASTPipeAs(const ASTPipeAs* pipe_as,
                              std::any& output) override;
  absl::Status VisitASTPipeCall(const ASTPipeCall* pipe_call,
                                std::any& output) override;
  absl::Status VisitASTPipeIf(const ASTPipeIf* pipe_if,
                              std::any& output) override;
  absl::Status VisitASTPipeSetOperation(
      const ASTPipeSetOperation* set_operation, std::any& output) override;
  absl::Status VisitASTPipeRecursiveUnion(
      const ASTPipeRecursiveUnion* recursive_union, std::any& output) override;
  absl::Status VisitASTForVersionClause(
      const ASTForVersionClause* for_version_clause, std::any& output) override;
  absl::Status VisitASTOnConflictClause(
      const ASTOnConflictClause* on_conflict_clause, std::any& output) override;
  absl::Status VisitASTOptionsList(const ASTOptionsList* options_list,
                                   std::any& output) override;
  absl::Status VisitASTHint(const ASTHint* hint, std::any& output) override;
  absl::Status VisitASTForeignKeyReference(
      const ASTForeignKeyReference* reference, std::any& output) override;
  absl::Status VisitASTGraphElementTable(
      const ASTGraphElementTable* element_table, std::any& output) override;

  // Helpers.
  static bool IsNestedDmlStatement(const ASTStatement* statement);
  static absl::string_view GetImplicitNestedDmlAlias(
      const ASTGeneralizedPathExpression* target_path);
  absl::Status UnsupportedStatementError(const ASTNode* statement) const;
  absl::Status CheckStatementSupported(const ASTStatement* statement,
                                       ResolvedNodeKind kind) const;
  absl::Status VisitNode(const ASTNode* node, std::any& output);
  absl::Status VisitChildrenExcept(const ASTNode* node, std::any& output,
                                   std::initializer_list<const ASTNode*> skip);
  absl::Status VisitChildrenWithAliases(
      const ASTNode* node, std::any& output, AliasSet visible_aliases,
      AliasSet external_visible_aliases,
      std::initializer_list<const ASTNode*> skip = {});
  absl::Status VisitChildrenWithEmptyAliases(
      const ASTNode* node, std::any& output,
      std::initializer_list<const ASTNode*> skip = {});
  absl::Status VisitSimpleSupportedStatement(const ASTStatement* statement,
                                             ResolvedNodeKind kind,
                                             std::any& output);
  absl::Status VisitCreateViewStatementBase(
      const ASTCreateViewStatementBase* statement, ResolvedNodeKind kind,
      const ASTPathExpression* replica_source, std::any& output);
  absl::Status VisitTableDataSource(const ASTTableDataSource* data_source,
                                    std::any& output);
  absl::Status ResolveTablePath(
      const std::vector<std::string>& path,
      const ASTForVersionClause* for_version_clause,
      const ASTAtVersionClause* at_version_clause = nullptr);

  // Adds the value of a STRING literal table reference (FROM 'path' or
  // TABLE 'path') to `string_literal_table_names_`. A literal is never a WITH
  // entry or a TVF argument, so it's always collected. Returns the analyzer's
  // errors if the feature is off or the literal is empty, and an error if the
  // caller doesn't take literal table names.
  absl::Status CollectStringLiteralTableName(
      const ASTStringLiteral* string_literal);

  // Root level SQL statement we are extracting table names or temporal
  // references from.
  const absl::string_view sql_;

  const AnalyzerOptions* analyzer_options_;  // Not owned.

  const bool for_system_time_as_of_feature_enabled_;

  TypeFactory* type_factory_;

  Catalog* catalog_;

  // The set of table names we are building up. Not owned.
  TableNamesSet* table_names_ = nullptr;

  // The set of TVF names we are building up. Not owned.
  TableNamesSet* tvf_names_ = nullptr;

  // The values of the STRING literal table references (FROM 'path') we are
  // building up, or null if the caller doesn't take them, which makes them an
  // error. Not owned.
  StringLiteralTableNamesSet* string_literal_table_names_ = nullptr;

  // The set of temporal table references we are building up. Not owned.
  TableResolutionTimeInfoMap* table_resolution_time_info_map_ = nullptr;

  // True when traversing an ASTScript rather than a standalone ASTStatement.
  bool in_script_ = false;

  // Aliases visible from the enclosing scope (e.g., outer query, DML target, or
  // enclosing query of a pipe operator list), excluding aliases introduced in
  // the current FROM clause or pipeline. Used as the scope for uncorrelated
  // FROM-clause subqueries, parenthesized joins, and TABLE clauses.
  AliasSet external_visible_aliases_;

  // Aliases currently visible in expressions, FROM-clause items, and pipe
  // operators. Inside a FROM clause, starts from `external_visible_aliases_`
  // and grows left-to-right as each table expression adds its alias.
  AliasSet visible_aliases_;

  // Range variables exported by the most recently visited ASTQueryExpression or
  // ASTQuery (e.g., from ASTFromQuery, ASTAliasedQueryExpression, or pipe
  // operators). Consumed by the enclosing ASTQuery or ASTTableSubquery.
  AliasSet exported_aliases_;

  // Aliases visible inside the most recently visited ASTSelect (including its
  // FROM clause), so an enclosing ASTQuery can apply them to its ORDER BY
  // clause.
  std::optional<AliasSet> select_visible_aliases_;

  // The set of local table aliases, including TVF table-valued argument
  // aliases, in-scope WITH aliases, and pipe RECURSIVE UNION aliases.
  AliasSet local_table_aliases_;

  // When inside a CREATE RECURSIVE VIEW statement, the name of the view; such
  // names should be treated similar to a WITH alias and not be considered an
  // external reference. In all other cases, this field is empty.
  std::vector<std::string> recursive_view_name_;
};

absl::Status TableNameResolver::FindTableNamesAndTemporalReferences(
    const ASTStatement& statement) {
  table_names_->clear();
  if (tvf_names_ != nullptr) tvf_names_->clear();
  if (string_literal_table_names_ != nullptr) {
    string_literal_table_names_->clear();
  }
  if (table_resolution_time_info_map_ != nullptr) {
    GOOGLESQL_RET_CHECK_EQ((type_factory_ == nullptr), (catalog_ == nullptr));
    // STRING literal table references have no resolution time info.
    GOOGLESQL_RET_CHECK(string_literal_table_names_ == nullptr);
    table_resolution_time_info_map_->clear();
  }

  in_script_ = false;
  std::any unused_output;
  GOOGLESQL_RETURN_IF_ERROR(statement.Accept(*this, unused_output));
  // Sanity check - these should get popped.
  GOOGLESQL_RET_CHECK(local_table_aliases_.empty());
  GOOGLESQL_RET_CHECK(recursive_view_name_.empty());
  return absl::OkStatus();
}

absl::Status TableNameResolver::FindTableNames(const ASTScript& script) {
  table_names_->clear();
  if (tvf_names_ != nullptr) {
    tvf_names_->clear();
  }
  if (string_literal_table_names_ != nullptr) {
    string_literal_table_names_->clear();
  }

  in_script_ = true;
  std::any unused_output;
  GOOGLESQL_RETURN_IF_ERROR(script.Accept(*this, unused_output));
  // Sanity check - these should get popped.
  GOOGLESQL_RET_CHECK(local_table_aliases_.empty());
  GOOGLESQL_RET_CHECK(recursive_view_name_.empty());
  return absl::OkStatus();
}

absl::Status TableNameResolver::DefaultVisit(const ASTNode* node,
                                             std::any& output) {
  RETURN_ERROR_IF_OUT_OF_STACK_SPACE();
  if (node->IsSqlStatement()) {
    const ResolvedNodeKind kind = GetStatementKind(node->node_kind());
    if (kind == RESOLVED_LITERAL ||
        !analyzer_options_->language().SupportsStatementKind(kind)) {
      return UnsupportedStatementError(node);
    }
    // Statements such as DROP, DESCRIBE, RENAME, GRANT, and REVOKE
    // intentionally do not insert their target table into `table_names_`;
    // engines that need those handle them directly. Nested queries or
    // expressions inside options and clauses are still traversed below.
    return VisitChildrenWithEmptyAliases(node, output);
  }
  if (node->IsScriptStatement() && !in_script_) {
    return UnsupportedStatementError(node);
  }
  return DefaultParseTreeStatusVisitor::DefaultVisit(node, output);
}

bool TableNameResolver::IsNestedDmlStatement(const ASTStatement* statement) {
  return statement->parent() != nullptr &&
         statement->parent()->Is<ASTUpdateItem>();
}

absl::string_view TableNameResolver::GetImplicitNestedDmlAlias(
    const ASTGeneralizedPathExpression* target_path) {
  if (target_path == nullptr) {
    return "";
  }
  if (const ASTPathExpression* path =
          target_path->GetAsOrNull<ASTPathExpression>();
      path != nullptr) {
    return path->last_name()->GetAsStringView();
  }
  if (const ASTDotIdentifier* dot =
          target_path->GetAsOrNull<ASTDotIdentifier>();
      dot != nullptr) {
    return dot->name()->GetAsStringView();
  }
  return "";
}

absl::Status TableNameResolver::UnsupportedStatementError(
    const ASTNode* statement) const {
  return MakeSqlErrorAt(statement)
         << "Statement not supported: " << statement->GetNodeKindString();
}

absl::Status TableNameResolver::CheckStatementSupported(
    const ASTStatement* statement, ResolvedNodeKind kind) const {
  if (!analyzer_options_->language().SupportsStatementKind(kind)) {
    return UnsupportedStatementError(statement);
  }
  return absl::OkStatus();
}

absl::Status TableNameResolver::VisitNode(const ASTNode* node,
                                          std::any& output) {
  if (node == nullptr) {
    return absl::OkStatus();
  }
  RETURN_ERROR_IF_OUT_OF_STACK_SPACE();
  return node->Accept(*this, output);
}

absl::Status TableNameResolver::VisitChildrenExcept(
    const ASTNode* node, std::any& output,
    std::initializer_list<const ASTNode*> skip) {
  RETURN_ERROR_IF_OUT_OF_STACK_SPACE();
  for (int i = 0; i < node->num_children(); ++i) {
    const ASTNode* child = node->child(i);
    if (absl::c_find(skip, child) != skip.end()) {
      continue;
    }
    GOOGLESQL_RETURN_IF_ERROR(child->Accept(*this, output));
  }
  return absl::OkStatus();
}

absl::Status TableNameResolver::VisitChildrenWithAliases(
    const ASTNode* node, std::any& output, AliasSet visible_aliases,
    AliasSet external_visible_aliases,
    std::initializer_list<const ASTNode*> skip) {
  RETURN_ERROR_IF_OUT_OF_STACK_SPACE();
  AliasScope alias_scope(this, std::move(visible_aliases),
                         std::move(external_visible_aliases));
  if (skip.size() == 0) {
    return node->ChildrenAccept(*this, output);
  }
  return VisitChildrenExcept(node, output, skip);
}

absl::Status TableNameResolver::VisitChildrenWithEmptyAliases(
    const ASTNode* node, std::any& output,
    std::initializer_list<const ASTNode*> skip) {
  return VisitChildrenWithAliases(node, output, /*visible_aliases=*/{},
                                  /*external_visible_aliases=*/{}, skip);
}

absl::Status TableNameResolver::VisitSimpleSupportedStatement(
    const ASTStatement* statement, ResolvedNodeKind kind, std::any& output) {
  GOOGLESQL_RETURN_IF_ERROR(CheckStatementSupported(statement, kind));
  return VisitChildrenWithEmptyAliases(statement, output);
}

// --- Statement visitors ---

absl::Status TableNameResolver::VisitASTSubpipelineStatement(
    const ASTSubpipelineStatement* statement, std::any& output) {
  GOOGLESQL_RETURN_IF_ERROR(
      CheckStatementSupported(statement, RESOLVED_SUBPIPELINE_STMT));
  AliasSet visible_aliases;
  const Table* input_table =
      analyzer_options_->default_table_for_subpipeline_stmt();
  if (input_table != nullptr) {
    // The input table is scanned and available as a range variable.
    visible_aliases.insert(absl::AsciiStrToLower(input_table->Name()));

    // We don't have a FullName() that returns a path so we have to split it
    // on the dots. This isn't correct if there are embedded dots, but it's the
    // best we have right now.
    std::vector<std::string> table_path =
        absl::StrSplit(input_table->FullName(), '.');
    googlesql_base::InsertIfNotPresent(table_names_, table_path);
  }
  return VisitChildrenWithAliases(statement, output, std::move(visible_aliases),
                                  /*external_visible_aliases=*/{});
}

absl::Status TableNameResolver::VisitASTHintedStatement(
    const ASTHintedStatement* statement, std::any& output) {
  RETURN_ERROR_IF_OUT_OF_STACK_SPACE();
  // Visit the wrapped statement first so unsupported statement errors are
  // returned before traversing hints.
  GOOGLESQL_RETURN_IF_ERROR(VisitNode(statement->statement(), output));
  return VisitChildrenExcept(statement, output, {statement->statement()});
}

absl::Status TableNameResolver::VisitASTStatementWithPipeOperators(
    const ASTStatementWithPipeOperators* statement, std::any& output) {
  GOOGLESQL_RETURN_IF_ERROR(CheckStatementSupported(
      statement, RESOLVED_STATEMENT_WITH_PIPE_OPERATORS_STMT));
  // The pipe operator suffix is not analyzed with the statement (it is stored
  // as raw SQL in ResolvedStatementWithPipeOperatorsStmt), so skip it.
  return VisitChildrenExcept(statement, output,
                             {statement->pipe_operator_suffix()});
}

absl::Status TableNameResolver::VisitASTCreateIndexStatement(
    const ASTCreateIndexStatement* statement, std::any& output) {
  GOOGLESQL_RETURN_IF_ERROR(
      CheckStatementSupported(statement, RESOLVED_CREATE_INDEX_STMT));
  googlesql_base::InsertIfNotPresent(table_names_,
                          statement->table_name()->ToIdentifierVector());
  return VisitChildrenWithEmptyAliases(statement, output);
}

absl::Status TableNameResolver::VisitASTAlterIndexStatement(
    const ASTAlterIndexStatement* statement, std::any& output) {
  GOOGLESQL_RETURN_IF_ERROR(
      CheckStatementSupported(statement, RESOLVED_ALTER_INDEX_STMT));
  if (statement->table_name() != nullptr) {
    googlesql_base::InsertIfNotPresent(table_names_,
                            statement->table_name()->ToIdentifierVector());
  }
  return VisitChildrenWithEmptyAliases(statement, output);
}

absl::Status TableNameResolver::VisitASTCreateExternalSchemaStatement(
    const ASTCreateExternalSchemaStatement* statement, std::any& output) {
  if (!analyzer_options_->language().LanguageFeatureEnabled(
          FEATURE_EXTERNAL_SCHEMA_DDL)) {
    return UnsupportedStatementError(statement);
  }
  return VisitSimpleSupportedStatement(
      statement, RESOLVED_CREATE_EXTERNAL_SCHEMA_STMT, output);
}

absl::Status TableNameResolver::VisitASTCreateLiveTableStatement(
    const ASTCreateLiveTableStatement* statement, std::any& output) {
  const ResolvedNodeKind kind = statement->query() == nullptr
                                    ? RESOLVED_CREATE_LIVE_TABLE_STMT
                                    : RESOLVED_CREATE_LIVE_TABLE_AS_SELECT_STMT;
  return VisitSimpleSupportedStatement(statement, kind, output);
}

absl::Status TableNameResolver::VisitASTCreateTableStatement(
    const ASTCreateTableStatement* statement, std::any& output) {
  if (statement->query() == nullptr) {
    // Allow FEATURE_PIPE_CREATE_TABLE because pipe CREATE TABLE reaches here
    // even when RESOLVED_CREATE_TABLE_STMT is not supported.
    if (!analyzer_options_->language().SupportsStatementKind(
            RESOLVED_CREATE_TABLE_STMT) &&
        !analyzer_options_->language().LanguageFeatureEnabled(
            FEATURE_PIPE_CREATE_TABLE)) {
      return UnsupportedStatementError(statement);
    }
  } else {
    GOOGLESQL_RETURN_IF_ERROR(CheckStatementSupported(
        statement, RESOLVED_CREATE_TABLE_AS_SELECT_STMT));
  }

  if (statement->like_table_name() != nullptr) {
    googlesql_base::InsertIfNotPresent(table_names_,
                            statement->like_table_name()->ToIdentifierVector());
  }
  return VisitChildrenWithEmptyAliases(statement, output);
}

absl::Status TableNameResolver::VisitASTCreateModelStatement(
    const ASTCreateModelStatement* statement, std::any& output) {
  GOOGLESQL_RETURN_IF_ERROR(
      CheckStatementSupported(statement, RESOLVED_CREATE_MODEL_STMT));
  if (!analyzer_options_->language().LanguageFeatureEnabled(
          FEATURE_CREATE_MODEL_WITH_ALIASED_QUERY_LIST) &&
      statement->aliased_query_list() != nullptr) {
    return VisitChildrenWithEmptyAliases(statement, output,
                                         {statement->aliased_query_list()});
  }
  return VisitChildrenWithEmptyAliases(statement, output);
}

absl::Status TableNameResolver::VisitCreateViewStatementBase(
    const ASTCreateViewStatementBase* statement, ResolvedNodeKind kind,
    const ASTPathExpression* replica_source, std::any& output) {
  GOOGLESQL_RETURN_IF_ERROR(CheckStatementSupported(statement, kind));
  AliasScope alias_scope(this, /*visible=*/{}, /*external=*/{});
  std::vector<std::string> saved_recursive_view_name =
      std::move(recursive_view_name_);
  recursive_view_name_.clear();
  absl::Cleanup restore = [&] {
    recursive_view_name_ = std::move(saved_recursive_view_name);
  };

  // OPTIONS and column options resolve against the catalog outside the
  // recursive view scope, so visit them before setting `recursive_view_name_`.
  GOOGLESQL_RETURN_IF_ERROR(VisitChildrenExcept(statement, output, {statement->query()}));
  if (statement->recursive()) {
    recursive_view_name_ = statement->name()->ToIdentifierVector();
  }
  GOOGLESQL_RETURN_IF_ERROR(VisitNode(statement->query(), output));
  if (replica_source != nullptr) {
    GOOGLESQL_RETURN_IF_ERROR(ResolveTablePath(replica_source->ToIdentifierVector(),
                                     /*for_version_clause=*/nullptr));
  }
  return absl::OkStatus();
}

absl::Status TableNameResolver::VisitASTCreateViewStatement(
    const ASTCreateViewStatement* statement, std::any& output) {
  return VisitCreateViewStatementBase(statement, RESOLVED_CREATE_VIEW_STMT,
                                      /*replica_source=*/nullptr, output);
}

absl::Status TableNameResolver::VisitASTCreateMaterializedViewStatement(
    const ASTCreateMaterializedViewStatement* statement, std::any& output) {
  return VisitCreateViewStatementBase(statement,
                                      RESOLVED_CREATE_MATERIALIZED_VIEW_STMT,
                                      statement->replica_source(), output);
}

absl::Status TableNameResolver::VisitASTCreateApproxViewStatement(
    const ASTCreateApproxViewStatement* statement, std::any& output) {
  return VisitCreateViewStatementBase(statement,
                                      RESOLVED_CREATE_APPROX_VIEW_STMT,
                                      /*replica_source=*/nullptr, output);
}

absl::Status TableNameResolver::VisitASTCreatePrivilegeRestrictionStatement(
    const ASTCreatePrivilegeRestrictionStatement* statement, std::any& output) {
  GOOGLESQL_RETURN_IF_ERROR(CheckStatementSupported(
      statement, RESOLVED_CREATE_PRIVILEGE_RESTRICTION_STMT));
  googlesql_base::InsertIfNotPresent(table_names_,
                          statement->name_path()->ToIdentifierVector());
  return VisitChildrenWithEmptyAliases(statement, output);
}

absl::Status TableNameResolver::VisitASTCreateRowAccessPolicyStatement(
    const ASTCreateRowAccessPolicyStatement* statement, std::any& output) {
  GOOGLESQL_RETURN_IF_ERROR(CheckStatementSupported(
      statement, RESOLVED_CREATE_ROW_ACCESS_POLICY_STMT));
  std::vector<std::string> path =
      statement->target_path()->ToIdentifierVector();
  googlesql_base::InsertIfNotPresent(table_names_, path);
  AliasSet visible_aliases;
  if (!path.empty()) {
    visible_aliases.insert(absl::AsciiStrToLower(path.back()));
  }
  return VisitChildrenWithAliases(statement, output, std::move(visible_aliases),
                                  /*external_visible_aliases=*/{});
}

absl::Status TableNameResolver::VisitASTCreateTableFunctionStatement(
    const ASTCreateTableFunctionStatement* statement, std::any& output) {
  GOOGLESQL_RETURN_IF_ERROR(
      CheckStatementSupported(statement, RESOLVED_CREATE_TABLE_FUNCTION_STMT));
  GOOGLESQL_RET_CHECK(local_table_aliases_.empty());
  AliasScope alias_scope(this, /*visible=*/{}, /*external=*/{});
  absl::Cleanup clear_aliases = [&] { local_table_aliases_.clear(); };

  // OPTIONS and parameter defaults resolve against the catalog before the TVF's
  // table parameters enter scope.
  GOOGLESQL_RETURN_IF_ERROR(VisitChildrenExcept(statement, output, {statement->query()}));
  if (statement->query() == nullptr) {
    return absl::OkStatus();
  }
  for (const ASTFunctionParameter* const parameter :
       statement->function_declaration()->parameters()->parameter_entries()) {
    if (parameter->name() == nullptr) {
      continue;
    }
    // If it's a non-templated table parameter or is ANY TABLE then it is a
    // name that we should ignore.
    if (parameter->IsTableParameter() ||
        (parameter->IsTemplated() &&
         parameter->templated_parameter_type()->kind() ==
             ASTTemplatedParameterType::ANY_TABLE)) {
      googlesql_base::InsertIfNotPresent(
          &local_table_aliases_,
          absl::AsciiStrToLower(parameter->name()->GetAsStringView()));
    }
  }
  return VisitNode(statement->query(), output);
}

absl::Status TableNameResolver::VisitASTCreateProcedureStatement(
    const ASTCreateProcedureStatement* statement, std::any& output) {
  GOOGLESQL_RETURN_IF_ERROR(
      CheckStatementSupported(statement, RESOLVED_CREATE_PROCEDURE_STMT));
  // Procedure bodies are not analyzed during CREATE PROCEDURE; skip `body()`
  // while still traversing options and other clauses.
  return VisitChildrenWithEmptyAliases(statement, output, {statement->body()});
}

absl::Status TableNameResolver::VisitASTCloneDataStatement(
    const ASTCloneDataStatement* statement, std::any& output) {
  GOOGLESQL_RETURN_IF_ERROR(CheckStatementSupported(statement, RESOLVED_CLONE_DATA_STMT));
  googlesql_base::InsertIfNotPresent(table_names_,
                          statement->target_path()->ToIdentifierVector());
  return VisitChildrenWithEmptyAliases(statement, output);
}

absl::Status TableNameResolver::VisitASTExportDataStatement(
    const ASTExportDataStatement* statement, std::any& output) {
  // Pipe EXPORT DATA (`|> EXPORT DATA`) wraps an ASTExportDataStatement inside
  // ASTPipeExportData and is allowed without RESOLVED_EXPORT_DATA_STMT.
  const bool in_pipe_export_data = statement->parent() != nullptr &&
                                   statement->parent()->Is<ASTPipeExportData>();
  if (!in_pipe_export_data) {
    GOOGLESQL_RETURN_IF_ERROR(
        CheckStatementSupported(statement, RESOLVED_EXPORT_DATA_STMT));
  }
  return VisitChildrenWithEmptyAliases(statement, output);
}

absl::Status TableNameResolver::VisitASTDeleteStatement(
    const ASTDeleteStatement* statement, std::any& output) {
  if (IsNestedDmlStatement(statement)) {
    // Nested DELETE targets an array column of the outer DML table rather than
    // a catalog table, and retains outer visible aliases.
    AliasScope alias_scope(this, visible_aliases_, visible_aliases_);
    const absl::string_view alias =
        statement->alias() != nullptr
            ? statement->alias()->GetAsStringView()
            : GetImplicitNestedDmlAlias(statement->target_path());
    if (!alias.empty()) {
      googlesql_base::InsertIfNotPresent(&visible_aliases_, absl::AsciiStrToLower(alias));
    }
    return statement->ChildrenAccept(*this, output);
  }

  GOOGLESQL_RETURN_IF_ERROR(CheckStatementSupported(statement, RESOLVED_DELETE_STMT));
  GOOGLESQL_ASSIGN_OR_RETURN(const ASTPathExpression* path_expr,
                   statement->GetTargetPathForNonNested());
  std::vector<std::string> path = path_expr->ToIdentifierVector();
  googlesql_base::InsertIfNotPresent(table_names_, path);

  AliasScope alias_scope(this, /*visible=*/{}, /*external=*/{});

  // Visit USING clause before adding the target alias: the analyzer resolves
  // USING against an empty scope, and its aliases are then visible in WHERE,
  // RETURNING, etc.
  GOOGLESQL_RETURN_IF_ERROR(VisitNode(statement->using_clause(), output));

  const absl::string_view alias = statement->alias() == nullptr
                                      ? path.back()
                                      : statement->alias()->GetAsStringView();
  googlesql_base::InsertIfNotPresent(&visible_aliases_, absl::AsciiStrToLower(alias));
  return VisitChildrenExcept(statement, output, {statement->using_clause()});
}

absl::Status TableNameResolver::VisitASTTruncateStatement(
    const ASTTruncateStatement* statement, std::any& output) {
  GOOGLESQL_RETURN_IF_ERROR(CheckStatementSupported(statement, RESOLVED_TRUNCATE_STMT));
  GOOGLESQL_ASSIGN_OR_RETURN(const ASTPathExpression* path_expr,
                   statement->GetTargetPathForNonNested());
  std::vector<std::string> path = path_expr->ToIdentifierVector();
  googlesql_base::InsertIfNotPresent(table_names_, path);

  AliasSet visible_aliases = {absl::AsciiStrToLower(path.back())};
  return VisitChildrenWithAliases(statement, output, std::move(visible_aliases),
                                  /*external_visible_aliases=*/{});
}

absl::Status TableNameResolver::VisitASTDropPrivilegeRestrictionStatement(
    const ASTDropPrivilegeRestrictionStatement* statement, std::any& output) {
  GOOGLESQL_RETURN_IF_ERROR(CheckStatementSupported(
      statement, RESOLVED_DROP_PRIVILEGE_RESTRICTION_STMT));
  googlesql_base::InsertIfNotPresent(table_names_,
                          statement->name_path()->ToIdentifierVector());
  return VisitChildrenWithEmptyAliases(statement, output);
}

absl::Status TableNameResolver::VisitASTInsertStatement(
    const ASTInsertStatement* statement, std::any& output) {
  if (IsNestedDmlStatement(statement)) {
    // Nested INSERT targets an array column of the outer DML table rather than
    // a catalog table, and retains outer visible aliases.
    return VisitChildrenWithAliases(statement, output, visible_aliases_,
                                    visible_aliases_);
  }

  // Pipe INSERT (`|> INSERT INTO ...`) wraps an ASTInsertStatement inside
  // ASTPipeInsert and is allowed without RESOLVED_INSERT_STMT.
  const bool in_pipe_insert = statement->parent() != nullptr &&
                              statement->parent()->Is<ASTPipeInsert>();
  if (!in_pipe_insert) {
    GOOGLESQL_RETURN_IF_ERROR(CheckStatementSupported(statement, RESOLVED_INSERT_STMT));
  }

  GOOGLESQL_ASSIGN_OR_RETURN(const ASTPathExpression* path_expr,
                   statement->GetTargetPathForNonNested());
  std::vector<std::string> path = path_expr->ToIdentifierVector();
  googlesql_base::InsertIfNotPresent(table_names_, path);

  AliasScope alias_scope(this, /*visible=*/{}, /*external=*/{});

  // Visit input clauses (column_list, rows, query, etc.) with empty aliases
  // because they cannot reference the target table alias or pipe input aliases.
  GOOGLESQL_RETURN_IF_ERROR(VisitChildrenExcept(
      statement, output, {statement->returning(), statement->on_conflict()}));

  // The target table's implicit alias is visible in THEN RETURN and ON CONFLICT
  // clauses.
  googlesql_base::InsertIfNotPresent(&visible_aliases_,
                          absl::AsciiStrToLower(path.back()));
  GOOGLESQL_RETURN_IF_ERROR(VisitNode(statement->returning(), output));
  return VisitNode(statement->on_conflict(), output);
}

absl::Status TableNameResolver::VisitASTUpdateStatement(
    const ASTUpdateStatement* statement, std::any& output) {
  if (IsNestedDmlStatement(statement)) {
    // Nested UPDATE targets an array column of the outer DML table rather than
    // a catalog table, and retains outer visible aliases.
    AliasScope alias_scope(this, visible_aliases_, visible_aliases_);
    const absl::string_view alias =
        statement->alias() != nullptr
            ? statement->alias()->GetAsStringView()
            : GetImplicitNestedDmlAlias(statement->target_path());
    if (!alias.empty()) {
      googlesql_base::InsertIfNotPresent(&visible_aliases_, absl::AsciiStrToLower(alias));
    }
    return statement->ChildrenAccept(*this, output);
  }

  GOOGLESQL_RETURN_IF_ERROR(CheckStatementSupported(statement, RESOLVED_UPDATE_STMT));
  GOOGLESQL_ASSIGN_OR_RETURN(const ASTPathExpression* path_expr,
                   statement->GetTargetPathForNonNested());
  const std::vector<std::string> path = path_expr->ToIdentifierVector();
  googlesql_base::InsertIfNotPresent(table_names_, path);

  AliasScope alias_scope(this, /*visible=*/{}, /*external=*/{});

  // Visit FROM clause before adding the target alias: the analyzer resolves
  // FROM against an empty scope, and its aliases are then visible in WHERE,
  // update items, RETURNING, etc.
  GOOGLESQL_RETURN_IF_ERROR(VisitNode(statement->from_clause(), output));

  const absl::string_view alias = statement->alias() == nullptr
                                      ? path.back()
                                      : statement->alias()->GetAsStringView();
  googlesql_base::InsertIfNotPresent(&visible_aliases_, absl::AsciiStrToLower(alias));
  return VisitChildrenExcept(statement, output, {statement->from_clause()});
}

absl::Status TableNameResolver::VisitASTMergeStatement(
    const ASTMergeStatement* statement, std::any& output) {
  GOOGLESQL_RETURN_IF_ERROR(CheckStatementSupported(statement, RESOLVED_MERGE_STMT));
  const std::vector<std::string> path =
      statement->target_path()->ToIdentifierVector();
  googlesql_base::InsertIfNotPresent(table_names_, path);

  AliasScope alias_scope(this, /*visible=*/{}, /*external=*/{});

  // Visit the source table_expression before adding the target alias: the
  // analyzer resolves the source against an empty scope, and its aliases are
  // then visible in the merge condition and WHEN clauses.
  GOOGLESQL_RETURN_IF_ERROR(VisitNode(statement->table_expression(), output));

  const absl::string_view alias = statement->alias() == nullptr
                                      ? path.back()
                                      : statement->alias()->GetAsStringView();
  googlesql_base::InsertIfNotPresent(&visible_aliases_, absl::AsciiStrToLower(alias));
  return VisitChildrenExcept(statement, output,
                             {statement->table_expression()});
}

absl::Status TableNameResolver::VisitASTAlterPrivilegeRestrictionStatement(
    const ASTAlterPrivilegeRestrictionStatement* statement, std::any& output) {
  GOOGLESQL_RETURN_IF_ERROR(CheckStatementSupported(
      statement, RESOLVED_ALTER_PRIVILEGE_RESTRICTION_STMT));
  googlesql_base::InsertIfNotPresent(table_names_,
                          statement->path()->ToIdentifierVector());
  return VisitChildrenWithEmptyAliases(statement, output);
}

absl::Status TableNameResolver::VisitASTAlterRowAccessPolicyStatement(
    const ASTAlterRowAccessPolicyStatement* statement, std::any& output) {
  GOOGLESQL_RETURN_IF_ERROR(CheckStatementSupported(
      statement, RESOLVED_ALTER_ROW_ACCESS_POLICY_STMT));
  std::vector<std::string> path = statement->path()->ToIdentifierVector();
  googlesql_base::InsertIfNotPresent(table_names_, path);
  AliasSet visible_aliases;
  if (!path.empty()) {
    visible_aliases.insert(absl::AsciiStrToLower(path.back()));
  }
  return VisitChildrenWithAliases(statement, output, std::move(visible_aliases),
                                  /*external_visible_aliases=*/{});
}

absl::Status TableNameResolver::VisitASTAlterAllRowAccessPoliciesStatement(
    const ASTAlterAllRowAccessPoliciesStatement* statement, std::any& output) {
  GOOGLESQL_RETURN_IF_ERROR(CheckStatementSupported(
      statement, RESOLVED_ALTER_ALL_ROW_ACCESS_POLICIES_STMT));
  googlesql_base::InsertIfNotPresent(table_names_,
                          statement->table_name_path()->ToIdentifierVector());
  return VisitChildrenWithEmptyAliases(statement, output);
}

absl::Status TableNameResolver::VisitASTAlterExternalSchemaStatement(
    const ASTAlterExternalSchemaStatement* statement, std::any& output) {
  if (!analyzer_options_->language().LanguageFeatureEnabled(
          FEATURE_EXTERNAL_SCHEMA_DDL)) {
    return UnsupportedStatementError(statement);
  }
  return VisitSimpleSupportedStatement(
      statement, RESOLVED_ALTER_EXTERNAL_SCHEMA_STMT, output);
}

absl::Status TableNameResolver::VisitASTAlterTableStatement(
    const ASTAlterTableStatement* statement, std::any& output) {
  if (!analyzer_options_->language().SupportsStatementKind(
          RESOLVED_ALTER_TABLE_SET_OPTIONS_STMT) &&
      !analyzer_options_->language().SupportsStatementKind(
          RESOLVED_ALTER_TABLE_STMT)) {
    return UnsupportedStatementError(statement);
  }
  // The altered table name is intentionally not inserted into `table_names_`.
  // Foreign keys and options are visited automatically via ChildrenAccept.
  return VisitChildrenWithEmptyAliases(statement, output);
}

absl::Status TableNameResolver::VisitASTVariableDeclaration(
    const ASTVariableDeclaration* statement, std::any& output) {
  return VisitChildrenWithEmptyAliases(statement, output);
}

absl::Status TableNameResolver::VisitASTSingleAssignment(
    const ASTSingleAssignment* statement, std::any& output) {
  if (!in_script_) {
    GOOGLESQL_RETURN_IF_ERROR(
        CheckStatementSupported(statement, RESOLVED_ASSIGNMENT_STMT));
  }
  return VisitChildrenWithEmptyAliases(statement, output);
}

absl::Status TableNameResolver::VisitASTAssignmentFromStruct(
    const ASTAssignmentFromStruct* statement, std::any& output) {
  if (!in_script_) {
    GOOGLESQL_RETURN_IF_ERROR(
        CheckStatementSupported(statement, RESOLVED_ASSIGNMENT_STMT));
  }
  return VisitChildrenWithEmptyAliases(statement, output);
}

absl::Status TableNameResolver::VisitASTRaiseStatement(
    const ASTRaiseStatement* statement, std::any& output) {
  return VisitChildrenWithEmptyAliases(statement, output);
}

// --- Query expression visitors ---

absl::Status TableNameResolver::VisitASTWithClause(
    const ASTWithClause* with_clause, std::any& output) {
  RETURN_ERROR_IF_OUT_OF_STACK_SPACE();
  // CTE queries see the enclosing query's external aliases, not pipe-input
  // aliases introduced before a `|> WITH`. Newly added CTE names stay in
  // `local_table_aliases_` until the enclosing ASTQuery or ASTSubpipeline
  // restores it.
  AliasScope alias_scope(this, external_visible_aliases_,
                         external_visible_aliases_);

  if (with_clause->recursive()) {
    // In WITH RECURSIVE, any entry can access an alias defined in any other
    // entry, regardless of declaration order.
    for (const ASTWithClauseEntry* entry : with_clause->entries()) {
      if (entry->aliased_query() != nullptr) {
        googlesql_base::InsertIfNotPresent(
            &local_table_aliases_,
            absl::AsciiStrToLower(
                entry->aliased_query()->alias()->GetAsStringView()));
      }
    }
    return with_clause->ChildrenAccept(*this, output);
  }

  // In non-recursive WITH, entries can only access WITH aliases defined in
  // prior entries.
  for (int i = 0; i < with_clause->num_children(); ++i) {
    const ASTNode* child = with_clause->child(i);
    GOOGLESQL_RETURN_IF_ERROR(child->Accept(*this, output));
    if (const ASTWithClauseEntry* entry =
            child->GetAsOrNull<ASTWithClauseEntry>();
        entry != nullptr && entry->aliased_query() != nullptr) {
      googlesql_base::InsertIfNotPresent(
          &local_table_aliases_,
          absl::AsciiStrToLower(
              entry->aliased_query()->alias()->GetAsStringView()));
    }
  }
  return absl::OkStatus();
}

absl::Status TableNameResolver::VisitASTQuery(const ASTQuery* query,
                                              std::any& output) {
  RETURN_ERROR_IF_OUT_OF_STACK_SPACE();

  // Both WITH and the query expression resolve against the outer visible
  // aliases.
  AliasScope alias_scope(this, visible_aliases_, visible_aliases_);
  const AliasSet& outer_visible_aliases = alias_scope.saved_visible();

  // Only save/restore `local_table_aliases_` when this query can introduce
  // CTEs or pipe-local aliases.
  std::optional<AliasSet> saved_local_table_aliases;
  if (query->with_clause() != nullptr || !query->pipe_operator_list().empty()) {
    saved_local_table_aliases = local_table_aliases_;
  }
  std::optional<AliasSet> outer_select_visible_aliases =
      std::move(select_visible_aliases_);
  select_visible_aliases_.reset();

  absl::Cleanup restore_query_state = [&] {
    if (saved_local_table_aliases.has_value()) {
      local_table_aliases_ = std::move(*saved_local_table_aliases);
    }
    select_visible_aliases_ = std::move(outer_select_visible_aliases);
  };

  if (query->with_clause() != nullptr) {
    GOOGLESQL_RETURN_IF_ERROR(VisitNode(query->with_clause(), output));
  }

  exported_aliases_.clear();
  GOOGLESQL_RETURN_IF_ERROR(VisitNode(query->query_expr(), output));

  AliasSet local_visible_aliases = outer_visible_aliases;
  // Nested parenthesized ASTQuery expressions without an alias do not export
  // inner aliases.
  if (!query->query_expr()->Is<ASTQuery>()) {
    local_visible_aliases.insert(exported_aliases_.begin(),
                                 exported_aliases_.end());
  }

  if (query->order_by() != nullptr) {
    // When the query expression is a SELECT, its FROM-clause aliases are
    // visible in ORDER BY.
    if (query->query_expr()->Is<ASTSelect>() &&
        select_visible_aliases_.has_value()) {
      visible_aliases_ = std::move(*select_visible_aliases_);
    } else {
      visible_aliases_ = outer_visible_aliases;
    }
    GOOGLESQL_RETURN_IF_ERROR(VisitNode(query->order_by(), output));
    visible_aliases_ = outer_visible_aliases;
  }

  // Visit any other non-pipe children (e.g., limit_offset, lock_mode, or any
  // future ASTQuery children).
  for (int i = 0; i < query->num_children(); ++i) {
    const ASTNode* child = query->child(i);
    if (child == query->with_clause() || child == query->query_expr() ||
        child == query->order_by() ||
        child->GetAsOrNull<ASTPipeOperator>() != nullptr) {
      continue;
    }
    GOOGLESQL_RETURN_IF_ERROR(child->Accept(*this, output));
  }

  if (!query->pipe_operator_list().empty()) {
    // Pipe operators see outer aliases as `external_visible_aliases_` and
    // accumulated pipe-input aliases as `visible_aliases_`. Any `|> WITH` CTEs
    // are restored when `restore_query_state` runs.
    external_visible_aliases_ = outer_visible_aliases;
    visible_aliases_ = std::move(local_visible_aliases);
    for (const ASTPipeOperator* pipe_operator : query->pipe_operator_list()) {
      GOOGLESQL_RETURN_IF_ERROR(VisitNode(pipe_operator, output));
    }
    local_visible_aliases = std::move(visible_aliases_);
  }

  exported_aliases_ = std::move(local_visible_aliases);
  return absl::OkStatus();
}

absl::Status TableNameResolver::VisitASTSelect(const ASTSelect* select,
                                               std::any& output) {
  RETURN_ERROR_IF_OUT_OF_STACK_SPACE();

  AliasScope alias_scope(this, visible_aliases_, visible_aliases_);
  absl::Cleanup clear_exported = [&] { exported_aliases_.clear(); };

  // Visit FROM first so its aliases are visible in SELECT list, WHERE,
  // GROUP BY, HAVING, QUALIFY, WINDOW, and any future ASTSelect clauses.
  if (select->from_clause() != nullptr) {
    GOOGLESQL_RETURN_IF_ERROR(VisitNode(select->from_clause(), output));
  }
  GOOGLESQL_RETURN_IF_ERROR(VisitChildrenExcept(select, output, {select->from_clause()}));
  select_visible_aliases_ = std::move(visible_aliases_);
  return absl::OkStatus();
}

absl::Status TableNameResolver::VisitASTSetOperation(
    const ASTSetOperation* set_operation, std::any& output) {
  RETURN_ERROR_IF_OUT_OF_STACK_SPACE();
  AliasScope alias_scope(this);
  absl::Cleanup clear_exported = [&] { exported_aliases_.clear(); };
  return set_operation->ChildrenAccept(*this, output);
}

absl::Status TableNameResolver::VisitASTAliasedQueryExpression(
    const ASTAliasedQueryExpression* aliased_query, std::any& output) {
  RETURN_ERROR_IF_OUT_OF_STACK_SPACE();
  // Ignore aliases exported by the contained query; export only the assigned
  // range variable.
  GOOGLESQL_RETURN_IF_ERROR(aliased_query->ChildrenAccept(*this, output));
  exported_aliases_.clear();
  exported_aliases_.insert(
      absl::AsciiStrToLower(aliased_query->alias()->GetAsStringView()));
  return absl::OkStatus();
}

absl::Status TableNameResolver::VisitASTFromQuery(
    const ASTFromQuery* from_query, std::any& output) {
  RETURN_ERROR_IF_OUT_OF_STACK_SPACE();
  const ASTFromClause* from_clause = from_query->from_clause();
  GOOGLESQL_RET_CHECK(from_clause != nullptr);
  GOOGLESQL_RET_CHECK(from_clause->table_expression() != nullptr);

  AliasScope alias_scope(this, visible_aliases_, visible_aliases_);
  GOOGLESQL_RETURN_IF_ERROR(from_query->ChildrenAccept(*this, output));
  exported_aliases_ = std::move(visible_aliases_);
  return absl::OkStatus();
}

absl::Status TableNameResolver::CollectStringLiteralTableName(
    const ASTStringLiteral* string_literal) {
  GOOGLESQL_RET_CHECK(string_literal != nullptr);
  if (!analyzer_options_->language().LanguageFeatureEnabled(
          FEATURE_STRING_LITERAL_TABLE_REFERENCES)) {
    return MakeSqlErrorAt(string_literal)
           << "String literal table references are not supported";
  }
  if (string_literal_table_names_ == nullptr) {
    // The caller doesn't take literal table names, so fail instead of
    // returning table names that silently omit a table the statement reads.
    return MakeSqlErrorAt(string_literal)
           << "Extracting table names is not supported for string literal "
              "table references";
  }
  const absl::string_view table_literal = string_literal->string_value();
  if (table_literal.empty()) {
    return MakeSqlErrorAt(string_literal)
           << "String literal table reference cannot be empty";
  }
  string_literal_table_names_->insert(std::string(table_literal));
  return absl::OkStatus();
}

absl::Status TableNameResolver::VisitASTTableClause(
    const ASTTableClause* table_clause, std::any& output) {
  RETURN_ERROR_IF_OUT_OF_STACK_SPACE();
  // TABLE 'path' has no range variable, so it adds no alias.
  if (table_clause->string_literal() != nullptr) {
    GOOGLESQL_RETURN_IF_ERROR(
        CollectStringLiteralTableName(table_clause->string_literal()));
  }
  const ASTPathExpression* path_expr =
      table_clause->versioned_table_path() != nullptr
          ? table_clause->versioned_table_path()->path_expr()
          : table_clause->table_path();
  const ASTAtVersionClause* at_version_clause =
      table_clause->versioned_table_path() != nullptr
          ? table_clause->versioned_table_path()->at_version_clause()
          : nullptr;
  if (path_expr != nullptr) {
    std::vector<std::string> path = path_expr->ToIdentifierVector();
    GOOGLESQL_RET_CHECK(!path.empty());
    const std::string first_identifier = absl::AsciiStrToLower(path[0]);
    // Extract a path in a TABLE clause only if it refers to a catalog table:
    // ignore single-part WITH aliases / TVF table arguments (from
    // `local_table_aliases_`) and multi-part paths starting with an outer-scope
    // alias (from `external_visible_aliases_`).
    if ((path != recursive_view_name_) &&
        (path.size() == 1
             ? (!local_table_aliases_.contains(first_identifier))
             : (!external_visible_aliases_.contains(first_identifier)))) {
      GOOGLESQL_RETURN_IF_ERROR(ResolveTablePath(path, /*for_version_clause=*/nullptr,
                                       at_version_clause));
    }
  }

  // Visit children (tvf, table_subquery, partition_by, order_by, etc.) against
  // `external_visible_aliases_` and restore `visible_aliases_` on exit.
  absl::Cleanup clear_exported = [&] { exported_aliases_.clear(); };
  return VisitChildrenWithAliases(table_clause, output,
                                  external_visible_aliases_,
                                  external_visible_aliases_);
}

absl::Status TableNameResolver::VisitASTGqlGraphPatternQuery(
    const ASTGqlGraphPatternQuery* graph_pattern_query, std::any& output) {
  absl::Cleanup clear_exported = [&] { exported_aliases_.clear(); };
  return VisitChildrenWithAliases(graph_pattern_query, output,
                                  external_visible_aliases_,
                                  external_visible_aliases_);
}

absl::Status TableNameResolver::VisitASTGqlLinearOpsQuery(
    const ASTGqlLinearOpsQuery* linear_ops_query, std::any& output) {
  absl::Cleanup clear_exported = [&] { exported_aliases_.clear(); };
  return VisitChildrenWithAliases(linear_ops_query, output,
                                  external_visible_aliases_,
                                  external_visible_aliases_);
}

// --- Table expression visitors ---

absl::Status TableNameResolver::VisitASTTablePathExpression(
    const ASTTablePathExpression* table_ref, std::any& output) {
  RETURN_ERROR_IF_OUT_OF_STACK_SPACE();

  std::string alias;
  if (table_ref->alias() != nullptr) {
    alias = table_ref->alias()->GetAsString();
  }

  if (const ASTStringLiteral* string_literal = table_ref->string_literal();
      string_literal != nullptr) {
    GOOGLESQL_RETURN_IF_ERROR(CollectStringLiteralTableName(string_literal));

    // The range variable is the explicit alias, or the implicit alias derived
    // from the literal, if any. It lets a later path such as `t.array_field`
    // be recognized as a correlated reference rather than a table name.
    if (alias.empty()) {
      alias = DeriveImplicitAliasForStringLiteralTable(
          string_literal->string_value());
    }
  } else if (table_ref->path_expr() != nullptr) {
    const ASTPathExpression* path_expr = table_ref->path_expr();
    std::vector<std::string> path = path_expr->ToIdentifierVector();
    GOOGLESQL_RET_CHECK(!path.empty());

    // Single identifiers are always table names (not range variable
    // references), unless they match a WITH alias or TVF table argument.
    // Multi-part paths whose first identifier matches a visible alias are
    // correlated array paths (e.g., `FROM table AS t1, t1.arraycol`) rather
    // than catalog tables; multi-part paths never resolve to WITH aliases or
    // TVF arguments.
    const std::string first_identifier = absl::AsciiStrToLower(path[0]);
    if ((path != recursive_view_name_) &&
        (path.size() == 1 ? (!local_table_aliases_.contains(first_identifier))
                          : (!visible_aliases_.contains(first_identifier)))) {
      GOOGLESQL_RETURN_IF_ERROR(ResolveTablePath(path, table_ref->for_version_clause(),
                                       table_ref->at_version_clause()));
    }

    if (alias.empty()) {
      alias = path.back();
    }
  }

  if (table_ref->string_literal() != nullptr &&
      !table_ref->postfix_operators().empty()) {
    // As in the analyzer, postfix operators (PIVOT, UNPIVOT, ...) on a STRING
    // literal table see the enclosing scope plus the table's own range
    // variable, not earlier items in the same FROM clause.
    for (int i = 0; i < table_ref->num_children(); ++i) {
      const ASTNode* child = table_ref->child(i);
      if (!absl::c_linear_search(table_ref->postfix_operators(), child)) {
        GOOGLESQL_RETURN_IF_ERROR(VisitNode(child, output));
      }
    }
    AliasSet postfix_visible_aliases = external_visible_aliases_;
    if (!alias.empty()) {
      postfix_visible_aliases.insert(absl::AsciiStrToLower(alias));
    }
    AliasScope alias_scope(this, std::move(postfix_visible_aliases),
                           external_visible_aliases_);
    for (const ASTNode* op : table_ref->postfix_operators()) {
      GOOGLESQL_RETURN_IF_ERROR(VisitNode(op, output));
    }
  } else {
    // Visit all children (unnest_expr, for_version_clause, postfix_operators,
    // hint, etc.). VisitASTForVersionClause and VisitASTHint clear visible
    // aliases to match analyzer scoping, while unnest_expr and
    // postfix_operators see the current `visible_aliases_`.
    GOOGLESQL_RETURN_IF_ERROR(table_ref->ChildrenAccept(*this, output));
  }

  if (!alias.empty()) {
    visible_aliases_.insert(absl::AsciiStrToLower(alias));
  }
  return absl::OkStatus();
}

absl::Status TableNameResolver::VisitASTGroupRows(
    const ASTGroupRows* group_rows, std::any& output) {
  RETURN_ERROR_IF_OUT_OF_STACK_SPACE();
  GOOGLESQL_RETURN_IF_ERROR(group_rows->ChildrenAccept(*this, output));
  if (group_rows->alias() != nullptr) {
    visible_aliases_.insert(
        absl::AsciiStrToLower(group_rows->alias()->GetAsStringView()));
  }
  return absl::OkStatus();
}

absl::Status TableNameResolver::VisitASTJoin(const ASTJoin* join,
                                             std::any& output) {
  RETURN_ERROR_IF_OUT_OF_STACK_SPACE();
  // Visit lhs and rhs first so their aliases are added to `visible_aliases_`
  // before visiting on_clause, clause_list, postfix_operators, etc.
  GOOGLESQL_RETURN_IF_ERROR(VisitNode(join->lhs(), output));
  GOOGLESQL_RETURN_IF_ERROR(VisitNode(join->rhs(), output));
  return VisitChildrenExcept(join, output, {join->lhs(), join->rhs()});
}

absl::Status TableNameResolver::VisitASTParenthesizedJoin(
    const ASTParenthesizedJoin* parenthesized_join, std::any& output) {
  RETURN_ERROR_IF_OUT_OF_STACK_SPACE();
  // Inside parenthesized joins, names from earlier in the enclosing FROM clause
  // are not visible; only `external_visible_aliases_` are. Aliases defined
  // inside the parentheses propagate out afterward.
  AliasSet outer_from_aliases = std::move(visible_aliases_);
  visible_aliases_ = external_visible_aliases_;
  absl::Cleanup restore_aliases = [&] {
    outer_from_aliases.insert(visible_aliases_.begin(), visible_aliases_.end());
    visible_aliases_ = std::move(outer_from_aliases);
  };
  GOOGLESQL_RETURN_IF_ERROR(VisitNode(parenthesized_join->join(), output));
  return VisitChildrenExcept(parenthesized_join, output,
                             {parenthesized_join->join()});
}

absl::Status TableNameResolver::VisitASTTableSubquery(
    const ASTTableSubquery* table_subquery, std::any& output) {
  RETURN_ERROR_IF_OUT_OF_STACK_SPACE();
  AliasSet subquery_exported_aliases;
  {
    AliasScope alias_scope(this,
                           table_subquery->is_lateral()
                               ? visible_aliases_
                               : external_visible_aliases_,
                           external_visible_aliases_);
    exported_aliases_.clear();
    GOOGLESQL_RETURN_IF_ERROR(VisitNode(table_subquery->subquery(), output));
    subquery_exported_aliases = std::move(exported_aliases_);
    GOOGLESQL_RETURN_IF_ERROR(VisitChildrenExcept(table_subquery, output,
                                        {table_subquery->subquery()}));
  }

  if (table_subquery->alias() != nullptr) {
    // If the table subquery has a table alias, that alias becomes visible and
    // aliases from the inner query are hidden.
    googlesql_base::InsertIfNotPresent(
        &visible_aliases_,
        absl::AsciiStrToLower(table_subquery->alias()->GetAsStringView()));
  } else {
    // Otherwise, the inner table aliases propagate out.
    visible_aliases_.insert(subquery_exported_aliases.begin(),
                            subquery_exported_aliases.end());
  }
  return absl::OkStatus();
}

absl::Status TableNameResolver::VisitASTTVF(const ASTTVF* tvf,
                                            std::any& output) {
  RETURN_ERROR_IF_OUT_OF_STACK_SPACE();
  // Record the TVF name if requested.
  if (tvf_names_ != nullptr) {
    googlesql_base::InsertIfNotPresent(tvf_names_, tvf->name()->ToIdentifierVector());
  }

  // Only LATERAL TVF arguments may reference preceding FROM items; non-LATERAL
  // TVF and `|> CALL` arguments resolve against `external_visible_aliases_`.
  {
    const AliasSet& arg_aliases =
        tvf->is_lateral() ? visible_aliases_ : external_visible_aliases_;
    AliasScope alias_scope(this, arg_aliases, arg_aliases);
    for (const ASTTVFArgument* arg : tvf->argument_entries()) {
      GOOGLESQL_RETURN_IF_ERROR(VisitNode(arg, output));
    }
  }

  // Visit remaining children (postfix_operators, hint, etc.) against
  // `external_visible_aliases_`.
  {
    AliasScope alias_scope(this, external_visible_aliases_,
                           external_visible_aliases_);
    for (int i = 0; i < tvf->num_children(); ++i) {
      const ASTNode* child = tvf->child(i);
      if (child->Is<ASTTVFArgument>()) {
        continue;
      }
      GOOGLESQL_RETURN_IF_ERROR(child->Accept(*this, output));
    }
  }

  if (tvf->alias() != nullptr) {
    visible_aliases_.insert(
        absl::AsciiStrToLower(tvf->alias()->GetAsStringView()));
  }
  return absl::OkStatus();
}

absl::Status TableNameResolver::VisitTableDataSource(
    const ASTTableDataSource* data_source, std::any& output) {
  RETURN_ERROR_IF_OUT_OF_STACK_SPACE();
  GOOGLESQL_RETURN_IF_ERROR(
      ResolveTablePath(data_source->path_expr()->ToIdentifierVector(),
                       data_source->for_version_clause()));
  // The data source's implicit alias (its last path name) is visible in its
  // WHERE clause, matching Resolver::ResolveDataSourceForCopyOrClone.
  // VisitASTForVersionClause clears visible aliases for the
  // FOR SYSTEM_TIME AS OF clause.
  AliasSet data_source_aliases = {absl::AsciiStrToLower(
      data_source->path_expr()->last_name()->GetAsStringView())};
  return VisitChildrenWithAliases(data_source, output,
                                  std::move(data_source_aliases),
                                  /*external_visible_aliases=*/{});
}

absl::Status TableNameResolver::VisitASTCloneDataSource(
    const ASTCloneDataSource* data_source, std::any& output) {
  return VisitTableDataSource(data_source, output);
}

absl::Status TableNameResolver::VisitASTCopyDataSource(
    const ASTCopyDataSource* data_source, std::any& output) {
  return VisitTableDataSource(data_source, output);
}

absl::Status TableNameResolver::VisitASTGraphTableQuery(
    const ASTGraphTableQuery* graph_query, std::any& output) {
  RETURN_ERROR_IF_OUT_OF_STACK_SPACE();
  GOOGLESQL_RETURN_IF_ERROR(VisitChildrenWithAliases(graph_query, output,
                                           external_visible_aliases_,
                                           external_visible_aliases_));
  if (graph_query->alias() != nullptr) {
    visible_aliases_.insert(
        absl::AsciiStrToLower(graph_query->alias()->GetAsStringView()));
  }
  return absl::OkStatus();
}

// --- Scoping, pipe, and auxiliary table-reference visitors ---

absl::Status TableNameResolver::VisitASTSubpipeline(
    const ASTSubpipeline* subpipeline, std::any& output) {
  RETURN_ERROR_IF_OUT_OF_STACK_SPACE();
  // Each subpipeline (e.g., FORK, TEE, ABSL_LOG) starts from the aliases visible on
  // its input; any range variables or `|> WITH` CTEs introduced inside it do
  // not escape.
  AliasScope alias_scope(this);
  AliasSet saved_local_table_aliases = local_table_aliases_;
  absl::Cleanup restore_local = [&] {
    local_table_aliases_ = std::move(saved_local_table_aliases);
  };
  return subpipeline->ChildrenAccept(*this, output);
}

absl::Status TableNameResolver::VisitASTPipeAs(const ASTPipeAs* pipe_as,
                                               std::any& output) {
  RETURN_ERROR_IF_OUT_OF_STACK_SPACE();
  GOOGLESQL_RETURN_IF_ERROR(pipe_as->ChildrenAccept(*this, output));
  visible_aliases_.insert(
      absl::AsciiStrToLower(pipe_as->alias()->GetAsStringView()));
  return absl::OkStatus();
}

absl::Status TableNameResolver::VisitASTPipeCall(const ASTPipeCall* pipe_call,
                                                 std::any& output) {
  RETURN_ERROR_IF_OUT_OF_STACK_SPACE();
  // Visit PARTITION BY, ORDER BY, and any other clauses before the TVF so the
  // TVF's output alias is not yet visible in them.
  GOOGLESQL_RETURN_IF_ERROR(VisitChildrenExcept(pipe_call, output, {pipe_call->tvf()}));
  return VisitNode(pipe_call->tvf(), output);
}

absl::Status TableNameResolver::VisitASTPipeIf(const ASTPipeIf* pipe_if,
                                               std::any& output) {
  RETURN_ERROR_IF_OUT_OF_STACK_SPACE();
  // Unlike FORK/TEE/ABSL_LOG, `|> IF` propagates the chosen branch's output aliases
  // to subsequent pipe operators. Since the chosen branch is not known
  // statically, merge aliases across all branches while keeping `|> WITH` CTEs
  // branch-local.
  const AliasSet incoming = visible_aliases_;
  AliasSet merged = incoming;
  auto visit_branch = [&](const ASTSubpipeline* branch) -> absl::Status {
    if (branch == nullptr) {
      return absl::OkStatus();
    }
    AliasSet saved_local = local_table_aliases_;
    visible_aliases_ = incoming;
    absl::Cleanup restore_local = [&] {
      local_table_aliases_ = std::move(saved_local);
    };
    GOOGLESQL_RETURN_IF_ERROR(branch->ChildrenAccept(*this, output));
    merged.insert(visible_aliases_.begin(), visible_aliases_.end());
    return absl::OkStatus();
  };
  for (int i = 0; i < pipe_if->num_children(); ++i) {
    const ASTNode* child = pipe_if->child(i);
    if (const ASTPipeIfCase* if_case = child->GetAsOrNull<ASTPipeIfCase>();
        if_case != nullptr) {
      visible_aliases_ = incoming;
      GOOGLESQL_RETURN_IF_ERROR(
          VisitChildrenExcept(if_case, output, {if_case->subpipeline()}));
      GOOGLESQL_RETURN_IF_ERROR(visit_branch(if_case->subpipeline()));
    } else if (child == pipe_if->else_subpipeline()) {
      GOOGLESQL_RETURN_IF_ERROR(visit_branch(pipe_if->else_subpipeline()));
    } else {
      visible_aliases_ = incoming;
      GOOGLESQL_RETURN_IF_ERROR(child->Accept(*this, output));
    }
  }
  visible_aliases_ = std::move(merged);
  return absl::OkStatus();
}

absl::Status TableNameResolver::VisitASTPipeSetOperation(
    const ASTPipeSetOperation* set_operation, std::any& output) {
  // RHS queries see outer aliases, not pipe-input range variables.
  return VisitChildrenWithAliases(set_operation, output,
                                  external_visible_aliases_,
                                  external_visible_aliases_);
}

absl::Status TableNameResolver::VisitASTPipeRecursiveUnion(
    const ASTPipeRecursiveUnion* recursive_union, std::any& output) {
  RETURN_ERROR_IF_OUT_OF_STACK_SPACE();
  bool inserted = false;
  std::string recursive_alias;
  if (recursive_union->alias() != nullptr) {
    recursive_alias =
        absl::AsciiStrToLower(recursive_union->alias()->GetAsStringView());
    inserted = local_table_aliases_.insert(recursive_alias).second;
  }
  absl::Cleanup erase_alias = [&] {
    if (inserted) {
      local_table_aliases_.erase(recursive_alias);
    }
  };
  // The analyzer resolves the recursive term against an empty outer scope,
  // exposing the recursive alias as both a local table and a range variable
  // inside a recursive subpipeline and for subsequent pipe operators.
  if (recursive_union->input_subquery() != nullptr) {
    GOOGLESQL_RETURN_IF_ERROR(VisitChildrenWithEmptyAliases(recursive_union, output));
  } else {
    AliasSet subpipeline_visible;
    if (!recursive_alias.empty()) {
      subpipeline_visible.insert(recursive_alias);
    }
    GOOGLESQL_RETURN_IF_ERROR(VisitChildrenWithAliases(recursive_union, output,
                                             std::move(subpipeline_visible),
                                             /*external_visible_aliases=*/{}));
  }
  if (!recursive_alias.empty()) {
    visible_aliases_.insert(recursive_alias);
  }
  return absl::OkStatus();
}

absl::Status TableNameResolver::VisitASTForVersionClause(
    const ASTForVersionClause* for_version_clause, std::any& output) {
  // The analyzer resolves FOR SYSTEM_TIME AS OF against an empty NameScope, so
  // no aliases are visible in subqueries inside it.
  return VisitChildrenWithEmptyAliases(for_version_clause, output);
}

absl::Status TableNameResolver::VisitASTOnConflictClause(
    const ASTOnConflictClause* on_conflict_clause, std::any& output) {
  RETURN_ERROR_IF_OUT_OF_STACK_SPACE();
  // ON CONFLICT DO UPDATE exposes the `excluded` pseudo-table alias alongside
  // the target table alias.
  AliasScope alias_scope(this);
  visible_aliases_.insert("excluded");
  return on_conflict_clause->ChildrenAccept(*this, output);
}

absl::Status TableNameResolver::VisitASTOptionsList(
    const ASTOptionsList* options_list, std::any& output) {
  return VisitChildrenWithEmptyAliases(options_list, output);
}

absl::Status TableNameResolver::VisitASTHint(const ASTHint* hint,
                                             std::any& output) {
  return VisitChildrenWithEmptyAliases(hint, output);
}

absl::Status TableNameResolver::VisitASTForeignKeyReference(
    const ASTForeignKeyReference* reference, std::any& output) {
  RETURN_ERROR_IF_OUT_OF_STACK_SPACE();
  googlesql_base::InsertIfNotPresent(table_names_,
                          reference->table_name()->ToIdentifierVector());
  return reference->ChildrenAccept(*this, output);
}

absl::Status TableNameResolver::VisitASTGraphElementTable(
    const ASTGraphElementTable* element_table, std::any& output) {
  RETURN_ERROR_IF_OUT_OF_STACK_SPACE();
  googlesql_base::InsertIfNotPresent(table_names_,
                          element_table->name()->ToIdentifierVector());
  return element_table->ChildrenAccept(*this, output);
}

absl::Status TableNameResolver::ResolveTablePath(
    const std::vector<std::string>& path,
    const ASTForVersionClause* for_version_clause,
    const ASTAtVersionClause* at_version_clause) {
  googlesql_base::InsertIfNotPresent(table_names_, path);
  if (table_resolution_time_info_map_ == nullptr) {
    return absl::OkStatus();
  }
  if (at_version_clause != nullptr) {
    // TODO: Implement Versioned AT on tables.
    return MakeSqlErrorAt(at_version_clause)
           << "AT versioning clause on tables is not supported";
  }
  // Lookup for or insert a set of temporal expressions for 'path'.
  TableResolutionTimeInfo& temporal_expressions_set =
      (*table_resolution_time_info_map_)[path];
  if (for_version_clause != nullptr) {
    switch (for_version_clause->version_type()) {
      // TODO: Implement TIMESTAMP and VERSION property support.
      case ASTForVersionClause::TIMESTAMP:
        return MakeSqlErrorAt(for_version_clause)
               << "FOR TIMESTAMP AS OF is not supported";
      case ASTForVersionClause::VERSION:
        return MakeSqlErrorAt(for_version_clause)
               << "FOR VERSION AS OF is not supported";
      case ASTForVersionClause::SYSTEM_TIME:
        if (!for_system_time_as_of_feature_enabled_) {
          return MakeSqlErrorAt(for_version_clause)
                 << "FOR SYSTEM_TIME AS OF is not supported";
        }
        break;
      case ASTForVersionClause::VERSION_TYPE_UNSPECIFIED:
        GOOGLESQL_RET_CHECK_FAIL() << "Unexpected version_type: "
                         << for_version_clause->version_type();
    }

    const ASTExpression* expr = for_version_clause->expression();
    GOOGLESQL_RET_CHECK(expr != nullptr);
    std::unique_ptr<const AnalyzerOutput> analyzed;

    if (catalog_ != nullptr) {
      GOOGLESQL_RETURN_IF_ERROR(::googlesql::AnalyzeExpressionFromParserAST(
          *expr, *analyzer_options_, sql_, type_factory_, catalog_, &analyzed));
    }
    temporal_expressions_set.exprs.push_back({expr, std::move(analyzed)});
  } else {
    temporal_expressions_set.has_default_resolution_time = true;
  }
  return absl::OkStatus();
}
}  // namespace

absl::Status FindTableNamesAndResolutionTime(
    absl::string_view sql, const ASTStatement& statement,
    const AnalyzerOptions& analyzer_options, TypeFactory* type_factory,
    Catalog* catalog, TableNamesSet* table_names,
    TableResolutionTimeInfoMap* table_resolution_time_info_map,
    TableNamesSet* tvf_names,
    StringLiteralTableNamesSet* string_literal_table_names) {
  return TableNameResolver(sql, &analyzer_options, type_factory, catalog,
                           table_names, table_resolution_time_info_map,
                           tvf_names, string_literal_table_names)
      .FindTableNamesAndTemporalReferences(statement);
}

absl::Status FindTableNamesInScript(
    absl::string_view sql, const ASTScript& script,
    const AnalyzerOptions& analyzer_options, TableNamesSet* table_names,
    TableNamesSet* tvf_names,
    StringLiteralTableNamesSet* string_literal_table_names) {
  return TableNameResolver(sql, &analyzer_options, /*type_factory=*/nullptr,
                           /*catalog=*/nullptr, table_names,
                           /*table_resolution_time_info_map=*/nullptr,
                           tvf_names, string_literal_table_names)
      .FindTableNames(script);
}

}  // namespace table_name_resolver
}  // namespace googlesql

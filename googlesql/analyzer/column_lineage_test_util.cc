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

#include "googlesql/analyzer/column_lineage_test_util.h"

#include <memory>
#include <string>
#include <vector>

#include "googlesql/analyzer/column_lineage_analyzer.h"
#include "googlesql/public/analyzer.h"
#include "googlesql/public/catalog.h"
#include "googlesql/public/language_options.h"
#include "googlesql/public/options.pb.h"
#include "googlesql/resolved_ast/resolved_ast.h"
#include "googlesql/resolved_ast/resolved_ast_visitor.h"
#include "googlesql/resolved_ast/resolved_column.h"
#include "googlesql/resolved_ast/resolved_node.h"
#include "googlesql/testdata/sample_catalog.h"
#include "gtest/gtest.h"
#include "absl/status/status.h"
#include "googlesql/base/status_macros.h"
#include "absl/strings/match.h"
#include "absl/strings/string_view.h"
#include "absl/types/span.h"
#include "googlesql/base/ret_check.h"

namespace googlesql {

namespace {

// Records every node of a Resolved AST in pre-order.
class PreOrderCollector : public ResolvedASTVisitor {
 public:
  explicit PreOrderCollector(std::vector<const ResolvedNode*>& nodes)
      : nodes_(nodes) {}

  absl::Status DefaultVisit(const ResolvedNode* node) override {
    nodes_.push_back(node);
    return node->ChildrenAccept(this);
  }

 private:
  std::vector<const ResolvedNode*>& nodes_;
};

// Returns whether `expr` is a `ResolvedGetRowField` chain over a
// `ResolvedColumnRef` that reads `field_names` in order (case-insensitive).
bool MatchesRowFieldChain(const ResolvedExpr* expr,
                          absl::Span<const absl::string_view> field_names) {
  for (int i = static_cast<int>(field_names.size()) - 1; i >= 0; --i) {
    if (!expr->Is<ResolvedGetRowField>()) {
      return false;
    }
    const auto* get_field = expr->GetAs<ResolvedGetRowField>();
    if (!googlesql_base::CaseEqual(get_field->column()->Name(), field_names[i])) {
      return false;
    }
    expr = get_field->expr();
  }
  return expr->Is<ResolvedColumnRef>();
}

}  // namespace

ColumnLineageTestBase::ColumnLineageTestBase() {
  LanguageOptions* language = options_.mutable_language();
  language->EnableMaximumLanguageFeatures();
  for (LanguageFeature feature : {
           FEATURE_ENABLE_MEASURES,
           FEATURE_MULTILEVEL_AGGREGATION,
           FEATURE_GROUP_BY_STRUCT,
           FEATURE_AGGREGATE_FILTERING,
           FEATURE_PIPES,
           FEATURE_MEASURE_FILTER,
           FEATURE_ROW_TYPE,
           FEATURE_MEASURES_IN_STRUCT,
           FEATURE_MEASURES_TVF,
           FEATURE_ENFORCE_CONDITIONAL_EVALUATION,
           FEATURE_MEASURE_CONTEXT_SHIFT,
       }) {
    language->EnableLanguageFeature(feature);
  }
  options_.set_enabled_rewrites({});
  options_.set_prune_unused_columns(true);
}

absl::Status ColumnLineageTestBase::Analyze(absl::string_view sql) {
  analyzer_.reset();
  nodes_.clear();
  output_.reset();
  if (catalog_ == nullptr) {
    catalog_ =
        std::make_unique<SampleCatalog>(options_.language(), &type_factory_);
  }
  GOOGLESQL_RETURN_IF_ERROR(AnalyzeStatement(sql, options_, catalog_->catalog(),
                                   &type_factory_, &output_));
  const ResolvedStatement* stmt = output_->resolved_statement();
  GOOGLESQL_RET_CHECK(stmt != nullptr);
  PreOrderCollector collector(nodes_);
  GOOGLESQL_RETURN_IF_ERROR(stmt->Accept(&collector));
  GOOGLESQL_ASSIGN_OR_RETURN(analyzer_, ColumnLineageAnalyzer::Create(*stmt));
  return absl::OkStatus();
}

const ResolvedStatement* ColumnLineageTestBase::statement() const {
  return output_ == nullptr ? nullptr : output_->resolved_statement();
}

const ResolvedGetRowField* ColumnLineageTestBase::FindRowField(
    absl::Span<const absl::string_view> field_names) const {
  for (const ResolvedNode* node : nodes_) {
    if (node->Is<ResolvedGetRowField>() &&
        MatchesRowFieldChain(node->GetAs<ResolvedExpr>(), field_names)) {
      return node->GetAs<ResolvedGetRowField>();
    }
  }
  return nullptr;
}

ResolvedColumn ColumnLineageTestBase::OutputColumn(int index) const {
  return statement()
      ->GetAs<ResolvedQueryStmt>()
      ->output_column_list(index)
      ->column();
}

const Table* ColumnLineageTestBase::FindTable(absl::string_view table_name) {
  if (catalog_ == nullptr) {
    return nullptr;
  }
  const Table* table = nullptr;
  if (!catalog_->catalog()->FindTable({std::string(table_name)}, &table).ok()) {
    return nullptr;
  }
  return table;
}

ColumnLineageAnalyzer::SchemaColumn
ColumnLineageTestBase::SchemaColumnFromTablePath(
    absl::string_view table_name, absl::string_view column_name) {
  const Table* table = FindTable(table_name);
  const Column* column =
      table == nullptr ? nullptr
                       : table->FindColumnByName(std::string(column_name));
  EXPECT_NE(column, nullptr) << table_name << "." << column_name;
  if (column == nullptr) {
    return ColumnLineageAnalyzer::SchemaColumn();
  }
  return SchemaColumnFromPath(column);
}

}  // namespace googlesql

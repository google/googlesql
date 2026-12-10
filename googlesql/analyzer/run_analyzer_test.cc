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

#include "googlesql/analyzer/run_analyzer_test.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#include "googlesql/base/atomic_sequence_num.h"
#include "googlesql/base/enum_utils.h"
#include "googlesql/analyzer/analyzer_output_mutator.h"
#include "googlesql/analyzer/analyzer_test_options.h"
#include "googlesql/common/internal_analyzer_output_properties.h"
#include "googlesql/common/status_payload_utils.h"
#include "googlesql/base/testing/status_matchers.h"  
#include "googlesql/common/unicode_utils.h"
#include "googlesql/examples/tpch/catalog/tpch_catalog.h"
#include "googlesql/parser/parser.h"
#include "googlesql/public/analyzer.h"
#include "googlesql/public/analyzer_options.h"
#include "googlesql/public/analyzer_output.h"
#include "googlesql/public/analyzer_output_properties.h"
#include "googlesql/public/builtin_function_options.h"
#include "googlesql/public/catalog.h"
#include "googlesql/public/error_helpers.h"
#include "googlesql/public/evaluator.h"
#include "googlesql/public/function.h"
#include "googlesql/public/functions/date_time_util.h"
#include "googlesql/public/id_string.h"
#include "googlesql/public/language_options.h"
#include "googlesql/public/literal_remover.h"
#include "googlesql/public/measure_expression.h"
#include "googlesql/public/multi_catalog.h"
#include "googlesql/public/options.pb.h"
#include "googlesql/public/parse_helpers.h"
#include "googlesql/public/parse_resume_location.h"
#include "googlesql/public/prepared_expression_constant_evaluator.h"
#include "googlesql/public/proto/logging.pb.h"
#include "googlesql/public/simple_catalog.h"
#include "googlesql/public/simple_catalog_util.h"
#include "googlesql/public/sql_constant.h"
#include "googlesql/public/sql_formatter.h"
#include "googlesql/public/sql_function.h"
#include "googlesql/public/strings.h"
#include "googlesql/public/table_valued_function.h"
#include "googlesql/public/templated_sql_function.h"
#include "googlesql/public/templated_sql_tvf.h"
#include "googlesql/public/testing/test_case_options_util.h"
#include "googlesql/public/type.h"
#include "googlesql/public/types/annotation.h"
#include "googlesql/public/types/proto_type.h"
#include "googlesql/public/types/struct_type.h"
#include "googlesql/public/types/type_factory.h"
#include "googlesql/public/types/type_parameters.h"
#include "googlesql/public/value.h"
#include "googlesql/resolved_ast/query_expression.h"
#include "googlesql/resolved_ast/resolved_ast.h"
#include "googlesql/resolved_ast/resolved_ast.pb.h"
#include "googlesql/resolved_ast/resolved_ast_column_visibility_checker.h"
#include "googlesql/resolved_ast/resolved_ast_comparator.h"
#include "googlesql/resolved_ast/resolved_ast_deep_copy_visitor.h"
#include "googlesql/resolved_ast/resolved_ast_enums.pb.h"
#include "googlesql/resolved_ast/resolved_ast_visitor.h"
#include "googlesql/resolved_ast/resolved_column.h"
#include "googlesql/resolved_ast/resolved_node.h"
#include "googlesql/resolved_ast/resolved_node_kind.h"
#include "googlesql/resolved_ast/resolved_node_kind.pb.h"
#include "googlesql/resolved_ast/sql_builder.h"
#include "googlesql/resolved_ast/target_syntax.h"
#include "googlesql/resolved_ast/validator.h"
#include "googlesql/testdata/sample_annotation.h"
#include "googlesql/testdata/sample_catalog.h"
#include "googlesql/testdata/sample_system_variables.h"
#include "googlesql/testdata/special_catalog.h"
#include "googlesql/testdata/test_schema.pb.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "absl/algorithm/container.h"
#include "absl/base/no_destructor.h"
#include "absl/container/flat_hash_map.h"
#include "absl/container/flat_hash_set.h"
#include "absl/container/node_hash_map.h"
#include "absl/flags/commandlineflag.h"
#include "absl/flags/declare.h"
#include "absl/flags/flag.h"
#include "absl/flags/reflection.h"
#include "absl/functional/bind_front.h"
#include "googlesql/base/check.h"
#include "absl/log/log.h"
#include "absl/log/vlog_is_on.h"
#include "absl/status/status.h"
#include "googlesql/base/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_replace.h"
#include "absl/strings/str_split.h"
#include "absl/strings/string_view.h"
#include "absl/strings/strip.h"
#include "absl/time/time.h"
#include "absl/types/span.h"
#include "file_based_test_driver/file_based_test_driver.h"
#include "file_based_test_driver/run_test_case_result.h"
#include "file_based_test_driver/test_case_options.h"
#include "google/protobuf/arena.h"
#include "google/protobuf/descriptor.h"
#include "google/protobuf/text_format.h"
#include "re2/re2.h"
#include "googlesql/base/map_util.h"
#include "googlesql/base/ret_check.h"

ABSL_FLAG(std::string, test_file, "", "location of test data file.");

namespace googlesql {
namespace {

// For top-level GRAPH statements containing Graph DML,
// GetStatementProperties() / GetNextStatementProperties() parses the full
// statement and refines `node_kind` from RESOLVED_QUERY_STMT to
// RESOLVED_GENERALIZED_QUERY_STMT (with category DML), whereas prefix-only
// GetNextStatementKind() returns RESOLVED_QUERY_STMT.
bool IsGraphDmlNodeKindRefinement(
    ResolvedNodeKind guessed_node_kind,
    const StatementProperties& extracted_statement_properties) {
  return guessed_node_kind == RESOLVED_QUERY_STMT &&
         extracted_statement_properties.is_top_level_graph_statement &&
         extracted_statement_properties.node_kind ==
             RESOLVED_GENERALIZED_QUERY_STMT &&
         extracted_statement_properties.statement_category ==
             StatementProperties::DML;
}

}  // namespace

// TODO: Remove this or make it a SQLBuilder option.
// SQLBuilder that will output a qualified path for tables in nested catalogs.
// This depends on the table's FullName being that path, which is not generally
// required to be true by the googlesql::Table contract, but is true for the
// test tables we provide in this test (and is also true for clients that need
// perform this kind of override). This override is the only way that a
// resolved statement that involves tables that can only be found in a nested
// catalog can be outputted into a correct SQL string (meaning one that can be
// re-resolved correctly into the same or equivalent resolved statement).
class SQLBuilderWithNestedCatalogSupport : public SQLBuilder {
 public:
  explicit SQLBuilderWithNestedCatalogSupport(
      const SQLBuilderOptions& options = SQLBuilderOptions())
      : SQLBuilder(options) {}

  // Executes CheckFieldsAccessed() on the resolved node and then calls
  // SQLBuilder::GetSql(). By calling CheckFieldsAccessed() it emulates
  // GOOGLESQL_DEBUG_MODE behavior of GetSql() to reproduce GOOGLESQL_DEBUG_MODE only errors.
  absl::StatusOr<std::string> GetSql() {
    // If sql_ is present, then GetSql() was already called and popped up the
    // query fragment.
    if (!sql_.empty()) {
      return sql_;
    }

    // Emulate GOOGLESQL_DEBUG_MODE behavior in GetSql() by checking fields accessed.
    if (!query_fragments_.empty()) {
      GOOGLESQL_RETURN_IF_ERROR(query_fragments_.back()->node->CheckFieldsAccessed());
    }

    return SQLBuilder::GetSql();
  }

  std::string TableToIdentifierLiteral(const Table* table) override {
    std::string full_name = table->FullName();
    std::vector<std::string> split = absl::StrSplit(full_name, '.');
    return IdentifierPathToString(split, true);
  }
};

// Make the unittest fail with message <str>, and also return <str> so it
// can be used in the file-based output to make it easy to find.
static std::string AddFailure(absl::string_view str) {
  ADD_FAILURE() << str;
  return std::string(str);
}

namespace {
TypeFactory* SharedTypeFactory() {
  static absl::NoDestructor<TypeFactory> shared_tf;
  return shared_tf.get();
}

const AllowedHintsAndOptions& GetAllowedHintsAndOptions() {
  static const absl::NoDestructor<AllowedHintsAndOptions> kAllowed([]() {
    TypeFactory* shared_tf = SharedTypeFactory();
    const std::string kQualifier = "qual";
    AllowedHintsAndOptions allowed(kQualifier);

    const googlesql::Type* enum_type;
    GOOGLESQL_CHECK_OK(shared_tf->MakeEnumType(googlesql_test::TestEnum_descriptor(),
                                     &enum_type));

    const googlesql::Type* extra_proto_type;
    GOOGLESQL_CHECK_OK(shared_tf->MakeProtoType(googlesql_test::TestExtraPB::descriptor(),
                                      &extra_proto_type));

    const googlesql::Type* enum_array_type;
    GOOGLESQL_CHECK_OK(shared_tf->MakeArrayType(enum_type, &enum_array_type));

    const googlesql::Type* string_array_type;
    GOOGLESQL_CHECK_OK(shared_tf->MakeArrayType(types::StringType(), &string_array_type));

    const googlesql::Type* struct_type;
    GOOGLESQL_CHECK_OK(shared_tf->MakeStructType(
        {{"a", types::Int32Type()}, {"b", enum_type}}, &struct_type));

    allowed.AddOption("int64_option", types::Int64Type());
    allowed.AddOption("int32_option", types::Int32Type());
    allowed.AddOption("string_option", types::StringType(),
                      /*allow_alter_array=*/true);
    allowed.AddOption("string_array_option", string_array_type);
    allowed.AddOption("date_option", types::DateType());
    allowed.AddOption("enum_option", enum_type);
    allowed.AddOption("proto_option", extra_proto_type);
    allowed.AddOption("struct_option", struct_type);
    allowed.AddOption("enum_array_option", enum_array_type);
    allowed.AddOption("untyped_option", nullptr);
    allowed.AddOption("string_array_allow_alter_option", string_array_type,
                      /*allow_alter_array=*/true);
    allowed.AddOption("enum_array_allow_alter_option", enum_array_type,
                      /*allow_alter_array=*/true);

    allowed.AddHint(kQualifier, "int64_hint", types::Int64Type());
    allowed.AddHint(kQualifier, "int32_hint", types::Int32Type());
    allowed.AddHint(kQualifier, "string_hint", types::StringType());
    allowed.AddHint(kQualifier, "string_array_hint", string_array_type);
    allowed.AddHint(kQualifier, "date_hint", types::DateType());
    allowed.AddHint(kQualifier, "enum_hint", enum_type);
    allowed.AddHint(kQualifier, "proto_hint", extra_proto_type);
    allowed.AddHint(kQualifier, "struct_hint", struct_type);
    allowed.AddHint(kQualifier, "enum_array_hint", enum_array_type);
    allowed.AddHint(kQualifier, "untyped_hint", nullptr);

    allowed.AddHint("", "unqual_hint", types::Uint32Type());
    allowed.AddHint(kQualifier, "qual_hint", types::Uint32Type());
    allowed.AddHint(kQualifier, "must_qual_hint", types::Uint32Type(),
                    false /* allow_unqualified */);

    allowed.AddHint("other_qual", "int32_hint", types::Int32Type(),
                    false /* allow_unqualified */);

    return allowed;
  }());
  return *kAllowed;
}

const googlesql::Type* GetKitchenSinkProtoType() {
  static const googlesql::Type* const kKitchenSinkProtoType = []() {
    const googlesql::Type* proto_type = nullptr;
    GOOGLESQL_CHECK_OK(SharedTypeFactory()->MakeProtoType(
        googlesql_test::KitchenSinkPB::descriptor(), &proto_type));
    return proto_type;
  }();
  return kKitchenSinkProtoType;
}

class StripParseLocationsVisitor : public ResolvedASTVisitor {
 public:
  absl::Status DefaultVisit(const ResolvedNode* node) override {
    if (node->GetParseLocationRangeOrNULL() != nullptr) {
      const_cast<ResolvedNode*>(node)->ClearParseLocationRange();
      stripped_any_ = true;
    }
    if (node->GetOperatorKeywordLocationRangeOrNULL() != nullptr) {
      const_cast<ResolvedNode*>(node)->ClearOperatorKeywordLocationRange();
      stripped_any_ = true;
    }
    return node->ChildrenAccept(this);
  }

  bool stripped_any() const { return stripped_any_; }

 private:
  bool stripped_any_ = false;
};

// Strips all parse location ranges from `node` in place and returns true if
// any location range was cleared.
bool StripParseLocationsInPlace(ResolvedNode* node) {
  StripParseLocationsVisitor strip_visitor;
  GOOGLESQL_CHECK_OK(node->Accept(&strip_visitor));
  return strip_visitor.stripped_any();
}

// Lightweight RAII saver for a single bool flag, avoiding absl::FlagSaver's
// full global flag-registry scan when [set_flag=...] is not used.
class ScopedBoolFlag {
 public:
  ScopedBoolFlag(absl::Flag<bool>* flag, bool new_value)
      : flag_(flag),
        old_value_(absl::GetFlag(*flag)),
        changed_(old_value_ != new_value) {
    if (changed_) {
      absl::SetFlag(flag_, new_value);
    }
  }
  ScopedBoolFlag(const ScopedBoolFlag&) = delete;
  ScopedBoolFlag& operator=(const ScopedBoolFlag&) = delete;
  ~ScopedBoolFlag() {
    if (changed_) {
      absl::SetFlag(flag_, old_value_);
    }
  }

 private:
  absl::Flag<bool>* flag_;
  bool old_value_;
  bool changed_;
};
}  // namespace

std::unique_ptr<ResolvedNode> StripParseLocations(const ResolvedNode* node) {
  ResolvedASTDeepCopyVisitor deep_copy_visitor;
  GOOGLESQL_CHECK_OK(node->Accept(&deep_copy_visitor));
  absl::StatusOr<std::unique_ptr<ResolvedNode>> copy =
      deep_copy_visitor.ConsumeRootNode<ResolvedNode>();
  GOOGLESQL_CHECK_OK(copy.status());
  StripParseLocationsInPlace(copy.value().get());
  return std::move(copy).value();
}

static std::string FormatTableResolutionTimeInfoMap(
    const absl::Status& status,
    const TableResolutionTimeInfoMap& table_resolution_time_info_map) {
  if (!status.ok()) {
    return absl::StrCat("ERROR: ", FormatError(status));
  }
  std::string result;
  for (const auto& entry : table_resolution_time_info_map) {
    absl::StrAppend(&result, IdentifierPathToString(entry.first), " => {\n");
    for (const TableResolutionTimeExpr& expr : entry.second.exprs) {
      const ResolvedExpr* resolved_expr =
          expr.analyzer_output_with_expr->resolved_expr();
      absl::StrAppend(&result,
                      absl::StripAsciiWhitespace(resolved_expr->DebugString()),
                      ";\n");
    }
    if (entry.second.has_default_resolution_time) {
      absl::StrAppend(&result, "DEFAULT;\n");
    }
    absl::StrAppend(&result, "}\n");
  }

  return result;
}

namespace {

// Copies the provided AnalyzerOutput to a new AnalyzerOutput.
absl::StatusOr<std::unique_ptr<AnalyzerOutput>> CopyAnalyzerOutput(
    const AnalyzerOutput& output) {
  ResolvedASTDeepCopyVisitor visitor;
  std::unique_ptr<AnalyzerOutput> ret;
  if (output.resolved_statement() != nullptr) {
    GOOGLESQL_RETURN_IF_ERROR(output.resolved_statement()->Accept(&visitor));
    ret = std::make_unique<AnalyzerOutput>(
        output.id_string_pool(), output.arena(),
        *visitor.ConsumeRootNode<ResolvedStatement>(),
        output.analyzer_output_properties(),
        /*parser_output=*/nullptr, output.deprecation_warnings(),
        output.undeclared_parameters(),
        output.undeclared_positional_parameters(), output.max_column_id(),
        output.has_graph_references());
  } else if (output.resolved_expr() != nullptr) {
    GOOGLESQL_RETURN_IF_ERROR(output.resolved_expr()->Accept(&visitor));
    ret = std::make_unique<AnalyzerOutput>(
        output.id_string_pool(), output.arena(),
        *visitor.ConsumeRootNode<ResolvedExpr>(),
        output.analyzer_output_properties(),
        /*parser_output=*/nullptr, output.deprecation_warnings(),
        output.undeclared_parameters(),
        output.undeclared_positional_parameters(), output.max_column_id(),
        output.has_graph_references());
  }

  GOOGLESQL_RET_CHECK(ret) << "No resolved AST in AnalyzerOutput";

  AnalyzerOutputMutator mutator(ret);
  mutator.mutable_runtime_info() = output.runtime_info();
  mutator.TakeOwnership(output.owned_functions());
  return ret;
}

class TemplatedFunctionCallVisitor : public ResolvedASTVisitor {
 public:
  // Returns a list of all templated function calls (UDFs, UDAs, and TVFs)
  // including function calls that are nested inside of other function calls.
  static absl::StatusOr<std::vector<const ResolvedNode*>>
  FindTemplatedFunctionCalls(const ResolvedNode* node) {
    std::vector<const ResolvedNode*> templated_function_calls;
    TemplatedFunctionCallVisitor visitor(templated_function_calls);
    GOOGLESQL_RETURN_IF_ERROR(node->Accept(&visitor));
    return templated_function_calls;
  }

  template <typename T>
  absl::Status VisitFunctionCall(const T* function_call) {
    static_assert(std::is_same_v<T, ResolvedFunctionCall> ||
                  std::is_same_v<T, ResolvedAggregateFunctionCall>);
    if (function_call->function_call_info() != nullptr &&
        function_call->function_call_info()
            ->template Is<TemplatedSQLFunctionCall>()) {
      templated_function_calls_.push_back(function_call);
      const auto* templated_function_call =
          function_call->function_call_info()
              ->template GetAs<TemplatedSQLFunctionCall>();
      for (const auto& agg_expr :
           templated_function_call->aggregate_expression_list()) {
        GOOGLESQL_RETURN_IF_ERROR(agg_expr->Accept(this));
      }
      GOOGLESQL_RETURN_IF_ERROR(templated_function_call->expr()->Accept(this));
    }
    if (function_call->function()->template Is<SQLFunctionInterface>()) {
      const auto* sql_function =
          function_call->function()->template GetAs<SQLFunctionInterface>();
      const std::vector<std::unique_ptr<const ResolvedComputedColumnBase>>*
          aggregate_expression_list = sql_function->aggregate_expression_list();
      if (aggregate_expression_list != nullptr) {
        for (const auto& agg_expr : *aggregate_expression_list) {
          GOOGLESQL_RETURN_IF_ERROR(agg_expr->Accept(this));
        }
      }
      GOOGLESQL_RETURN_IF_ERROR(sql_function->FunctionExpression()->Accept(this));
    }
    return DefaultVisit(function_call);
  }

  absl::Status VisitResolvedFunctionCall(
      const ResolvedFunctionCall* node) override {
    return VisitFunctionCall(node);
  }

  absl::Status VisitResolvedAggregateFunctionCall(
      const ResolvedAggregateFunctionCall* node) override {
    return VisitFunctionCall(node);
  }

  absl::Status VisitResolvedTVFScan(const ResolvedTVFScan* node) override {
    if (node->signature() != nullptr &&
        node->signature()->Is<TemplatedSQLTVFSignature>()) {
      templated_function_calls_.push_back(node);
      GOOGLESQL_RETURN_IF_ERROR(node->signature()
                          ->GetAs<TemplatedSQLTVFSignature>()
                          ->resolved_templated_query()
                          ->Accept(this));
    }
    return DefaultVisit(node);
  }

 private:
  explicit TemplatedFunctionCallVisitor(
      std::vector<const ResolvedNode*>& templated_function_calls)
      : templated_function_calls_(templated_function_calls) {}

  std::vector<const ResolvedNode*>& templated_function_calls_;
};

}  // namespace

class AnalyzerTestRunner {
 public:  // Pointer-to-member-function usage requires public member functions
  explicit AnalyzerTestRunner(TestDumperCallback test_dumper_callback)
      : test_dumper_callback_(std::move(test_dumper_callback)) {
    // The supported option definitions are in analyzer_test_options.h.
    RegisterAnalyzerTestOptions(&test_case_options_);

    // Force a blank line at the start of every test case.
    absl::SetFlag(&FLAGS_file_based_test_driver_insert_leading_blank_lines, 1);
  }

  const std::vector<AnalyzerRuntimeInfo>& runtime_info_list() const {
    return runtime_info_list_;
  }

  // CatalogHolder is a wrapper of either a sample catalog or a special catalog,
  // depending on the value of catalog_name.
  class CatalogHolder {
   public:
    explicit CatalogHolder(Catalog* catalog) : catalog_(catalog) {}
    Catalog* catalog() { return catalog_; }

   private:
    Catalog* catalog_;
  };

  CatalogHolder CreateCatalog(const AnalyzerOptions& analyzer_options) {
    const std::string catalog_name = test_case_options_.GetString(kUseDatabase);
    std::vector<std::string> suppressed_functions =
        absl::StrSplit(test_case_options_.GetString(kSuppressFunctions), ',',
                       absl::SkipEmpty());
    auto result = catalog_factory_.GetCatalog(
        catalog_name, analyzer_options.language(), suppressed_functions);
    GOOGLESQL_CHECK_OK(result);
    return CatalogHolder(*result);
  }

  static constexpr absl::string_view kSampleCatalogName = "SampleCatalog";
  static constexpr absl::string_view kSpecialCatalogName = "SpecialCatalog";
  static constexpr absl::string_view kTpchCatalogName = "TpchCatalog";

  // Acts as a cache for catalog instances.
  // Constructing SampleCatalog instances is extremely slow, this class.
  // virtually eliminates this cost.
  class CatalogFactory {
   public:
    class PreparedDatabase {
     public:
      Catalog* catalog() const { return catalog_.get(); }
      SimpleCatalog* mutable_catalog() { return mutable_catalog_.get(); }
      void TakeOwnership(std::unique_ptr<TypeFactory> obj) {
        owned_type_factories_.emplace_back(std::move(obj));
      }

      void TakeOwnership(std::unique_ptr<const AnalyzerOutput> obj) {
        owned_analyzer_outputs_.emplace_back(std::move(obj));
      }

     private:
      friend class CatalogFactory;
      std::unique_ptr<MultiCatalog> catalog_;
      std::unique_ptr<SimpleCatalog> mutable_catalog_;
      std::vector<std::unique_ptr<TypeFactory>> owned_type_factories_;
      std::vector<std::unique_ptr<const AnalyzerOutput>>
          owned_analyzer_outputs_;
    };

    // Returns a catalog matching the given catalog_name (which must
    // be either 'SampleCatalog' or 'SpecialCatalog'.
    //
    // The returned Catalog remains owned by CatalogFactory.
    absl::StatusOr<Catalog*> GetCatalog(
        absl::string_view catalog_name, const LanguageOptions& language,
        const std::vector<std::string>& suppressed_functions) const {
      if (catalog_name == kSampleCatalogName) {
        return GetSampleCatalog(language, suppressed_functions);
      } else if (catalog_name == kSpecialCatalogName) {
        GOOGLESQL_RET_CHECK(suppressed_functions.empty());
        if (special_catalog_ == nullptr) {
          special_catalog_ = GetSpecialCatalog();
        }
        return special_catalog_.get();
      } else if (catalog_name == kTpchCatalogName) {
        GOOGLESQL_RET_CHECK(suppressed_functions.empty());
        if (tpch_catalog_ == nullptr) {
          GOOGLESQL_ASSIGN_OR_RETURN(tpch_catalog_,
                           MakeTpchCatalog(/*with_semantic_graph=*/true));
          tpch_catalog_->AddBuiltinFunctions(BuiltinFunctionOptions(language));
        }
        return tpch_catalog_.get();
      } else {
        auto it = prepared_databases_map_.find(catalog_name);

        if (it == prepared_databases_map_.end()) {
          return absl::NotFoundError(catalog_name);
        }
        const auto& [name, prepared_database] = *it;
        return prepared_database.catalog();
      }
    }

    absl::StatusOr<PreparedDatabase*> CreateDatabase(
        absl::string_view catalog_name, absl::string_view base_catalog_name,
        const LanguageOptions& language,
        std::vector<std::string> suppressed_functions) {
      if (catalog_name == kSampleCatalogName ||
          catalog_name == kSpecialCatalogName ||
          catalog_name == kTpchCatalogName) {
        return absl::AlreadyExistsError(
            absl::StrFormat("'%s' is reserved and cannot be specified in"
                            " prepare_database. Did you mean use_database?",
                            catalog_name));
      }
      auto it = prepared_databases_map_.find(catalog_name);
      if (it != prepared_databases_map_.end()) {
        return absl::AlreadyExistsError(
            absl::StrFormat("'%s' already exists", catalog_name));
      }
      GOOGLESQL_ASSIGN_OR_RETURN(
          Catalog * base_catalog,
          GetCatalog(base_catalog_name, language, suppressed_functions));
      PreparedDatabase& entry = prepared_databases_map_[catalog_name];

      entry.mutable_catalog_ = std::make_unique<SimpleCatalog>(catalog_name);

      GOOGLESQL_RETURN_IF_ERROR(MultiCatalog::Create(
          catalog_name, {entry.mutable_catalog_.get(), base_catalog},
          &entry.catalog_));
      return &entry;
    }

    absl::StatusOr<PreparedDatabase*> GetMutableDatabase(
        absl::string_view catalog_name) {
      auto it = prepared_databases_map_.find(catalog_name);
      if (it == prepared_databases_map_.end()) {
        return absl::NotFoundError(
            absl::StrFormat("'%s' not found", catalog_name));
      }

      return &(it->second);
    }

   private:
    static LanguageOptions NormalizeLanguageOptionsForSampleCatalog(
        const LanguageOptions& language) {
      LanguageOptions normalized;
      normalized.set_product_mode(language.product_mode());
      normalized.SetEnabledLanguageFeatures(
          language.GetEnabledLanguageFeatures());
      normalized.SetSupportsAllStatementKinds();
      normalized.EnableAllReservableKeywords();
      return normalized;
    }

    absl::StatusOr<Catalog*> GetSampleCatalog(
        const LanguageOptions& language,
        const std::vector<std::string>& suppressed_functions) const {
      const LanguageOptions::LanguageFeatureSet& enabled_features =
          language.GetEnabledLanguageFeatures();
      CacheKey key;
      key.product_mode = language.product_mode();
      key.enabled_features.assign(enabled_features.begin(),
                                  enabled_features.end());
      absl::c_sort(key.enabled_features);
      key.suppressed_functions = suppressed_functions;
      auto it = sample_catalog_cache_.find(key);
      if (it != sample_catalog_cache_.end()) {
        return it->second->catalog();
      }
      LanguageOptions normalized_language =
          NormalizeLanguageOptionsForSampleCatalog(language);
      auto sample_catalog =
          std::make_unique<SampleCatalog>(normalized_language);
      for (absl::string_view fn_name : suppressed_functions) {
        sample_catalog->catalog()->RemoveFunctions(
            [fn_name](const Function* fn) {
              return googlesql_base::CaseEqual(fn->Name(), fn_name);
            });
      }
      Catalog* output = sample_catalog->catalog();
      sample_catalog_cache_.emplace(std::move(key), std::move(sample_catalog));
      return output;
    }

    // Keyed only on the options that SampleCatalog construction depends on, so
    // varying unrelated LanguageOptions fields does not cause cache misses.
    struct CacheKey {
      ProductMode product_mode = PRODUCT_INTERNAL;
      std::vector<LanguageFeature> enabled_features;
      std::vector<std::string> suppressed_functions;

      bool operator==(const CacheKey& rhs) const = default;
      template <typename H>
      friend H AbslHashValue(H h, const CacheKey& key) {
        return H::combine(std::move(h), key.product_mode, key.enabled_features,
                          key.suppressed_functions);
      }
    };

    mutable std::unique_ptr<SimpleCatalog> special_catalog_;
    mutable std::unique_ptr<SimpleCatalog> tpch_catalog_;
    mutable absl::flat_hash_map<CacheKey, std::unique_ptr<SampleCatalog>>
        sample_catalog_cache_;
    absl::node_hash_map<std::string, PreparedDatabase> prepared_databases_map_;
  };

  void InitializeLiteralReplacementOptions() {
    literal_replacement_options_.ignored_option_names = absl::StrSplit(
        test_case_options_.GetString(kOptionNamesToIgnoreInLiteralReplacement),
        ',');
    literal_replacement_options_.scrub_limit_offset =
        test_case_options_.GetBool(kScrubLimitOffsetInLiteralReplacement);
  }

  void RunTest(absl::string_view test_case_input,
               file_based_test_driver::RunTestCaseResult* test_result) {
    std::string test_case = std::string(test_case_input);
    const absl::Status options_status =
        test_case_options_.ParseTestCaseOptions(&test_case);
    if (!options_status.ok()) {
      test_result->AddTestOutput(
          absl::StrCat("ERROR: Invalid test case options: ",
                       internal::StatusToString(options_status)));
      return;
    }

    InitializeLiteralReplacementOptions();

    const std::string& mode = test_case_options_.GetString(kModeOption);

    auto type_factory_memory = std::make_unique<TypeFactory>();
    TypeFactory& type_factory = *type_factory_memory;

    // Cache immutable sample query parameters and system variables once per
    // process so we don't reconstruct dozens of Struct/Array/Proto/Enum/Vector
    // types on every test case.
    static const absl::NoDestructor<
        std::vector<std::pair<std::string, const Type*>>>
        kSampleQueryParameters([]() {
          absl::StatusOr<std::vector<std::pair<std::string, const Type*>>>
              params = GetQueryParameters(SharedTypeFactory());
          GOOGLESQL_CHECK_OK(params.status());
          return *std::move(params);
        }());
    static const absl::NoDestructor<
        std::vector<std::pair<std::vector<std::string>, const Type*>>>
        kSampleSystemVariables([]() {
          AnalyzerOptions max_opts;
          max_opts.mutable_language()
              ->EnableMaximumLanguageFeaturesForDevelopment();
          SetupSampleSystemVariables(SharedTypeFactory(), &max_opts);
          return std::vector<std::pair<std::vector<std::string>, const Type*>>(
              max_opts.system_variables().begin(),
              max_opts.system_variables().end());
        }());

    AnalyzerOptions options;

    options.set_log_impact_of_lateral_column_references(
        test_case_options_.GetBool(kLogImpactOfLateralColumnReferences));

    options.set_fields_accessed_mode(
        AnalyzerOptions::FieldsAccessedMode::CLEAR_FIELDS);

    if (test_case_options_.GetBool(kEnableSampleAnnotation)) {
      engine_specific_annotation_specs_.push_back(
          std::make_unique<SampleAnnotation>());

      std::vector<AnnotationSpec*> annotation_specs;
      annotation_specs.push_back(
          engine_specific_annotation_specs_.back().get());

      options.set_annotation_specs(annotation_specs);
    }

    if (test_case_options_.GetBool(kIdStringAllowUnicodeCharacters)) {
      absl::SetFlag(&FLAGS_googlesql_idstring_allow_unicode_characters, true);
    }

    // Turn off AST rewrites. We'll run them later so we can show both ASTs.
    options.set_enabled_rewrites({});

    // Parse the language features first because other checks below may depend
    // on the features that are enabled for the test case.
    const std::string& raw_language_features =
        test_case_options_.GetString(kLanguageFeatures);
    auto feature_it =
        parsed_language_features_cache_.find(raw_language_features);
    if (feature_it == parsed_language_features_cache_.end()) {
      GOOGLESQL_ASSERT_OK_AND_ASSIGN(LanguageOptions::LanguageFeatureSet parsed_features,
                           GetRequiredLanguageFeatures(test_case_options_));
      feature_it =
          parsed_language_features_cache_
              .emplace(raw_language_features, std::move(parsed_features))
              .first;
    }
    options.mutable_language()->SetEnabledLanguageFeatures(feature_it->second);

    // Enable all reservable keywords so that tests which make use of clauses
    // that require such keywords (e.g. QUALIFY) are able to parse.
    //
    // Keyword-as-identifier scenarios are already well-covered in parser tests,
    // and don't need repeat coverage in analyzer tests.
    options.mutable_language()->EnableAllReservableKeywords();

    if (test_case_options_.GetString(kSupportedStatementKinds).empty()) {
      // In general, analyzer tests support all statement kinds.
      options.mutable_language()->SetSupportsAllStatementKinds();
    } else {
      // If the supported statement kinds is specified, then use them.
      const std::vector<std::string> supported_statement_kind_names =
          absl::StrSplit(test_case_options_.GetString(kSupportedStatementKinds),
                         ',');
      std::set<ResolvedNodeKind> supported_statement_kinds;
      for (const std::string& kind_name : supported_statement_kind_names) {
        const std::string full_kind_name =
            absl::StrCat("RESOLVED_", kind_name, "_STMT");
        ResolvedNodeKind supported_kind;
        ASSERT_TRUE(ResolvedNodeKind_Parse(full_kind_name, &supported_kind))
            << "Unknown statement " << full_kind_name;
        supported_statement_kinds.insert(supported_kind);
      }
      options.mutable_language()->SetSupportedStatementKinds(
          supported_statement_kinds);
    }
    options.set_prune_unused_columns(
        test_case_options_.GetBool(kPruneUnusedColumns));
    // SQLBuilder test benchmarks in sql_builder.test reflect INTERNAL
    // product mode.
    options.mutable_language()->set_product_mode(PRODUCT_INTERNAL);

    // Set rewriter options
    const std::string& rewrite_options_str =
        test_case_options_.GetString(kRewriteOptions);
    if (!rewrite_options_str.empty()) {
      auto it = parsed_rewrite_options_cache_.find(rewrite_options_str);
      if (it == parsed_rewrite_options_cache_.end()) {
        RewriteOptions parsed;
        ASSERT_TRUE(
            google::protobuf::TextFormat::ParseFromString(rewrite_options_str, &parsed))
            << "Invalid rewrite_options: " << rewrite_options_str;
        it = parsed_rewrite_options_cache_
                 .emplace(rewrite_options_str, std::move(parsed))
                 .first;
      }
      *options.mutable_rewrite_options() = it->second;
    }

    if (test_case_options_.GetBool(kUseHintsAllowlist)) {
      options.set_allowed_hints_and_options(GetAllowedHintsAndOptions());
    }

    if (test_case_options_.GetBool(kDisallowDuplicateOptions)) {
      AllowedHintsAndOptions copy = options.allowed_hints_and_options();
      copy.disallow_duplicate_option_names = true;
      options.set_allowed_hints_and_options(copy);
    }

    if (!test_case_options_.GetString(kParameterMode).empty()) {
      const std::string parameter_mode_string =
          test_case_options_.GetString(kParameterMode);
      if (parameter_mode_string == "named") {
        options.set_parameter_mode(PARAMETER_NAMED);
      } else if (parameter_mode_string == "positional") {
        options.set_parameter_mode(PARAMETER_POSITIONAL);
      } else if (parameter_mode_string == "none") {
        options.set_parameter_mode(PARAMETER_NONE);
      } else {
        FAIL() << "Unsupported parameter mode '" << parameter_mode_string
               << "'";
      }
    }

    if (options.parameter_mode() == PARAMETER_NAMED) {
      // Adding some fixed query parameters for testing purposes only.
      for (const auto& name_and_type : *kSampleQueryParameters) {
        if (name_and_type.second->IsSupportedType(options.language())) {
          GOOGLESQL_EXPECT_OK(options.AddQueryParameter(name_and_type.first,
                                              name_and_type.second));
        }
      }
    }

    if (!test_case_options_.GetString(kPositionalParameters).empty()) {
      // Add positional parameters based on test options. Resolve the type
      // names against the test catalog so that catalog-provided types (e.g.
      // VECTOR) can be used.
      auto catalog_holder = CreateCatalog(options);
      const std::vector<std::string> positional_parameter_names =
          absl::StrSplit(test_case_options_.GetString(kPositionalParameters),
                         ',', absl::SkipEmpty());
      for (const std::string& parameter_name : positional_parameter_names) {
        const Type* parameter_type = nullptr;
        GOOGLESQL_ASSERT_OK(AnalyzeType(parameter_name, options, catalog_holder.catalog(),
                              &type_factory, &parameter_type));
        GOOGLESQL_EXPECT_OK(options.AddPositionalQueryParameter(parameter_type));
      }
    }

    if (test_case_options_.GetBool(kEnhancedErrorRedaction)) {
      options.set_error_message_stability(
          googlesql::ERROR_MESSAGE_STABILITY_TEST_MINIMIZED);
    }

    const std::string error_message_mode_string =
        test_case_options_.GetString(kErrorMessageMode);
    if (error_message_mode_string.empty() ||
        error_message_mode_string == "multi_line_with_caret") {
      options.set_error_message_mode(ERROR_MESSAGE_MULTI_LINE_WITH_CARET);
    } else if (error_message_mode_string == "one_line") {
      options.set_error_message_mode(ERROR_MESSAGE_ONE_LINE);
    } else if (error_message_mode_string == "with_payload") {
      options.set_error_message_mode(ERROR_MESSAGE_WITH_PAYLOAD);
    } else {
      FAIL() << "Unsupported error message mode '" << error_message_mode_string
             << "'";
    }

    // Only snapshot the global flag registry when [set_flag=...] is used.
    // Any other flag modified below must use a scoped guard (such as
    // ScopedBoolFlag) so it does not leak into subsequent test cases.
    const std::string& flags = test_case_options_.GetString(kSetFlag);
    std::optional<absl::FlagSaver> saver;
    if (!flags.empty()) {
      saver.emplace();
    }
    // Column visibility validation is on by default in analyzer tests. This
    // flag provides the default for ValidatorOptions everywhere the analyzer
    // (and rewriters) validate the Resolved AST.
    ScopedBoolFlag validate_col_vis_guard(
        &FLAGS_googlesql_validate_resolved_ast_column_visibility,
        test_case_options_.GetBool(kValidateColumnVisibility));
    if (!flags.empty()) {
      if (test_case_options_.GetBool(kRunInJava)) {
        FAIL()
            << "Tests with set_flag should also be marked with no_java, "
               "because set_flag is not implemented in the Java analyzer test.";
      }
      for (const absl::string_view flag : absl::StrSplit(flags, ',')) {
        const std::pair<absl::string_view, absl::string_view> split =
            absl::StrSplit(flag, '=');
        const absl::string_view key = split.first;
        const absl::string_view value = split.second;
        absl::CommandLineFlag* const flag_ref = absl::FindCommandLineFlag(key);
        if (flag_ref == nullptr) {
          FAIL() << "set_flag: no such flag: " << key;
        }
        if (std::string err; !flag_ref->ParseFrom(value, &err)) {
          FAIL() << "set_flag: error parsing " << key << "=" << value << ": "
                 << err;
        }
      }
    }

    const googlesql::Type* proto_type = GetKitchenSinkProtoType();

    if (mode != "measure_expression") {
      // Add some expression columns that can be used in AnalyzeStatement cases.
      GOOGLESQL_EXPECT_OK(
          options.AddExpressionColumn("column_int32", types::Int32Type()));
      GOOGLESQL_EXPECT_OK(options.AddExpressionColumn("column_KitchenSink", proto_type));
    }

    // Add some pseudo-columns that can be used in DDL statements.
    const std::string ddl_pseudo_column_mode =
        test_case_options_.GetString(kDdlPseudoColumnMode);
    if (ddl_pseudo_column_mode.empty() || ddl_pseudo_column_mode == "list") {
      options.SetDdlPseudoColumns(
          {{"Pseudo_Column_int32", types::Int32Type()},
           {"pseudo_column_timestamp", types::TimestampType()},
           {"pseudo_column_KitchenSink", proto_type}});
    } else if (ddl_pseudo_column_mode == "callback") {
      options.SetDdlPseudoColumnsCallback(
          [&type_factory](const std::vector<std::string>& table_name,
                          const std::vector<const ResolvedOption*>& options,
                          std::vector<std::pair<std::string, const Type*>>*
                              pseudo_columns) {
            // Pseudo-column for a particular table name.
            if (absl::StrJoin(table_name, ".") ==
                "table_with_extra_pseudo_column") {
              pseudo_columns->push_back(std::make_pair(
                  "extra_pseudo_column_table_int64", type_factory.get_int64()));
            }
            // Extra pseudocolumn if a particular option name is present.
            if (absl::c_any_of(options, [](const ResolvedOption* option) {
                  return option->name() == "pseudo_column_option";
                })) {
              pseudo_columns->push_back(
                  std::make_pair("extra_pseudo_column_option_string",
                                 type_factory.get_string()));
            }
            return absl::OkStatus();
          });
    } else if (ddl_pseudo_column_mode == "none") {
      options.SetDdlPseudoColumnsCallback(nullptr);
    } else {
      FAIL() << "Unsupported DDL pseudo-column mode '" << ddl_pseudo_column_mode
             << "'";
    }

    if (!test_case_options_.GetString(kProductMode).empty()) {
      if (test_case_options_.GetString(kProductMode) == "external") {
        options.mutable_language()->set_product_mode(PRODUCT_EXTERNAL);
      } else if (test_case_options_.GetString(kProductMode) == "internal") {
        options.mutable_language()->set_product_mode(PRODUCT_INTERNAL);
      } else {
        ASSERT_EQ("", test_case_options_.GetString(kProductMode));
      }
    }
    if (!test_case_options_.GetString(kStatementContext).empty()) {
      if (test_case_options_.GetString(kStatementContext) == "default") {
        options.set_statement_context(CONTEXT_DEFAULT);
      } else if (test_case_options_.GetString(kStatementContext) == "module") {
        options.set_statement_context(CONTEXT_MODULE);
      } else {
        ASSERT_EQ("", test_case_options_.GetString(kStatementContext));
      }
    }

    if (test_case_options_.GetBool(kAllowAggregateStandaloneExpression)) {
      options.set_allow_aggregate_standalone_expression(true);
    }

    // Also add an in-scope expression column if either option is set.
    if (test_case_options_.IsExplicitlySet(kInScopeExpressionColumnName) ||
        test_case_options_.IsExplicitlySet(kInScopeExpressionColumnType)) {
      const Type* type = proto_type;  // Use KitchenSinkPB by default.
      if (test_case_options_.IsExplicitlySet(kInScopeExpressionColumnType)) {
        auto catalog_holder = CreateCatalog(options);
        const absl::Status type_status = AnalyzeType(
            test_case_options_.GetString(kInScopeExpressionColumnType), options,
            catalog_holder.catalog(), &type_factory, &type);
        if (!type_status.ok()) {
          test_result->AddTestOutput(AddFailure(absl::StrCat(
              "FAILED: Invalid type name in in_scope_expression_column_type: ",
              internal::StatusToString(type_status))));
          return;
        }
      }
      GOOGLESQL_EXPECT_OK(options.SetInScopeExpressionColumn(
          test_case_options_.GetString(kInScopeExpressionColumnName), type));
    }

    if (!test_case_options_.GetString(kCoercedQueryOutputTypes).empty()) {
      const Type* type;
      auto catalog_holder = CreateCatalog(options);
      const absl::Status type_status =
          AnalyzeType(test_case_options_.GetString(kCoercedQueryOutputTypes),
                      options, catalog_holder.catalog(), &type_factory, &type);
      if (!type_status.ok()) {
        test_result->AddTestOutput(AddFailure(absl::StrCat(
            "FAILED: Invalid type name in expected_query_output_types: ",
            internal::StatusToString(type_status))));
        return;
      }
      if (!type->IsStruct()) {
        test_result->AddTestOutput(
            AddFailure(absl::StrCat("FAILED: expected_query_output_types only "
                                    "accepts struct types, not: ",
                                    type->DebugString())));
        return;
      }
      std::vector<const Type*> types;
      for (int i = 0; i < type->AsStruct()->num_fields(); ++i) {
        types.push_back(type->AsStruct()->field(i).type);
      }
      options.set_target_column_types(types);
    }

    if (!test_case_options_.GetString(kDefaultTableForSubpipelineStmt)
             .empty()) {
      auto catalog_holder = CreateCatalog(options);
      const std::vector<std::string> table_path = absl::StrSplit(
          test_case_options_.GetString(kDefaultTableForSubpipelineStmt), '.');

      const Table* table;
      GOOGLESQL_ASSERT_OK(catalog_holder.catalog()->FindTable(table_path, &table));
      ASSERT_NE(table, nullptr)
          << "default_table_for_subpipeline_stmt "
          << IdentifierPathToString(table_path) << " not found";
      options.set_default_table_for_subpipeline_stmt(table);
    }

    if (test_case_options_.GetBool(kUseSharedIdSequence)) {
      options.set_column_id_sequence_number(&custom_id_sequence_);
    }

    if (!test_case_options_.GetString(kDefaultTimezone).empty()) {
      absl::TimeZone timezone;
      GOOGLESQL_ASSERT_OK(functions::MakeTimeZone(
          test_case_options_.GetString(kDefaultTimezone), &timezone))
          << absl::StrCat("kDefaultTimezone: '", kDefaultTimezone, "'");
      options.set_default_time_zone(timezone);
    }

    GOOGLESQL_ASSERT_OK(options.set_default_anon_kappa_value(
        test_case_options_.GetInt64(kDefaultAnonKappaValue)));

    const std::string& parse_location_record_type_value =
        test_case_options_.GetString(kParseLocationRecordType);
    if (!parse_location_record_type_value.empty()) {
      ParseLocationRecordType type;
      ASSERT_TRUE(ParseLocationRecordType_Parse(
          absl::AsciiStrToUpper(parse_location_record_type_value), &type));
      options.set_parse_location_record_type(type);
    }

    if (test_case_options_.GetBool(kCreateNewColumnForEachProjectedOutput)) {
      options.set_create_new_column_for_each_projected_output(true);
    }

    if (test_case_options_.GetBool(kAllowUndeclaredParameters)) {
      options.set_allow_undeclared_parameters(true);
    }

    if (!test_case_options_.GetBool(kPreserveColumnAliases)) {
      options.set_preserve_column_aliases(false);
    }

    std::string entity_types_config =
        test_case_options_.GetString(kSupportedGenericEntityTypes);
    if (!entity_types_config.empty()) {
      std::vector<std::string> entity_types =
          absl::StrSplit(entity_types_config, ',');
      options.mutable_language()->SetSupportedGenericEntityTypes(entity_types);
    }
    std::string sub_entity_types_config =
        test_case_options_.GetString(kSupportedGenericSubEntityTypes);
    if (!sub_entity_types_config.empty()) {
      std::vector<std::string> sub_entity_types =
          absl::StrSplit(sub_entity_types_config, ',');
      options.mutable_language()->SetSupportedGenericSubEntityTypes(
          sub_entity_types);
    }

    options.set_preserve_unnecessary_cast(
        test_case_options_.GetBool(kPreserveUnnecessaryCast));

    const std::string& additional_allowed_anonymization_options_string =
        test_case_options_.GetString(kAdditionalAllowedAnonymizationOptions);
    if (!additional_allowed_anonymization_options_string.empty()) {
      AllowedHintsAndOptions updated_hints_and_options =
          options.allowed_hints_and_options();
      for (const auto& option : absl::StrSplit(
               additional_allowed_anonymization_options_string, ',')) {
        if (option.empty()) continue;
        updated_hints_and_options.AddAnonymizationOption(option,
                                                         /*type=*/nullptr);
      }
      options.set_allowed_hints_and_options(updated_hints_and_options);
    }
    options.set_replace_table_not_found_error_with_tvf_error_if_applicable(
        test_case_options_.GetBool(
            kReplaceTableNotFoundErrorWithTvfErrorIfApplicable));

    for (const auto& [name_path, var_type] : *kSampleSystemVariables) {
      if (var_type->IsSupportedType(options.language())) {
        GOOGLESQL_CHECK_OK(options.AddSystemVariable(name_path, var_type));
      }
    }
    auto catalog_holder = CreateCatalog(options);

    // If requested, add a PreparedExpressionConstantEvaluator to the analyzer
    // options.
    std::unique_ptr<PreparedExpressionConstantEvaluator> constant_evaluator =
        nullptr;
    if (test_case_options_.GetBool(kUseConstantEvaluator)) {
      constant_evaluator =
          std::make_unique<PreparedExpressionConstantEvaluator>(
              /*options=*/EvaluatorOptions{}, options.language());
      options.set_constant_evaluator(constant_evaluator.get());
    }

    if (test_case_options_.GetString(kPrepareDatabase).empty()) {
      // Pre-initialize arenas once per test case so repeated analyses share one
      // Arena/IdStringPool and avoid allocating fresh arenas per check. Skip
      // when preparing a database so PreparedDatabase does not retain the
      // shared arenas of transient sub-checks.
      options.CreateDefaultArenasIfNotSet();
    }

    if (test_case_options_.GetBool(kParseMultiple)) {
      TestMulti(test_case, options, mode, catalog_holder.catalog(),
                &type_factory, test_result);
    } else {
      TestOne(test_case, options, mode, catalog_holder.catalog(),
              std::move(type_factory_memory), test_result);
    }
  }

 private:
  // Cached SQLBuilder verification output from standard syntax mode, reused by
  // pipe syntax mode when both produce identical SQL.
  struct SqlBuilderCachedVerification {
    bool valid = false;
    std::string builder_sql;
    std::string formatted_sql;
    std::string diff_and_shape_suffix;
  };

  static absl::Status AnalyzeStatementWithOptionalAst(
      absl::string_view sql, const ASTStatement* parsed_statement,
      const AnalyzerOptions& options, Catalog* catalog,
      TypeFactory* type_factory,
      std::unique_ptr<const AnalyzerOutput>* output) {
    if (parsed_statement != nullptr && options.AllArenasAreInitialized()) {
      return AnalyzeStatementFromParserAST(*parsed_statement, options, sql,
                                           catalog, type_factory, output);
    }
    return AnalyzeStatement(sql, options, catalog, type_factory, output);
  }

  void TestOne(const std::string& test_case, const AnalyzerOptions& options,
               absl::string_view mode, Catalog* catalog,
               std::unique_ptr<TypeFactory> type_factory_memory,
               file_based_test_driver::RunTestCaseResult* test_result) {
    TypeFactory* type_factory = type_factory_memory.get();
    std::unique_ptr<const AnalyzerOutput> output;
    absl::Status status;
    std::optional<std::string> cached_default_debug_string;
    if (mode == "statement") {
      status =
          AnalyzeStatement(test_case, options, catalog, type_factory, &output);
      ASSERT_FALSE(status.ok() && output == nullptr);

      if (status.ok()) {
        runtime_info_list_.push_back(output->runtime_info());
        cached_default_debug_string =
            output->resolved_statement()->DebugString();
        GOOGLESQL_EXPECT_OK(output->resolved_statement()->CheckNoFieldsAccessed());
      }

      // For AnalyzeStatementFromASTStatement(). `parsed_statement_for_reuse` is
      // kept alive for the remainder of this block by either
      // `analyze_from_ast_output` (on success) or `failed_stmt_parser_output`
      // (on failure).
      const ASTStatement* parsed_statement_for_reuse = nullptr;
      std::unique_ptr<const AnalyzerOutput> analyze_from_ast_output;
      std::unique_ptr<ParserOutput> failed_stmt_parser_output;
      if (!test_case_options_.GetBool(kUseSharedIdSequence)) {
        std::unique_ptr<ParserOutput> parser_output;
        ParserOptions parser_options = options.GetParserOptions();

        absl::Status parse_status =
            ParseStatement(test_case, parser_options, &parser_output);
        if (parse_status.ok()) {
          const ASTStatement* candidate_parsed_statement =
              parser_output->statement();
          const absl::Status analyze_from_ast_status =
              AnalyzeStatementFromParserOutputOwnedOnSuccess(
                  &parser_output, options, test_case, catalog, type_factory,
                  &analyze_from_ast_output);
          EXPECT_EQ(analyze_from_ast_status, status);
          if (analyze_from_ast_status.ok()) {
            ASSERT_NE(analyze_from_ast_output, nullptr);
            GOOGLESQL_EXPECT_OK(analyze_from_ast_output->resolved_statement()
                          ->CheckNoFieldsAccessed());
            EXPECT_TRUE(output != nullptr);
            if (output != nullptr) {
              EXPECT_EQ(
                  analyze_from_ast_output->resolved_statement()->DebugString(),
                  cached_default_debug_string.has_value()
                      ? *cached_default_debug_string
                      : output->resolved_statement()->DebugString());
            }
            ASSERT_EQ(nullptr, parser_output);
            parsed_statement_for_reuse = candidate_parsed_statement;
          } else {
            ASSERT_NE(nullptr, parser_output);
            parsed_statement_for_reuse = parser_output->statement();
            failed_stmt_parser_output = std::move(parser_output);
          }
        }
      }

      // Also test ExtractTableNamesFromStatement on both successful and
      // failing queries.
      EXPECT_EQ(status.ok(), output != nullptr);
      if (test_case_options_.GetBool(kTestExtractTableNames)) {
        CheckExtractTableNames(test_case, options, output.get(),
                               parsed_statement_for_reuse);
      }

      // Also test ListSelectColumnExpressionsFromFinalSelectClause on both
      // successful and failing queries.
      if (test_case_options_.GetBool(kTestListSelectExpressions)) {
        CheckListSelectExpressions(test_case, options, output.get());
      }
      // Also run the query in strict mode and ensure we get a valid result.
      CheckStrictMode(test_case, options, status, output.get(), catalog,
                      type_factory, test_result, cached_default_debug_string,
                      parsed_statement_for_reuse);

      // For successfully analyzed queries, check that replacing literals by
      // parameters produces an equivalent query. Do this only if we aren't
      // explicitly testing parse locations (in parse_locations.test), and
      // if query is marked as "EnableLiteralReplacement" - for queries
      // which by design should not give same results for parameters as for
      // literals. For example SELECT "foo" GROUP BY "foo" is valid, but
      // SELECT @p1 GROUP BY "foo" is rejected even if @p1's value is "foo".
      if (status.ok() &&
          (test_case_options_.GetString(kParseLocationRecordType).empty() ||
           googlesql_base::CaseEqual(
               test_case_options_.GetString(kParseLocationRecordType),
               ParseLocationRecordType_Name(PARSE_LOCATION_RECORD_NONE))) &&
          test_case_options_.GetBool(kEnableLiteralReplacement)) {
        GOOGLESQL_EXPECT_OK(CheckLiteralReplacement(test_case, options, catalog,
                                          output.get(),
                                          parsed_statement_for_reuse));
      }

      if (status.ok()) {
        CheckSupportedStatementKind(test_case, output->resolved_statement(),
                                    options, catalog,
                                    parsed_statement_for_reuse);

        // Deep copy the AST and verify that it copies correctly.
        std::unique_ptr<ResolvedNode> deep_copy_ast;
        CheckDeepCopyAST(output.get(), *cached_default_debug_string,
                         &deep_copy_ast);

        // Serialize and deserialize the AST and make sure it's the same.
        CheckSerializeDeserializeAST(options, catalog, type_factory, status,
                                     *output, std::move(deep_copy_ast),
                                     *cached_default_debug_string);

        // Check that Validator covers the full resolved AST.
        CheckValidatorCoverage(options, *output);
      }
    } else if (mode == "expression") {
      status =
          AnalyzeExpression(test_case, options, catalog, type_factory, &output);
      if (status.ok()) {
        GOOGLESQL_EXPECT_OK(output->resolved_expr()->CheckNoFieldsAccessed());
      }
    } else if (mode == "measure_expression") {
      ASSERT_FALSE(
          test_case_options_.GetString(kTableForMeasureExprAnalysis).empty());
      const std::vector<std::string> table_path = absl::StrSplit(
          test_case_options_.GetString(kTableForMeasureExprAnalysis), '.');
      const Table* table = nullptr;
      GOOGLESQL_ASSERT_OK(catalog->FindTable(table_path, &table));
      ASSERT_NE(table, nullptr)
          << "table_for_measure_expr_analysis "
          << IdentifierPathToString(table_path) << " not found";
      status = AnalyzeMeasureExpression(test_case, *table, *catalog,
                                        *type_factory, options, output)
                   .status();
    } else if (mode == "type") {
      // Use special-case handler since we don't get a resolved AST.
      HandleOneType(test_case, options, catalog, type_factory, test_result);
      return;
    } else {
      test_result->AddTestOutput(absl::StrCat("ERROR: Invalid mode: ", mode));
      return;
    }

    const ResolvedNodeKind guessed_node_kind = GetNextStatementKind(
        ParseResumeLocation::FromStringView(test_case), options.language());

    // Ensure that we can get the properties as well, and that the node
    // kind is consistent with GetStatementKind().
    StatementProperties extracted_statement_properties;
    GOOGLESQL_ASSERT_OK(GetStatementProperties(test_case, options.language(),
                                     &extracted_statement_properties))
        << test_case;
    if (!IsGraphDmlNodeKindRefinement(guessed_node_kind,
                                      extracted_statement_properties)) {
      EXPECT_EQ(guessed_node_kind, extracted_statement_properties.node_kind)
          << test_case
          << "\nguessed_node_kind: " << ResolvedNodeKind_Name(guessed_node_kind)
          << "\nextracted_statement_properties node_kind: "
          << ResolvedNodeKind_Name(extracted_statement_properties.node_kind);
    }

    const AnalyzerOutput* output_ptr = output.get();
    if (status.ok()) {
      absl::Status prepare_database_status =
          HandlePrepareDatabase(options,
                                /* might take ownership */ type_factory_memory,
                                /* might take ownership */ output);
      if (!prepare_database_status.ok()) {
        test_result->AddTestOutput(absl::StrCat(
            "prepare_database ERROR: ", prepare_database_status.message()));
      }
    }

    HandleOneResult(test_case, options, type_factory, catalog, mode, status,
                    output_ptr, extracted_statement_properties, test_result);
  }

  void TestMulti(absl::string_view test_case, const AnalyzerOptions& options,
                 absl::string_view mode, Catalog* catalog,
                 TypeFactory* type_factory,
                 file_based_test_driver::RunTestCaseResult* test_result) {
    ASSERT_EQ("statement", mode)
        << kParseMultiple << " only works on statements";

    ParseResumeLocation location =
        ParseResumeLocation::FromStringView(test_case);
    ParseResumeLocation location_for_extract_table_names =
        ParseResumeLocation::FromStringView(test_case);
    while (true) {
      bool at_end_of_input;
      std::unique_ptr<const AnalyzerOutput> output;

      const ResolvedNodeKind guessed_node_kind = GetNextStatementKind(location);

      // Ensure that we can get the properties as well, and that the node
      // kind is consistent with GetStatementKind().
      StatementProperties extracted_statement_properties;
      GOOGLESQL_ASSERT_OK(GetNextStatementProperties(location, options.language(),
                                           &extracted_statement_properties));
      if (!IsGraphDmlNodeKindRefinement(guessed_node_kind,
                                        extracted_statement_properties)) {
        EXPECT_EQ(guessed_node_kind, extracted_statement_properties.node_kind)
            << "\nguessed_node_kind: "
            << ResolvedNodeKind_Name(guessed_node_kind)
            << "\nstatement_properties node_kind: "
            << ResolvedNodeKind_Name(extracted_statement_properties.node_kind);
      }

      const absl::Status status = AnalyzeNextStatement(
          &location, options, catalog, type_factory, &output, &at_end_of_input);
      if (status.ok()) {
        GOOGLESQL_EXPECT_OK(output->resolved_statement()->CheckNoFieldsAccessed());
      }
      HandleOneResult(test_case, options, type_factory, catalog, mode, status,
                      output.get(), extracted_statement_properties,
                      test_result);

      if (test_case_options_.GetBool(kTestExtractTableNames)) {
        CheckExtractNextTableNames(&location_for_extract_table_names, options,
                                   location, output.get());
      }

      // Stop after EOF or error.
      // TODO If the API distinguished parse errors from analysis
      // errors, we could continue after analysis errors.
      if (at_end_of_input || !status.ok()) {
        break;
      }
    }
  }

  void HandleOneType(const std::string& test_case,
                     const AnalyzerOptions& options, Catalog* catalog,
                     TypeFactory* type_factory,
                     file_based_test_driver::RunTestCaseResult* test_result) {
    const Type* type;
    TypeModifiers type_modifiers;
    const absl::Status status = AnalyzeType(
        test_case, options, catalog, type_factory, &type, &type_modifiers);
    if (status.ok()) {
      test_result->AddTestOutput(
          type->TypeNameWithModifiers(type_modifiers, PRODUCT_INTERNAL)
              .value());

      // Test that the type's TypeName can be reparsed as the same type.
      const Type* reparsed_type;
      TypeModifiers reparsed_type_modifiers;
      const absl::Status reparse_status = AnalyzeType(
          type->TypeNameWithModifiers(type_modifiers, PRODUCT_INTERNAL).value(),
          options, catalog, type_factory, &reparsed_type,
          &reparsed_type_modifiers);
      if (!reparse_status.ok()) {
        test_result->AddTestOutput(
            AddFailure(absl::StrCat("FAILED reparsing type->DebugString: ",
                                    FormatError(reparse_status))));
      } else if (!type->Equals(reparsed_type)) {
        test_result->AddTestOutput(AddFailure(absl::StrCat(
            "FAILED: got different type on reparsing DebugString: ",
            reparsed_type->DebugString())));
      } else if (!type_modifiers.Equals(reparsed_type_modifiers)) {
        test_result->AddTestOutput(AddFailure(absl::StrCat(
            "FAILED: got different type modifiers on reparsing DebugString: ",
            reparsed_type_modifiers.DebugString())));
      }
    } else {
      test_result->AddTestOutput(absl::StrCat("ERROR: ", FormatError(status)));
    }
  }

  void AddDescendantFunctionCalls(
      const ResolvedNode* node,
      std::vector<const ResolvedNode*>& future_nodes) {
    // We do not add directly to 'future_nodes' because GetDescendantsSatisfying
    // clears its argument vector.
    std::vector<const ResolvedNode*> more_nodes;
    node->GetDescendantsSatisfying(&ResolvedNode::Is<ResolvedFunctionCallBase>,
                                   &more_nodes);
    future_nodes.insert(future_nodes.end(), more_nodes.begin(),
                        more_nodes.end());
  }

  // Checks that `node` is a ResolvedFunctionCall or
  // ResolvedAggregateFunctionCall and adds a debug string to `debug_strings`
  // and `test_result_string` if not already present in the former.
  // `debug_strings` is used to prevent duplicate function template expansions
  //     from appearing with the same test case.
  // `test_result_string` is the golden file output that we are appending to.
  absl::Status AddResultStringForTemplatedSqlFunctionCall(
      const ResolvedNode* node, absl::flat_hash_set<std::string>& debug_strings,
      std::string& test_result_string) {
    GOOGLESQL_RET_CHECK(node->Is<ResolvedFunctionCall>() ||
              node->Is<ResolvedAggregateFunctionCall>())
        << node->DebugString();
    const TemplatedSQLFunctionCall* sql_function_call = nullptr;
    std::string signature_string = "";
    if (node->node_kind() == RESOLVED_FUNCTION_CALL) {
      const auto* function_call =
          static_cast<const ResolvedFunctionCall*>(node);
      GOOGLESQL_RET_CHECK(
          function_call->function_call_info()->Is<TemplatedSQLFunctionCall>())
          << function_call->function_call_info()->DebugString();
      sql_function_call = function_call->function_call_info()
                              ->GetAs<TemplatedSQLFunctionCall>();
      signature_string = function_call->signature().DebugString(
          function_call->function()->FullName(),
          /*verbose=*/true);
    } else if (node->node_kind() == RESOLVED_AGGREGATE_FUNCTION_CALL) {
      const auto* function_call = node->GetAs<ResolvedAggregateFunctionCall>();
      GOOGLESQL_RET_CHECK(
          function_call->function_call_info()->Is<TemplatedSQLFunctionCall>())
          << function_call->function_call_info()->DebugString();
      sql_function_call = function_call->function_call_info()
                              ->GetAs<TemplatedSQLFunctionCall>();
      signature_string = function_call->signature().DebugString(
          function_call->function()->FullName(),
          /*verbose=*/true);
    }
    std::string templated_expr_debug_str =
        sql_function_call->expr()->DebugString();
    std::string debug_string = absl::StrCat(
        "\n\nWith Templated SQL function call:\n  ", signature_string,
        "\ncontaining resolved templated expression:\n",
        templated_expr_debug_str);
    for (const auto& agg_expr :
         sql_function_call->aggregate_expression_list()) {
      absl::StrAppend(
          &debug_string, "\n  ",
          absl::StripSuffix(
              absl::StrReplaceAll(agg_expr->DebugString(), {{"\n", "\n    "}}),
              "    "));
    }
    if (debug_strings.insert(debug_string).second) {
      absl::StrAppend(&test_result_string, debug_string);
      absl::StripTrailingAsciiWhitespace(&test_result_string);
    }
    return absl::OkStatus();
  }

  // Similar to `AddResultStringForTemplatedSqlFunctionCall`, but for
  // ResolvedTVFScan nodes.
  absl::Status AddResultStringForTemplatedSqlTvf(
      const ResolvedTVFScan* node,
      absl::flat_hash_set<std::string>& debug_strings,
      std::string& test_result_string) {
    GOOGLESQL_RET_CHECK(node->signature()->Is<TemplatedSQLTVFSignature>())
        << node->signature()->DebugString();
    const auto* tvf_signature =
        node->signature()->GetAs<TemplatedSQLTVFSignature>();
    std::string templated_query_debug_str =
        tvf_signature->resolved_templated_query()->DebugString();
    const std::string debug_string = absl::StrCat(
        "\n\nWith Templated SQL TVF signature:\n  ", node->tvf()->FullName(),
        node->signature()->DebugString(/*verbose=*/true),
        "\ncontaining resolved templated query:\n", templated_query_debug_str);
    if (debug_strings.insert(debug_string).second) {
      absl::StrAppend(&test_result_string, debug_string);
      absl::StripTrailingAsciiWhitespace(&test_result_string);
    }
    return absl::OkStatus();
  }

  absl::Status AddResultStringsForTemplatedSqlObjects(
      const ResolvedNode* node, std::string& test_result_string) {
    if (node == nullptr) return absl::OkStatus();

    GOOGLESQL_ASSIGN_OR_RETURN(
        std::vector<const ResolvedNode*> templated_function_calls,
        TemplatedFunctionCallVisitor::FindTemplatedFunctionCalls(node));

    absl::flat_hash_set<std::string> debug_strings;
    if (!templated_function_calls.empty()) {
      absl::StripTrailingAsciiWhitespace(&test_result_string);
    }
    for (const ResolvedNode* node : templated_function_calls) {
      if (node->Is<ResolvedTVFScan>()) {
        GOOGLESQL_RETURN_IF_ERROR(AddResultStringForTemplatedSqlTvf(
            node->GetAs<ResolvedTVFScan>(), debug_strings, test_result_string));
      } else {
        GOOGLESQL_RETURN_IF_ERROR(AddResultStringForTemplatedSqlFunctionCall(
            node, debug_strings, test_result_string));
      }
    }
    return absl::OkStatus();
  }

  // If the resolved AST includes ResolvedPipeDescribe, include the
  // output from DESCRIBE in the test file.
  absl::Status AddDescribeOutput(const ResolvedNode* node,
                                 std::string& test_result_string) {
    std::vector<const ResolvedNode*> describe_scans;
    node->GetDescendantsSatisfying(&ResolvedNode::Is<ResolvedDescribeScan>,
                                   &describe_scans);

    for (const ResolvedNode* node : describe_scans) {
      absl::StrAppend(&test_result_string, "\n\n[DESCRIBE output]\n");

      const ResolvedDescribeScan* describe_scan =
          node->GetAs<ResolvedDescribeScan>();
      const ResolvedExpr* value_expr = describe_scan->describe_expr()->expr();
      GOOGLESQL_RET_CHECK(value_expr->Is<ResolvedLiteral>());
      const Value& value = value_expr->GetAs<ResolvedLiteral>()->value();
      GOOGLESQL_RET_CHECK(!value.is_null());
      if (value.type()->IsString()) {
        absl::StrAppend(&test_result_string, value.ToString());
      } else {
        absl::StrAppend(&test_result_string, value.DebugString());
      }
    }
    return absl::OkStatus();
  }

  void ExtractTableResolutionTimeInfoMapAsString(absl::string_view test_case,
                                                 const AnalyzerOptions& options,
                                                 TypeFactory* type_factory,
                                                 Catalog* catalog,
                                                 std::string* output) {
    std::unique_ptr<ParserOutput> parser_output;
    TableResolutionTimeInfoMap table_resolution_time_info_map;
    const absl::Status status = ExtractTableResolutionTimeFromStatement(
        test_case, options, type_factory, catalog,
        &table_resolution_time_info_map, &parser_output);
    *output = FormatTableResolutionTimeInfoMap(status,
                                               table_resolution_time_info_map);
  }

  void ExtractTableResolutionTimeInfoMapFromASTAsString(
      absl::string_view test_case, const AnalyzerOptions& options,
      TypeFactory* type_factory, Catalog* catalog, std::string* output,
      std::string* output_with_deferred_analysis) {
    std::unique_ptr<ParserOutput> parser_output;
    absl::Status status =
        ParseStatement(test_case, options.GetParserOptions(), &parser_output);
    status = MaybeUpdateErrorFromPayload(options.error_message_options(),
                                         test_case, status);
    TableResolutionTimeInfoMap table_resolution_time_info_map;
    if (status.ok()) {
      absl::Status status = ExtractTableResolutionTimeFromASTStatement(
          *parser_output->statement(), options, test_case, type_factory,
          catalog, &table_resolution_time_info_map);
      *output = FormatTableResolutionTimeInfoMap(
          status, table_resolution_time_info_map);

      auto deferred_extract_helper =
          [&parser_output, &options, test_case, type_factory, catalog,
           &table_resolution_time_info_map]() -> absl::Status {
        GOOGLESQL_RETURN_IF_ERROR(ExtractTableResolutionTimeFromASTStatement(
            *parser_output->statement(), options, test_case,
            /* type_factory = */ nullptr, /* catalog = */ nullptr,
            &table_resolution_time_info_map));
        for (auto& entry : table_resolution_time_info_map) {
          for (TableResolutionTimeExpr& expr : entry.second.exprs) {
            EXPECT_EQ(nullptr, expr.analyzer_output_with_expr);
            GOOGLESQL_RETURN_IF_ERROR(AnalyzeExpressionFromParserAST(
                *expr.ast_expr, options, test_case, type_factory, catalog,
                &expr.analyzer_output_with_expr));
          }
        }
        return absl::OkStatus();
      };
      status = deferred_extract_helper();
      *output_with_deferred_analysis = FormatTableResolutionTimeInfoMap(
          status, table_resolution_time_info_map);
    } else {
      *output = *output_with_deferred_analysis =
          FormatTableResolutionTimeInfoMap(status,
                                           table_resolution_time_info_map);
    }
  }

  void CheckExtractedStatementProperties(
      const ResolvedStatement* resolved_statement,
      const StatementProperties& extracted_statement_properties,
      file_based_test_driver::RunTestCaseResult* test_result) {
    // Check that the statement we resolved matches the statement kind we
    // extracted in GetStatementProperties().  Note that we do not check
    // the extracted StatementCategory, since it derives directly from
    // the statement's ResolvedNodeKind (we assume that if the ResolvedNodeKind
    // matches, that the StatementCategory also matches.
    if (extracted_statement_properties.node_kind == RESOLVED_LITERAL) {
      // RESOLVED_LITERAL indicates failure to identify a statement.
      test_result->AddTestOutput(AddFailure(
          "FAILED extracting statement kind. GetNextStatementProperties "
          "failed to find any possible kind."));
    } else if ((resolved_statement->node_kind() ==
                    RESOLVED_GENERALIZED_QUERY_STMT ||
                resolved_statement->node_kind() ==
                    RESOLVED_TERMINAL_QUERY_STMT) &&
               extracted_statement_properties.node_kind ==
                   RESOLVED_QUERY_STMT) {
      // This case is allowed because ResolvedGeneralizedQueryStmt and
      // ResolvedTerminalQueryStmt are expected forms for some complex
      // ASTQueryStatement patterns.
      // e.g. If we have a query containing pipe FORK or FINISH, the statement
      // is detected as a QueryStmt based on the prefix, but resolved to a
      // GeneralizedQueryStmt or TerminalQueryStmt.
    } else if (resolved_statement->node_kind() ==
               RESOLVED_ALTER_TABLE_SET_OPTIONS_STMT) {
      // TODO: AST_ALTER_TABLE_STATEMENT sometimes will return
      // RESOLVED_ALTER_TABLE_SET_OPTIONS_STMT for backward compatibility.
      // Disable the resulting test failure for now.
    } else {
      ResolvedNodeKind found_node_kind = resolved_statement->node_kind();
      if (found_node_kind == RESOLVED_STATEMENT_WITH_PIPE_OPERATORS_STMT) {
        // This wrapper statement is added based on a suffix, which
        // GetStatementKind doesn't see.  We expect to get the statement kind
        // from the initial statement.
        found_node_kind =
            resolved_statement->GetAs<ResolvedStatementWithPipeOperatorsStmt>()
                ->statement()
                ->node_kind();
      }
      if (found_node_kind != extracted_statement_properties.node_kind) {
        test_result->AddTestOutput(AddFailure(absl::StrCat(
            "FAILED extracting statement kind. Extracted kind ",
            ResolvedNodeKindToString(extracted_statement_properties.node_kind),
            ", actual kind ", resolved_statement->node_kind_string())));
      }
    }

    // Check whether the statement is CREATE TEMP matches the extracted
    // info.
    if (resolved_statement->Is<ResolvedCreateStatement>()) {
      const ResolvedCreateStatement* create_statement =
          resolved_statement->GetAs<ResolvedCreateStatement>();
      if ((create_statement->create_scope() ==
           ResolvedCreateStatementEnums::CREATE_TEMP) !=
          extracted_statement_properties.is_create_temporary_object) {
        test_result->AddTestOutput(AddFailure(absl::StrCat(
            "FAILED extracting whether statement is CREATE TEMP. "
            "Extracted is_create_temporary_object: ",
            extracted_statement_properties.is_create_temporary_object,
            ", statement: ", create_statement->DebugString())));
      }
    } else if (extracted_statement_properties.is_create_temporary_object) {
      test_result->AddTestOutput(AddFailure(absl::StrCat(
          "FAILED extracting whether statement is CREATE TEMP. "
          "Extracted is_create_temporary_object: ",
          extracted_statement_properties.is_create_temporary_object,
          ", statement: ", resolved_statement->DebugString())));
    }

    // Check that the number of top level statement hints match the number of
    // extracted hints.
    if (resolved_statement->hint_list().size() !=
        extracted_statement_properties.statement_level_hints.size()) {
      test_result->AddTestOutput(AddFailure(absl::StrCat(
          "FAILED extracting statement level hints.  Number of extracted "
          "hints (",
          extracted_statement_properties.statement_level_hints.size(),
          "), actual number of hints(", resolved_statement->hint_list().size(),
          ")")));
    }
  }

  void HandleOneResult(
      absl::string_view test_case, const AnalyzerOptions& options,
      TypeFactory* type_factory, Catalog* catalog, absl::string_view mode,
      const absl::Status& status, const AnalyzerOutput* output,
      const StatementProperties& extracted_statement_properties,
      file_based_test_driver::RunTestCaseResult* test_result) {
    ResolvedNode::DebugStringConfig debug_string_config;
    debug_string_config.use_box_glyphs =
        test_case_options_.GetBool(kDebugStringUseBoxGlyphs);
    debug_string_config.linear_mode =
        test_case_options_.GetBool(kDebugStringLinearMode);
    debug_string_config.omit_pipe_input_scan_field =
        test_case_options_.GetBool(kDebugStringOmitPipeInputScanField);

    std::string initial_node_debug_string;
    std::string test_result_string;
    if (status.ok()) {
      const ResolvedStatement* resolved_statement =
          output->resolved_statement();
      const ResolvedExpr* resolved_expr = output->resolved_expr();

      const ResolvedNode* node;
      if (resolved_statement != nullptr) {
        ASSERT_TRUE(resolved_expr == nullptr);
        node = resolved_statement;
      } else {
        ASSERT_TRUE(resolved_expr != nullptr);
        node = resolved_expr;
      }

      node->ClearFieldsAccessed();
      // Note: DebugString() is always computed, even when kShowResolvedAST is
      // false, so we verify that DebugString() does not crash and does not
      // accidentally mark fields as accessed.
      initial_node_debug_string = node->DebugString(debug_string_config);
      GOOGLESQL_ASSERT_OK(node->CheckNoFieldsAccessed());
      if (test_case_options_.GetBool(kValidateColumnVisibility)) {
        // Rerun ColumnVisibilityChecker alone to check that it doesn't set any
        // field accessed bits.
        ColumnVisibilityChecker checker;
        GOOGLESQL_ASSERT_OK(checker.CheckRoot(node));
        GOOGLESQL_EXPECT_OK(node->CheckNoFieldsAccessed())
            << "ColumnVisibilityChecker should not mark fields accessed";
      }
      if (test_case_options_.GetBool(kShowResolvedAST)) {
        test_result_string = initial_node_debug_string;
      }
      absl::StripTrailingAsciiWhitespace(&test_result_string);

      // Append strings for any resolved templated objects in 'output'.
      GOOGLESQL_ASSERT_OK(
          AddResultStringsForTemplatedSqlObjects(node, test_result_string));

      // If the resolved AST includes ResolvedPipeDescribe, include the
      // output from DESCRIBE in the test file.
      GOOGLESQL_EXPECT_OK(AddDescribeOutput(node, test_result_string));

      // Check that the statement we resolved matches the statement properties
      // we extracted with GetStatementProperties.
      if (resolved_statement != nullptr) {
        CheckExtractedStatementProperties(
            resolved_statement, extracted_statement_properties, test_result);
      }

      if (!output->deprecation_warnings().empty()) {
        for (const absl::Status& warning : output->deprecation_warnings()) {
          // FormatError() also prints the attached DeprecationWarning.
          absl::StrAppend(&test_result_string, "\n\nDEPRECATION WARNING:\n",
                          FormatError(warning));
        }
      }
    } else {
      // This hides generic::INVALID_ARGUMENT, which is the normal error
      // code, and formats error location as " [at line:column]".
      // Other error codes will be shown unchanged.
      test_result_string = absl::StrCat("ERROR: ", FormatError(status));

      EXPECT_NE(status.code(), absl::StatusCode::kUnknown)
          << "UNKNOWN errors are not expected";

      if (test_case_options_.GetString(kAllowInternalErrorTodoBug).empty()) {
        EXPECT_NE(status.code(), absl::StatusCode::kInternal)
            << "Query cannot return internal error without non-empty ["
            << kAllowInternalErrorTodoBug << "] option: " << status;
      }

      if (status.code() != absl::StatusCode::kInternal &&
          test_case_options_.GetBool(kExpectErrorLocation) &&
          options.error_message_mode() != ERROR_MESSAGE_WITH_PAYLOAD) {
        if (test_case_options_.GetBool(kEnhancedErrorRedaction)) {
          EXPECT_FALSE(absl::StrContains(status.message(), " [at "))
              << "Error location was not redacted: " << status;
        } else {
          EXPECT_TRUE(absl::StrContains(status.message(), " [at "))
              << "Error message has no ErrorLocation: " << status;
        }
      }
    }

    if (test_case_options_.GetBool(kShowExtractedTableNames)) {
      std::set<std::vector<std::string>> table_names;
      StringLiteralTableNamesSet string_literal_table_names;
      const absl::Status extract_status = ExtractTableNamesFromStatement(
          test_case, options, &table_names, /*tvf_names=*/nullptr,
          &string_literal_table_names);

      std::string table_names_string = "Extracted table names:\n";
      if (!extract_status.ok()) {
        absl::StrAppend(&table_names_string,
                        "ERROR: ", FormatError(extract_status));
      } else {
        for (const std::vector<std::string>& path : table_names) {
          absl::StrAppend(&table_names_string, IdentifierPathToString(path),
                          "\n");
        }
        // STRING literal table references are shown as literals.
        for (const std::string& table_literal : string_literal_table_names) {
          absl::StrAppend(&table_names_string,
                          ToSingleQuotedStringLiteral(table_literal), "\n");
        }
      }

      test_result_string =
          absl::StrCat(table_names_string, "\n", test_result_string);
      absl::StripAsciiWhitespace(&test_result_string);
    }

    if (test_case_options_.GetBool(kShowTableResolutionTime)) {
      std::string table_resolution_time_str;
      ExtractTableResolutionTimeInfoMapAsString(test_case, options,
                                                type_factory, catalog,
                                                &table_resolution_time_str);
      std::string table_resolution_time_str_from_ast;
      std::string table_resolution_time_str_from_ast_with_deferred_analysis;
      ExtractTableResolutionTimeInfoMapFromASTAsString(
          test_case, options, type_factory, catalog,
          &table_resolution_time_str_from_ast,
          &table_resolution_time_str_from_ast_with_deferred_analysis);
      EXPECT_EQ(table_resolution_time_str, table_resolution_time_str_from_ast);
      EXPECT_EQ(table_resolution_time_str,
                table_resolution_time_str_from_ast_with_deferred_analysis);
      test_result_string =
          absl::StrCat("Table resolution time:\n", table_resolution_time_str,
                       "\n", test_result_string);
      absl::StripTrailingAsciiWhitespace(&test_result_string);
    }

    if (test_case_options_.GetBool(kRunSqlBuilder) &&
        // We do not run the SQLBuilder if the original query failed analysis.
        output != nullptr) {
      std::string result_string;
      TestSqlBuilder(test_case, options, catalog, mode == "statement", output,
                     &result_string);
      absl::StrAppend(&test_result_string, "\n\n", result_string);
      absl::StripAsciiWhitespace(&test_result_string);
    }

    if (mode == "statement" &&
        !test_case_options_.GetBool(kDoNotShowReplacedLiterals) &&
        !test_case_options_.GetString(kParseLocationRecordType).empty() &&
        !googlesql_base::CaseEqual(
            test_case_options_.GetString(kParseLocationRecordType),
            ParseLocationRecordType_Name(PARSE_LOCATION_RECORD_NONE)) &&
        // We do not print the literal-free string if the original query failed
        // analysis.
        output != nullptr) {
      std::string result_string;
      TestLiteralReplacementInGoldens(test_case, options, output,
                                      &result_string);
      absl::StrAppend(&test_result_string, "\n\n", result_string);
      absl::StripAsciiWhitespace(&test_result_string);
    }

    if (test_case_options_.GetBool(kAllowUndeclaredParameters) &&
        // We do not print the untyped parameters if the original query failed
        // analysis.
        output != nullptr) {
      std::string result_string;
      TestUndeclaredParameters(output, &result_string);
      absl::StrAppend(&test_result_string, "\n\n", result_string);
      absl::StripAsciiWhitespace(&test_result_string);
    }

    if (test_case_options_.GetBool(kShowReferencedPropertyGraphs) &&
        output != nullptr) {
      std::string result_string;
      TestReferencedPropertyGraph(output, &result_string);
      absl::StrAppend(&test_result_string, "\n\n", result_string);
      absl::StripAsciiWhitespace(&test_result_string);
    }

    GOOGLESQL_ASSERT_OK_AND_ASSIGN(AnalyzerTestRewriteGroups rewrite_groups,
                         GetEnabledRewrites(test_case_options_));
    if (!rewrite_groups.empty() &&
        // We do not print the rewritten AST if the original query failed
        // analysis.
        status.ok() && output != nullptr) {
      struct RewriteGroupOutcome {
        absl::Status status;
        std::string ast_debug;
        std::string sqlbuilder_output;
        std::vector<std::string> rewrite_group_keys;
        std::unique_ptr<AnalyzerOutput> first_rewrite_output;
        std::string key() const {
          return std::string(status.ok() ? ast_debug : status.message());
        }
      };

      // Compute the pre-rewrite result string, which consists of the AST and
      // any templated SQL objects. Rewrites can also be applied to templated
      // SQL objects which may be nested inside of other SQL objects. In this
      // case the debug string of the main statement's AST will be the same, but
      // the templated SQL objects will have different ASTs.
      std::string pre_rewrite_result_string;
      if (output->resolved_statement() != nullptr) {
        pre_rewrite_result_string = initial_node_debug_string;
        GOOGLESQL_ASSERT_OK(AddResultStringsForTemplatedSqlObjects(
            output->resolved_statement(), pre_rewrite_result_string));
      }

      std::vector<RewriteGroupOutcome> rewrite_group_results;
      absl::flat_hash_map<std::string, int64_t> rewrite_group_result_map;
      for (auto& [key, rewrites] : rewrite_groups) {
        RewriteGroupOutcome outcome;
        // Copy the analyzer output so it can be rewritten. Normally we wouldn't
        // care about keeping the original output and would just move it in.
        GOOGLESQL_ASSERT_OK_AND_ASSIGN(std::unique_ptr<AnalyzerOutput> rewrite_output,
                             CopyAnalyzerOutput(*output));
        AnalyzerOptions rewrite_options(options);
        rewrite_options.set_enabled_rewrites(rewrites);
        outcome.status = RewriteResolvedAst(rewrite_options, test_case, catalog,
                                            type_factory, *rewrite_output);

        if (outcome.status.ok()) {
          GOOGLESQL_EXPECT_OK(rewrite_output->resolved_node()->CheckNoFieldsAccessed());
        }

        const bool is_rewrite_stmt =
            outcome.status.ok() &&
            rewrite_output->resolved_statement() != nullptr;
        if (is_rewrite_stmt) {
          outcome.ast_debug = rewrite_output->resolved_statement()->DebugString(
              debug_string_config);
          // Append strings for any resolved templated objects in 'output'.
          GOOGLESQL_ASSERT_OK(AddResultStringsForTemplatedSqlObjects(
              rewrite_output->resolved_statement(), outcome.ast_debug));
          if (outcome.ast_debug == pre_rewrite_result_string) {
            continue;
          }
        } else if (outcome.status.ok()) {
          ASSERT_NE(rewrite_output->resolved_expr(), nullptr);
          outcome.ast_debug =
              rewrite_output->resolved_expr()->DebugString(debug_string_config);
          if (outcome.ast_debug == initial_node_debug_string) {
            continue;
          }
        }
        std::string outcome_key = outcome.key();
        auto existing_it = rewrite_group_result_map.find(outcome_key);
        const bool run_sql_builder = test_case_options_.GetBool(kRunSqlBuilder);
        bool can_skip_duplicate_sql_builder = false;
        if (outcome.status.ok() && run_sql_builder &&
            existing_it != rewrite_group_result_map.end()) {
          const AnalyzerOutput* prev_out =
              rewrite_group_results[existing_it->second]
                  .first_rewrite_output.get();
          ASSERT_NE(prev_out, nullptr);
          if (InternalAnalyzerOutputProperties::GetTargetSyntaxMap(
                  rewrite_output->analyzer_output_properties())
                  .empty() &&
              InternalAnalyzerOutputProperties::GetTargetSyntaxMap(
                  prev_out->analyzer_output_properties())
                  .empty()) {
            if (is_rewrite_stmt) {
              ASSERT_NE(prev_out->resolved_statement(), nullptr);
              can_skip_duplicate_sql_builder =
                  CompareNode(prev_out->resolved_statement(),
                              rewrite_output->resolved_statement());
            } else {
              ASSERT_NE(prev_out->resolved_expr(), nullptr);
              can_skip_duplicate_sql_builder = CompareNode(
                  prev_out->resolved_expr(), rewrite_output->resolved_expr());
            }
            if (!can_skip_duplicate_sql_builder) {
              rewrite_output->resolved_node()->ClearFieldsAccessed();
            }
          }
        }
        if (outcome.status.ok() && run_sql_builder &&
            !can_skip_duplicate_sql_builder) {
          TestSqlBuilder(test_case, options, catalog, is_rewrite_stmt,
                         rewrite_output.get(), &outcome.sqlbuilder_output);
        }
        size_t outcome_index = 0;
        if (existing_it != rewrite_group_result_map.end()) {
          outcome_index = existing_it->second;
        } else {
          if (outcome.status.ok() && run_sql_builder) {
            outcome.first_rewrite_output = std::move(rewrite_output);
          }
          outcome_index = rewrite_group_results.size();
          rewrite_group_results.push_back(std::move(outcome));
          rewrite_group_result_map.emplace(std::move(outcome_key),
                                           outcome_index);
        }
        rewrite_group_results[outcome_index].rewrite_group_keys.push_back(key);
      }
      if (!rewrite_group_results.empty()) {
        if (rewrite_group_results.size() == 1 &&
            !rewrite_group_results[0].status.ok()) {
          test_result_string =
              absl::StrCat("[PRE-REWRITE AST]\n", test_result_string);
        }
        for (auto& outcome : rewrite_group_results) {
          std::string groups = absl::StrJoin(outcome.rewrite_group_keys, "|");
          if (rewrite_group_results.size() > 1) {
            absl::StrAppend(&test_result_string,
                            "\n\n[[ REWRITER ARTIFACTS FOR RULE GROUPS '",
                            groups, "' ]]");
          }
          if (!outcome.status.ok()) {
            absl::StrAppend(&test_result_string,
                            "\n\nRewrite ERROR: ", FormatError(outcome.status));
          } else {
            if (test_case_options_.GetBool(kShowResolvedAST) &&
                !outcome.ast_debug.empty()) {
              absl::StrAppend(&test_result_string, "\n\n[REWRITTEN AST]\n",
                              outcome.ast_debug);
              absl::StripTrailingAsciiWhitespace(&test_result_string);
            }
            absl::StrAppend(&test_result_string, "\n\n",
                            outcome.sqlbuilder_output);
            absl::StripTrailingAsciiWhitespace(&test_result_string);
          }
        }
      }
    }

    // If `allow_internal_error_todo_bug` is set, redact GOOGLESQL_RET_CHECK messages in
    // test output, and enforce that the text starts with a bug number. If not
    // enabled, disallow GOOGLESQL_RET_CHECK messages in test output.
    if (!test_case_options_.GetString(kAllowInternalErrorTodoBug).empty()) {
      EXPECT_THAT(test_case_options_.GetString(kAllowInternalErrorTodoBug),
                  ::testing::StartsWith("b/"))
          << "The [" << kAllowInternalErrorTodoBug
          << "] option must start with a TODO bug reference, for example: ["
          << kAllowInternalErrorTodoBug << "=b/123 - Description of issue]";
      RE2::GlobalReplace(&test_result_string,
                         R"regexp(GOOGLESQL_RET_CHECK failure \([^)]+\))regexp",
                         "RET_CHECK failure (<location redacted>)");
    } else {
      EXPECT_THAT(test_result_string,
                  Not(testing::HasSubstr("RET_CHECK failure (")))
          << "Test output contains a GOOGLESQL_RET_CHECK failure. This can be allowed "
             "temporarily by setting the option with a TODO bug: ["
          << kAllowInternalErrorTodoBug << "=b/123 - Description of issue]";
    }

    // Skip adding a second output if it would be empty and we've already got
    // an output string.
    if (!test_result_string.empty() || test_result->test_outputs().empty()) {
      test_result->AddTestOutput(test_result_string);
    }

    if (test_dumper_callback_ != nullptr) {
      if (status.ok()) {
        test_dumper_callback_(test_case, test_case_options_, options, output,
                              test_result);
      } else {
        test_dumper_callback_(test_case, test_case_options_, options, status,
                              test_result);
      }
    }
  }

  // This fully handles 'prepare_database' (including ignoring it).
  absl::Status HandlePrepareDatabase(
      const AnalyzerOptions& options,
      std::unique_ptr<TypeFactory>& type_factory,
      std::unique_ptr<const AnalyzerOutput>& output) {
    std::string prepare_database_name =
        test_case_options_.GetString(kPrepareDatabase);
    if (prepare_database_name.empty()) {
      return absl::OkStatus();
    }
    std::string use_database_name = test_case_options_.GetString(kUseDatabase);
    std::string suppressed_functions =
        test_case_options_.GetString(kSuppressFunctions);
    GOOGLESQL_RET_CHECK(suppressed_functions.empty())
        << "prepare_database with suppress_functions not yet supported";
    bool new_database = prev_prepare_database_name_.empty() ||
                        prev_prepare_database_name_ != prepare_database_name;
    prev_prepare_database_name_ = prepare_database_name;
    CatalogFactory::PreparedDatabase* database_entry = nullptr;
    if (new_database) {
      GOOGLESQL_ASSIGN_OR_RETURN(database_entry,
                       catalog_factory_.CreateDatabase(
                           prepare_database_name, use_database_name,
                           options.language(), /* suppress_functions*/ {}));
    } else {
      GOOGLESQL_ASSIGN_OR_RETURN(database_entry, catalog_factory_.GetMutableDatabase(
                                           prepare_database_name));
    }
    ABSL_CHECK_NE(database_entry, nullptr);

    GOOGLESQL_RET_CHECK(output->resolved_statement() != nullptr);
    switch (output->resolved_statement()->node_kind()) {
      case RESOLVED_CREATE_FUNCTION_STMT: {
        GOOGLESQL_ASSIGN_OR_RETURN(std::unique_ptr<Function> function,
                         MakeFunctionFromCreateFunction(
                             *output->resolved_statement()
                                  ->GetAs<ResolvedCreateFunctionStmt>(),
                             /*function_options=*/nullptr));
        if (!database_entry->mutable_catalog()->AddOwnedFunctionIfNotPresent(
                &function)) {
          return absl::InvalidArgumentError(absl::StrFormat(
              "prepare_database duplicate function definition %s",
              function->DebugString()));
        }
        break;
      }
      case RESOLVED_CREATE_TABLE_STMT: {
        GOOGLESQL_ASSIGN_OR_RETURN(
            std::unique_ptr<SimpleTable> table,
            MakeTableFromCreateTable(*output->resolved_statement()
                                          ->GetAs<ResolvedCreateTableStmt>()));
        const std::string table_name = table->Name();
        if (!database_entry->mutable_catalog()->AddOwnedTableIfNotPresent(
                table_name, std::move(table))) {
          return absl::InvalidArgumentError(absl::StrFormat(
              "prepare_database duplicate table definition %s", table_name));
        }
        break;
      }
      case RESOLVED_CREATE_TABLE_FUNCTION_STMT: {
        GOOGLESQL_ASSIGN_OR_RETURN(std::unique_ptr<TableValuedFunction> tvf,
                         MakeTVFFromCreateTableFunction(
                             *output->resolved_statement()
                                  ->GetAs<ResolvedCreateTableFunctionStmt>()));
        if (!database_entry->mutable_catalog()
                 ->AddOwnedTableValuedFunctionIfNotPresent(&tvf)) {
          return absl::InvalidArgumentError(absl::StrFormat(
              "prepare_database duplicate TVF definition %s", tvf->Name()));
        }
        break;
      }
      case RESOLVED_CREATE_CONSTANT_STMT: {
        GOOGLESQL_ASSIGN_OR_RETURN(std::unique_ptr<SQLConstant> owned_constant,
                         MakeConstantFromCreateConstant(
                             *output->resolved_statement()
                                  ->GetAs<ResolvedCreateConstantStmt>()));
        if (options.constant_evaluator() != nullptr) {
          GOOGLESQL_RETURN_IF_ERROR(owned_constant->SetEvaluationResult(
              options.constant_evaluator()->Evaluate(
                  *owned_constant->constant_expression())));
        }

        const SQLConstant* constant = owned_constant.get();
        if (!database_entry->mutable_catalog()->AddOwnedConstantIfNotPresent(
                std::move(owned_constant))) {
          return absl::InvalidArgumentError(absl::StrFormat(
              "prepare_database duplicate constant definition %s",
              constant->Name()));
        }
        break;
      }
      default:
        return absl::InvalidArgumentError(
            absl::StrFormat("prepare_database does not support %s",
                            output->resolved_statement()->node_kind_string()));
    }
    database_entry->TakeOwnership(std::move(type_factory));
    database_entry->TakeOwnership(std::move(output));

    return absl::OkStatus();
  }

  static std::vector<std::string> ToLower(
      const std::vector<std::string>& path) {
    std::vector<std::string> result;
    for (const std::string& identifier : path) {
      result.push_back(absl::AsciiStrToLower(identifier));
    }
    return result;
  }

  void CheckListSelectExpressions(absl::string_view test_case,
                                  const AnalyzerOptions& options,
                                  const AnalyzerOutput* analyzer_output) {
    const absl::StatusOr<std::vector<absl::string_view>>
        extracted_sql_expressions =
            ListSelectColumnExpressionsFromFinalSelectClause(
                test_case, options.language());

    if (absl::IsInvalidArgument(extracted_sql_expressions.status()) ||
        absl::IsUnimplemented(extracted_sql_expressions.status())) {
      return;
    }
    // If ListSelectColumnExpressionsFromFinalSelectClause failed, analysis
    // should have failed too.
    if (analyzer_output == nullptr) {
      // We can't validate anything about the ListSelectColumnExpressions output
      // if analysis fails.
      return;
    }

    if (!analyzer_output->resolved_statement()->Is<ResolvedQueryStmt>()) {
      // Only ResolvedQueryStmt is supported by
      // ListSelectColumnExpressionsFromFinalSelectClause API
      return;
    }
    GOOGLESQL_EXPECT_OK(extracted_sql_expressions.status());
    const ResolvedQueryStmt* query_stmt =
        analyzer_output->resolved_statement()->GetAs<ResolvedQueryStmt>();
    EXPECT_EQ(extracted_sql_expressions->size(),
              query_stmt->output_column_list_size());
  }

  void CheckExtractTableNames(absl::string_view test_case,
                              const AnalyzerOptions& options,
                              const AnalyzerOutput* analyzer_output,
                              const ASTStatement* parsed_statement = nullptr) {
    {
      // For ExtractTableNamesFromStatement()
      std::set<std::vector<std::string>> extracted_table_names;
      StringLiteralTableNamesSet extracted_string_literal_table_names;
      const absl::Status find_tables_status = ExtractTableNamesFromStatement(
          test_case, options, &extracted_table_names, /*tvf_names=*/nullptr,
          &extracted_string_literal_table_names);
      CheckExtractTableResult(find_tables_status, extracted_table_names,
                              extracted_string_literal_table_names,
                              analyzer_output);
    }
    {
      // For ExtractTableNamesFromASTStatement()
      std::set<std::vector<std::string>> extracted_table_names;
      StringLiteralTableNamesSet extracted_string_literal_table_names;

      std::unique_ptr<ParserOutput> parser_output;
      const ASTStatement* stmt = parsed_statement;
      if (stmt == nullptr &&
          ParseStatement(test_case, options.GetParserOptions(), &parser_output)
              .ok()) {
        stmt = parser_output->statement();
      }
      if (stmt != nullptr) {
        const absl::Status find_tables_status =
            ExtractTableNamesFromASTStatement(
                *stmt, options, test_case, &extracted_table_names,
                /*tvf_names=*/nullptr, &extracted_string_literal_table_names);
        CheckExtractTableResult(find_tables_status, extracted_table_names,
                                extracted_string_literal_table_names,
                                analyzer_output);
      }
    }
  }

  void CheckExtractNextTableNames(
      ParseResumeLocation* location, const AnalyzerOptions& options,
      const ParseResumeLocation& location_for_analysis,
      const AnalyzerOutput* analyzer_output) {
    std::set<std::vector<std::string>> extracted_table_names;
    StringLiteralTableNamesSet extracted_string_literal_table_names;
    bool at_end_of_input;
    const absl::Status find_tables_status = ExtractTableNamesFromNextStatement(
        location, options, &extracted_table_names, &at_end_of_input,
        /*tvf_names=*/nullptr, &extracted_string_literal_table_names);
    CheckExtractTableResult(find_tables_status, extracted_table_names,
                            extracted_string_literal_table_names,
                            analyzer_output);
    EXPECT_EQ(location->byte_position(), location_for_analysis.byte_position());
  }

  void CheckExtractTableResult(
      const absl::Status& find_tables_status,
      const std::set<std::vector<std::string>>& extracted_table_names,
      const StringLiteralTableNamesSet& extracted_string_literal_table_names,
      const AnalyzerOutput* analyzer_output) {
    if (!find_tables_status.ok()) {
      // If ExtractTableNames failed, analysis should have failed too.
      EXPECT_TRUE(analyzer_output == nullptr)
          << "ExtractTableNames failed but query analysis succeeded: "
          << find_tables_status;
      return;
    }

    if (analyzer_output == nullptr) {
      // The full statement is not valid.  We can't check that ExtractTables
      // output makes sense.
      return;
    }

    class ScannedTablesCollector : public ResolvedASTVisitor {
     public:
      explicit ScannedTablesCollector(bool is_alter_table_stmt)
          : is_alter_table_stmt_(is_alter_table_stmt) {}

      absl::Status VisitResolvedTableScan(
          const ResolvedTableScan* node) override {
        if (!node->name_string().empty()) {
          // A STRING literal table reference (FROM 'path'), which
          // ExtractTableNames returns separately.
          actual_string_literal_tables_scanned_.insert(node->name_string());
          return DefaultVisit(node);
        }
        // We don't extract the target table for ALTER TABLE statement, but it
        // may contain a table scan on the target table when there are ADD
        // COLUMN actions for generated columns.
        if (is_alter_table_stmt_) {
          ++table_scan_cnt_for_alter_table_stmt_;
        } else {
          AddTable(node->table());
        }
        // Traverse children (e.g., for_system_time_expr may contain subqueries
        // scanning additional tables).
        return DefaultVisit(node);
      }

      absl::Status VisitResolvedForeignKey(
          const ResolvedForeignKey* node) override {
        AddTable(node->referenced_table());
        return DefaultVisit(node);
      }

      const std::set<std::vector<std::string>>& actual_tables_scanned() const {
        return actual_tables_scanned_;
      }

      int table_scan_cnt_for_alter_table_stmt() const {
        return table_scan_cnt_for_alter_table_stmt_;
      }

      const StringLiteralTableNamesSet& actual_string_literal_tables_scanned()
          const {
        return actual_string_literal_tables_scanned_;
      }

     private:
      void AddTable(const Table* table) {
        // This splitting is not generally correct because table names could
        // have dots, but it's good enough for the test schema we have.
        const std::vector<std::string> table_path =
            ToLower(absl::StrSplit(table->FullName(), '.'));
        actual_tables_scanned_.insert(table_path);
      }

      bool is_alter_table_stmt_;
      std::set<std::vector<std::string>> actual_tables_scanned_;
      // The literals of the STRING literal table references (FROM 'path') that
      // were scanned.
      StringLiteralTableNamesSet actual_string_literal_tables_scanned_;
      int table_scan_cnt_for_alter_table_stmt_ = 0;
    };

    ScannedTablesCollector collector(
        analyzer_output->resolved_statement()->Is<ResolvedAlterTableStmt>());
    GOOGLESQL_EXPECT_OK(analyzer_output->resolved_statement()->Accept(&collector));
    const std::set<std::vector<std::string>>& actual_tables_scanned =
        collector.actual_tables_scanned();
    const int table_scan_cnt_for_alter_table_stmt =
        collector.table_scan_cnt_for_alter_table_stmt();
    const StringLiteralTableNamesSet& actual_string_literal_tables_scanned =
        collector.actual_string_literal_tables_scanned();

    // Templated SQL TVFs and UDFs can have tables referenced in their
    // SQL expressions, but only the SQL expression text appears in the
    // ResolvedAST, not the resolved SQL expression (we have no way to
    // resolve the expression if we do not know what the argument types
    // are).  So extracted table names may be found, while there is no
    // resolved expression and therefore we will not find any actual tables
    // scanned.  So we expect that we did not find any actual table scans,
    // and do not try to match them against the exracted table names.
    if (analyzer_output->resolved_statement()->node_kind() ==
            RESOLVED_CREATE_TABLE_FUNCTION_STMT &&
        analyzer_output->resolved_statement()
            ->GetAs<ResolvedCreateTableFunctionStmt>()
            ->signature()
            .IsTemplated()) {
      EXPECT_TRUE(actual_tables_scanned.empty());
      EXPECT_TRUE(actual_string_literal_tables_scanned.empty());
      return;
    } else if (analyzer_output->resolved_statement()->node_kind() ==
                   RESOLVED_CREATE_FUNCTION_STMT &&
               analyzer_output->resolved_statement()
                   ->GetAs<ResolvedCreateFunctionStmt>()
                   ->signature()
                   .IsTemplated()) {
      EXPECT_TRUE(actual_tables_scanned.empty());
      EXPECT_TRUE(actual_string_literal_tables_scanned.empty());
      return;
    }

    // At most one target table scan on the target table when there's ADD
    // COLUMN actions for generated columns.
    EXPECT_LE(table_scan_cnt_for_alter_table_stmt, 1);

    // Every STRING literal table reference that was scanned is extracted, and
    // vice versa.
    EXPECT_EQ(extracted_string_literal_table_names,
              actual_string_literal_tables_scanned);

    std::set<std::vector<std::string>> extracted_table_names_lower;
    for (const std::vector<std::string>& path : extracted_table_names) {
      extracted_table_names_lower.insert(ToLower(path));
    }

    // For create table statement with like, the like table is extracted but
    // not scanned.
    if (test_case_options_.GetBool(kCreateTableLikeNotScanned) ||
        test_case_options_.GetBool(kPrivilegeRestrictionTableNotScanned)) {
      EXPECT_EQ(extracted_table_names_lower.size() - 1,
                actual_tables_scanned.size());
      return;
    }

    // We expect that the number of extracted names and the number of actual
    // table scan names are the same.
    EXPECT_EQ(extracted_table_names_lower.size(), actual_tables_scanned.size())
        << "Extracted table names: "
        << absl::StrJoin(extracted_table_names_lower, ", ",
                         [](std::string* out, const auto& a) {
                           absl::StrAppend(out, "[", absl::StrJoin(a, ", "),
                                           "]");
                         })
        << ", actual tables scanned: "
        << absl::StrJoin(actual_tables_scanned, ", ",
                         [](std::string* out, const auto& a) {
                           absl::StrAppend(out, "[", absl::StrJoin(a, ", "),
                                           "]");
                         });

    // All of the single-part table names that we've extracted should match
    // actual tables scanned.
    for (const std::vector<std::string>& extracted_name :
         extracted_table_names_lower) {
      if (extracted_name.size() == 1) {
        // If the statement has tables in a nested namespace (subcatalog),
        // then the equivalence check between an actual table scanned and
        // its corresponding extracted table name will fail.  This is because
        // extracted table names include the full name path in the query,
        // while the actual tables scanned names only includes the scan
        // Table's name() - which does not include the namespace in the
        // GoogleSQL test data (and in some cases is completely different
        // from the name registered in the Catalog).  So we ignore this
        // equivalence check if the extracted name has multiple parts.
        EXPECT_TRUE(googlesql_base::ContainsKey(actual_tables_scanned, extracted_name));
      }
    }
  }

  void CheckStrictMode(
      absl::string_view test_case, const AnalyzerOptions& orig_options,
      const absl::Status& orig_status, const AnalyzerOutput* orig_output,
      Catalog* catalog, TypeFactory* type_factory,
      file_based_test_driver::RunTestCaseResult* test_result,
      const std::optional<std::string>& cached_orig_debug_string,
      const ASTStatement* parsed_statement = nullptr) {
    AnalyzerOptions strict_options = orig_options;
    strict_options.mutable_language()->set_name_resolution_mode(
        NAME_RESOLUTION_STRICT);
    // Don't mess up any shared sequence generator for the original query.
    strict_options.set_column_id_sequence_number(nullptr);

    std::unique_ptr<const AnalyzerOutput> strict_output;
    const absl::Status strict_status = AnalyzeStatementWithOptionalAst(
        test_case, parsed_statement, strict_options, catalog, type_factory,
        &strict_output);
    if (orig_status.ok() && strict_status.ok()) {
      // If column_id_sequence_number was set, we'll get different column_ids
      // in the new resolved tree, so skip the diff.
      if (orig_options.column_id_sequence_number() == nullptr) {
        const std::string strict_debug_string =
            strict_output->resolved_statement()->DebugString();
        const bool differs =
            cached_orig_debug_string.has_value()
                ? (*cached_orig_debug_string != strict_debug_string)
                : (orig_output->resolved_statement()->DebugString() !=
                   strict_debug_string);
        if (differs) {
          test_result->AddTestOutput(AddFailure(
              absl::StrCat("FAILURE: Strict mode resolved AST differs:\n",
                           strict_debug_string)));
        }
      }
    } else if (orig_status != strict_status) {
      if (test_case_options_.GetBool(kShowStrictMode)) {
        // We don't show these errors all the time because the majority
        // of our test queries fail in strict mode.
        test_result->AddTestOutput(
            absl::StrCat("STRICT MODE ERROR: ", FormatError(strict_status)));
      }
      if (strict_status.ok()) {
        AddFailure("Query passed in strict mode but failed in default mode");
      }
    }
  }

  void CheckDeepCopyAST(const AnalyzerOutput* orig_output,
                        absl::string_view original_debug_string,
                        std::unique_ptr<ResolvedNode>* out_deep_copy) {
    // Create deep copy visitor.
    ResolvedASTDeepCopyVisitor visitor;
    // Accept the visitor on the resolved query.
    GOOGLESQL_EXPECT_OK(orig_output->resolved_statement()->Accept(&visitor));

    // Consume the root to initiate deep copy.
    auto deep_copy = visitor.ConsumeRootNode<ResolvedNode>();

    // ConsumeRootNode returns StatusOr -- verify that the status was OK.
    GOOGLESQL_ASSERT_OK(deep_copy);

    // Get the value from the StatusOr.
    auto deep_copy_ast = std::move(deep_copy).value();

    // Verify that the debug string matches.
    EXPECT_EQ(original_debug_string, deep_copy_ast->DebugString());
    ASSERT_NE(out_deep_copy, nullptr);
    *out_deep_copy = std::move(deep_copy_ast);
  }

  void CheckSerializeDeserializeAST(
      const AnalyzerOptions& options_in, Catalog* catalog,
      TypeFactory* type_factory, const absl::Status& orig_status,
      const AnalyzerOutput& orig_output,
      std::unique_ptr<ResolvedNode> deep_copy_ast,
      absl::string_view original_unstripped_debug_string) {
    if (!orig_status.ok() || !test_case_options_.GetBool(kRunDeserializer)) {
      return;
    }
    std::unique_ptr<IdStringPool> local_id_string_pool;
    IdStringPool* id_string_pool = options_in.id_string_pool().get();
    // Can be null when kPrepareDatabase skips pre-initializing shared arenas.
    if (id_string_pool == nullptr) {
      local_id_string_pool = std::make_unique<IdStringPool>();
      id_string_pool = local_id_string_pool.get();
    }

    // Parse locations are not preserved across serialization, so strip them
    // when generating expected output. Reuse the already-created deep copy
    // from CheckDeepCopyAST.
    ASSERT_NE(deep_copy_ast, nullptr);
    std::string stripped_debug_string;
    absl::string_view original_debug_string;
    if (StripParseLocationsInPlace(deep_copy_ast.get())) {
      stripped_debug_string = deep_copy_ast->DebugString();
      original_debug_string = stripped_debug_string;
    } else {
      original_debug_string = original_unstripped_debug_string;
    }

    // Reuse the immutable DescriptorPool::generated_pool() entry at index 0
    // across test cases to avoid deep-copying large compiled-in FileDescriptors
    // (e.g. kitchen_sink.proto) on every query, while discarding any custom
    // pool entries at the end of each case. PopulateDistinctFileDescriptorSets
    // assigns indices sequentially as `map.size() - 1`, so keeping
    // generated_pool at index 0 ensures custom pools receive indices 1, 2, ...
    const google::protobuf::DescriptorPool* const generated_pool =
        google::protobuf::DescriptorPool::generated_pool();
    if (serialize_fds_map_.empty()) {
      auto entry = std::make_unique<Type::FileDescriptorEntry>();
      entry->descriptor_set_index = 0;
      serialize_fds_map_.emplace(generated_pool, std::move(entry));
    }
    struct CustomPoolCleanup {
      FileDescriptorSetMap& map;
      const google::protobuf::DescriptorPool* gen_pool;
      ~CustomPoolCleanup() {
        for (auto it = map.begin(); it != map.end();) {
          if (it->first != gen_pool) {
            it = map.erase(it);
          } else {
            ++it;
          }
        }
      }
    } fds_cleanup{serialize_fds_map_, generated_pool};

    google::protobuf::Arena proto_arena;
    AnyResolvedStatementProto* proto =
        google::protobuf::Arena::Create<AnyResolvedStatementProto>(&proto_arena);
    GOOGLESQL_ASSERT_OK(
        orig_output.resolved_statement()->SaveTo(&serialize_fds_map_, proto));

    std::vector<const google::protobuf::DescriptorPool*> pools(serialize_fds_map_.size(),
                                                     nullptr);
    for (const auto& elem : serialize_fds_map_) {
      ASSERT_GE(elem.second->descriptor_set_index, 0);
      ASSERT_LT(elem.second->descriptor_set_index, pools.size());
      pools[elem.second->descriptor_set_index] = elem.first;
    }

    // If there are owned functions (e.g., proxies for function-typed UDF
    // parameters), we need to make them available to the deserializer so that
    // pointers in the AST can be re-linked. We create a temporary catalog
    // containing these functions and wrap it with the original catalog using
    // a MultiCatalog. This MultiCatalog is only used for the duration of
    // this RestoreFrom call.
    std::unique_ptr<MultiCatalog> multi_catalog;
    Catalog* restoration_catalog = catalog;
    std::unique_ptr<SimpleCatalog> owned_functions_catalog;
    if (!orig_output.owned_functions().empty()) {
      owned_functions_catalog =
          std::make_unique<SimpleCatalog>("owned_functions", type_factory);
      for (const auto& func : orig_output.owned_functions()) {
        const Function* existing = nullptr;
        GOOGLESQL_ASSERT_OK(
            owned_functions_catalog->GetFunction(func->Name(), &existing));
        if (existing == nullptr) {
          owned_functions_catalog->AddFunction(func.get());
        }
      }
      GOOGLESQL_ASSERT_OK(MultiCatalog::Create("restoration_catalog",
                                     {owned_functions_catalog.get(), catalog},
                                     &multi_catalog));
      restoration_catalog = multi_catalog.get();
    }

    ResolvedNode::RestoreParams restore_params(pools, restoration_catalog,
                                               type_factory, id_string_pool);

    auto restored = ResolvedStatement::RestoreFrom(*proto, restore_params);
    GOOGLESQL_ASSERT_OK(restored.status()) << "error restoring: " << proto->DebugString();
    EXPECT_EQ(original_debug_string, restored.value()->DebugString());
  }

  void CheckValidatorCoverage(const AnalyzerOptions& options,
                              const AnalyzerOutput& output) {
    const ResolvedStatement* stmt = output.resolved_statement();

    // For queries, we track accessed fields carefully, and check here
    // that the validator accessed all fields.
    // For other statement kinds, we don't bother because there are too
    // many scalar modifier fields to tag them all.
    if (stmt->node_kind() == RESOLVED_QUERY_STMT) {
      stmt->ClearFieldsAccessed();

      ValidatorOptions validator_options{
          .allowed_hints_and_options = options.allowed_hints_and_options(),
          // The column visibility checker reads every field, which would hide
          // fields that the hand-written validator doesn't traverse.
          .validate_column_visibility = false};
      Validator validator(options.language(), std::move(validator_options));
      GOOGLESQL_ASSERT_OK(validator.ValidateResolvedStatement(stmt));

      GOOGLESQL_EXPECT_OK(stmt->CheckFieldsAccessed())
          << "ERROR: Validator did not traverse all fields in the resolved AST "
             "for this statement. Updates to validator.cc are probably "
             "required so it will traverse or ignore new nodes/fields.\n"
          << stmt->DebugString();
    }
  }

  // We do custom comparison on Statements because we want to do custom
  // comparison on the OutputColumnLists.
  //
  // NOTE: The result from this is currently ignored by default because we can't
  // guarantee that the exact same resolved AST comes back after re-analyzing
  // the SQLBuilder output. This is controlled by the
  // show_sqlbuilder_resolved_ast_diff option.
  //
  // CompareStatementShape is a weaker form of this that just checks that the
  // result shape (column names, types, etc) matches, and that is tested by
  // default.
  bool CompareStatement(const ResolvedStatement* output_stmt,
                        const ResolvedStatement* sqlbuilder_stmt) {
    if (output_stmt->node_kind() != sqlbuilder_stmt->node_kind()) {
      return false;
    }

    switch (sqlbuilder_stmt->node_kind()) {
      case RESOLVED_EXPLAIN_STMT:
        return CompareStatement(
            output_stmt->GetAs<ResolvedExplainStmt>()->statement(),
            sqlbuilder_stmt->GetAs<ResolvedExplainStmt>()->statement());
      case RESOLVED_DEFINE_TABLE_STMT:
        return CompareOptionList(
            output_stmt->GetAs<ResolvedDefineTableStmt>()->option_list(),
            sqlbuilder_stmt->GetAs<ResolvedDefineTableStmt>()->option_list());
      case RESOLVED_QUERY_STMT: {
        const ResolvedQueryStmt* output_query_stmt =
            output_stmt->GetAs<ResolvedQueryStmt>();
        const ResolvedQueryStmt* sqlbuilder_query_stmt =
            sqlbuilder_stmt->GetAs<ResolvedQueryStmt>();
        return CompareNode(output_query_stmt->query(),
                           sqlbuilder_query_stmt->query()) &&
               CompareOutputColumnList(
                   output_query_stmt->output_column_list(),
                   sqlbuilder_query_stmt->output_column_list());
      }
      case RESOLVED_GENERALIZED_QUERY_STMT: {
        const auto* output_query_stmt =
            output_stmt->GetAs<ResolvedGeneralizedQueryStmt>();
        const auto* sqlbuilder_query_stmt =
            sqlbuilder_stmt->GetAs<ResolvedGeneralizedQueryStmt>();
        return CompareNode(output_query_stmt->query(),
                           sqlbuilder_query_stmt->query()) &&
               CompareNode(output_query_stmt->output_schema(),
                           sqlbuilder_query_stmt->output_schema());
      }
      case RESOLVED_TERMINAL_QUERY_STMT: {
        const ResolvedTerminalQueryStmt* output_query_stmt =
            output_stmt->GetAs<ResolvedTerminalQueryStmt>();
        const ResolvedTerminalQueryStmt* sqlbuilder_query_stmt =
            sqlbuilder_stmt->GetAs<ResolvedTerminalQueryStmt>();
        return CompareNode(output_query_stmt->query(),
                           sqlbuilder_query_stmt->query());
      }
      case RESOLVED_DELETE_STMT: {
        const ResolvedDeleteStmt* output_delete_stmt =
            output_stmt->GetAs<ResolvedDeleteStmt>();
        const ResolvedDeleteStmt* sqlbuilder_delete_stmt =
            sqlbuilder_stmt->GetAs<ResolvedDeleteStmt>();
        return CompareNode(output_delete_stmt->returning(),
                           sqlbuilder_delete_stmt->returning());
      }
      case RESOLVED_UPDATE_STMT: {
        const ResolvedUpdateStmt* output_update_stmt =
            output_stmt->GetAs<ResolvedUpdateStmt>();
        const ResolvedUpdateStmt* sqlbuilder_update_stmt =
            sqlbuilder_stmt->GetAs<ResolvedUpdateStmt>();
        return CompareNode(output_update_stmt->returning(),
                           sqlbuilder_update_stmt->returning());
      }
      case RESOLVED_INSERT_STMT: {
        const ResolvedInsertStmt* output_insert_stmt =
            output_stmt->GetAs<ResolvedInsertStmt>();
        const ResolvedInsertStmt* sqlbuilder_insert_stmt =
            sqlbuilder_stmt->GetAs<ResolvedInsertStmt>();
        return CompareNode(output_insert_stmt->returning(),
                           sqlbuilder_insert_stmt->returning());
      }
      case RESOLVED_EXECUTE_IMMEDIATE_STMT: {
        const ResolvedExecuteImmediateStmt* output_exec =
            output_stmt->GetAs<ResolvedExecuteImmediateStmt>();
        const ResolvedExecuteImmediateStmt* sqlbuilder_exec =
            sqlbuilder_stmt->GetAs<ResolvedExecuteImmediateStmt>();
        return CompareNode(output_exec, sqlbuilder_exec);
      }
      case RESOLVED_CREATE_INDEX_STMT: {
        const ResolvedCreateIndexStmt* output_create_stmt =
            output_stmt->GetAs<ResolvedCreateIndexStmt>();
        const ResolvedCreateIndexStmt* sqlbuilder_create_stmt =
            sqlbuilder_stmt->GetAs<ResolvedCreateIndexStmt>();
        return CompareIndexItemList(
                   output_create_stmt->index_item_list(),
                   sqlbuilder_create_stmt->index_item_list()) &&
               CompareOptionList(output_create_stmt->option_list(),
                                 sqlbuilder_create_stmt->option_list());
      }
      case RESOLVED_CREATE_DATABASE_STMT: {
        const ResolvedCreateDatabaseStmt* output_create_stmt =
            output_stmt->GetAs<ResolvedCreateDatabaseStmt>();
        const ResolvedCreateDatabaseStmt* sqlbuilder_create_stmt =
            sqlbuilder_stmt->GetAs<ResolvedCreateDatabaseStmt>();
        return CompareOptionList(output_create_stmt->option_list(),
                                 sqlbuilder_create_stmt->option_list());
      }
      case RESOLVED_CREATE_SCHEMA_STMT: {
        const ResolvedCreateSchemaStmt* output_create_stmt =
            output_stmt->GetAs<ResolvedCreateSchemaStmt>();
        const ResolvedCreateSchemaStmt* sqlbuilder_create_stmt =
            sqlbuilder_stmt->GetAs<ResolvedCreateSchemaStmt>();
        return ComparePath(output_create_stmt->name_path(),
                           sqlbuilder_create_stmt->name_path()) &&
               CompareOptionList(output_create_stmt->option_list(),
                                 sqlbuilder_create_stmt->option_list());
      }
      case RESOLVED_CREATE_TABLE_STMT: {
        const ResolvedCreateTableStmt* output_create_stmt =
            output_stmt->GetAs<ResolvedCreateTableStmt>();
        const ResolvedCreateTableStmt* sqlbuilder_create_stmt =
            sqlbuilder_stmt->GetAs<ResolvedCreateTableStmt>();
        return CompareColumnDefinitionList(
                   output_create_stmt->column_definition_list(),
                   sqlbuilder_create_stmt->column_definition_list()) &&
               CompareOptionList(output_create_stmt->option_list(),
                                 sqlbuilder_create_stmt->option_list());
      }
      case RESOLVED_CREATE_SNAPSHOT_TABLE_STMT: {
        const ResolvedCreateSnapshotTableStmt* output_create_stmt =
            output_stmt->GetAs<ResolvedCreateSnapshotTableStmt>();
        const ResolvedCreateSnapshotTableStmt* sqlbuilder_create_stmt =
            sqlbuilder_stmt->GetAs<ResolvedCreateSnapshotTableStmt>();
        return CompareNode(output_create_stmt->clone_from(),
                           sqlbuilder_create_stmt->clone_from()) &&
               CompareOptionList(output_create_stmt->option_list(),
                                 sqlbuilder_create_stmt->option_list());
      }
      case RESOLVED_CREATE_TABLE_AS_SELECT_STMT: {
        const ResolvedCreateTableAsSelectStmt* output_create_stmt =
            output_stmt->GetAs<ResolvedCreateTableAsSelectStmt>();
        const ResolvedCreateTableAsSelectStmt* sqlbuilder_create_stmt =
            sqlbuilder_stmt->GetAs<ResolvedCreateTableAsSelectStmt>();
        return CompareNode(output_create_stmt->query(),
                           sqlbuilder_create_stmt->query()) &&
               CompareOutputColumnList(
                   output_create_stmt->output_column_list(),
                   sqlbuilder_create_stmt->output_column_list()) &&
               CompareOptionList(output_create_stmt->option_list(),
                                 sqlbuilder_create_stmt->option_list());
      }
      case RESOLVED_CREATE_LIVE_TABLE_STMT: {
        const ResolvedCreateLiveTableStmt* output_create_stmt =
            output_stmt->GetAs<ResolvedCreateLiveTableStmt>();
        const ResolvedCreateLiveTableStmt* sqlbuilder_create_stmt =
            sqlbuilder_stmt->GetAs<ResolvedCreateLiveTableStmt>();
        return CompareColumnDefinitionList(
                   output_create_stmt->column_definition_list(),
                   sqlbuilder_create_stmt->column_definition_list()) &&
               CompareOptionList(output_create_stmt->option_list(),
                                 sqlbuilder_create_stmt->option_list());
      }
      case RESOLVED_CREATE_LIVE_TABLE_AS_SELECT_STMT: {
        const ResolvedCreateLiveTableAsSelectStmt* output_create_stmt =
            output_stmt->GetAs<ResolvedCreateLiveTableAsSelectStmt>();
        const ResolvedCreateLiveTableAsSelectStmt* sqlbuilder_create_stmt =
            sqlbuilder_stmt->GetAs<ResolvedCreateLiveTableAsSelectStmt>();
        return CompareNode(output_create_stmt->query(),
                           sqlbuilder_create_stmt->query()) &&
               CompareOutputColumnList(
                   output_create_stmt->output_column_list(),
                   sqlbuilder_create_stmt->output_column_list()) &&
               CompareColumnDefinitionList(
                   output_create_stmt->column_definition_list(),
                   sqlbuilder_create_stmt->column_definition_list()) &&
               CompareOptionList(output_create_stmt->option_list(),
                                 sqlbuilder_create_stmt->option_list());
      }

      case RESOLVED_CLONE_DATA_STMT: {
        const ResolvedCloneDataStmt* resolved =
            output_stmt->GetAs<ResolvedCloneDataStmt>();
        const ResolvedCloneDataStmt* sqlbuilder =
            sqlbuilder_stmt->GetAs<ResolvedCloneDataStmt>();
        return CompareNode(resolved->target_table(),
                           sqlbuilder->target_table()) &&
               CompareNode(resolved->clone_from(), sqlbuilder->clone_from());
      }
      case RESOLVED_EXPORT_DATA_STMT: {
        const ResolvedExportDataStmt* output_export_stmt =
            output_stmt->GetAs<ResolvedExportDataStmt>();
        const ResolvedExportDataStmt* sqlbuilder_export_stmt =
            sqlbuilder_stmt->GetAs<ResolvedExportDataStmt>();
        return CompareNode(output_export_stmt->query(),
                           sqlbuilder_export_stmt->query()) &&
               CompareOutputColumnList(
                   output_export_stmt->output_column_list(),
                   sqlbuilder_export_stmt->output_column_list()) &&
               CompareOptionList(output_export_stmt->option_list(),
                                 sqlbuilder_export_stmt->option_list());
      }
      case RESOLVED_EXPORT_MODEL_STMT: {
        const ResolvedExportModelStmt* output_export_stmt =
            output_stmt->GetAs<ResolvedExportModelStmt>();
        const ResolvedExportModelStmt* sqlbuilder_export_stmt =
            sqlbuilder_stmt->GetAs<ResolvedExportModelStmt>();
        return ComparePath(output_export_stmt->model_name_path(),
                           sqlbuilder_export_stmt->model_name_path()) &&
               CompareOptionList(output_export_stmt->option_list(),
                                 sqlbuilder_export_stmt->option_list());
      }
      case RESOLVED_CREATE_CONSTANT_STMT: {
        const ResolvedCreateConstantStmt* output_create_stmt =
            output_stmt->GetAs<ResolvedCreateConstantStmt>();
        const ResolvedCreateConstantStmt* sqlbuilder_create_stmt =
            sqlbuilder_stmt->GetAs<ResolvedCreateConstantStmt>();
        return ComparePath(output_create_stmt->name_path(),
                           sqlbuilder_create_stmt->name_path()) &&
               CompareNode(output_create_stmt->expr(),
                           sqlbuilder_create_stmt->expr());
      }
      case RESOLVED_CREATE_ENTITY_STMT: {
        const auto* output_create_stmt =
            output_stmt->GetAs<ResolvedCreateEntityStmt>();
        const auto* sqlbuilder_create_stmt =
            sqlbuilder_stmt->GetAs<ResolvedCreateEntityStmt>();
        return ComparePath(output_create_stmt->name_path(),
                           sqlbuilder_create_stmt->name_path()) &&
               output_create_stmt->entity_type() ==
                   sqlbuilder_create_stmt->entity_type() &&
               CompareOptionList(output_create_stmt->option_list(),
                                 sqlbuilder_create_stmt->option_list());
      }
      case RESOLVED_CREATE_DATA_POLICY_STMT: {
        const auto* output_create_stmt =
            output_stmt->GetAs<ResolvedCreateDataPolicyStmt>();
        const auto* sqlbuilder_create_stmt =
            sqlbuilder_stmt->GetAs<ResolvedCreateDataPolicyStmt>();
        return ComparePath(output_create_stmt->name_path(),
                           sqlbuilder_create_stmt->name_path()) &&
               CompareOptionList(output_create_stmt->option_list(),
                                 sqlbuilder_create_stmt->option_list()) &&
               CompareNode(output_create_stmt->condition(),
                           sqlbuilder_create_stmt->condition());
      }
      case RESOLVED_ALTER_DATA_POLICY_STMT: {
        const auto* output_alter_stmt =
            output_stmt->GetAs<ResolvedAlterDataPolicyStmt>();
        const auto* sqlbuilder_alter_stmt =
            sqlbuilder_stmt->GetAs<ResolvedAlterDataPolicyStmt>();
        if (!ComparePath(output_alter_stmt->name_path(),
                         sqlbuilder_alter_stmt->name_path())) {
          return false;
        }
        if (output_alter_stmt->alter_action_list_size() !=
            sqlbuilder_alter_stmt->alter_action_list_size()) {
          return false;
        }
        for (int i = 0; i < output_alter_stmt->alter_action_list_size(); ++i) {
          const ResolvedAlterAction* output_action =
              output_alter_stmt->alter_action_list(i);
          const ResolvedAlterAction* sqlbuilder_action =
              sqlbuilder_alter_stmt->alter_action_list(i);
          if (output_action->node_kind() != sqlbuilder_action->node_kind()) {
            return false;
          }
          switch (output_action->node_kind()) {
            case RESOLVED_SET_CONDITION_ACTION: {
              const ResolvedSetConditionAction* output_set_cond =
                  output_action->GetAs<ResolvedSetConditionAction>();
              const ResolvedSetConditionAction* sqlbuilder_set_cond =
                  sqlbuilder_action->GetAs<ResolvedSetConditionAction>();
              if (!CompareNode(output_set_cond->expression(),
                               sqlbuilder_set_cond->expression())) {
                return false;
              }
              break;
            }
            case RESOLVED_SET_OPTIONS_ACTION: {
              const ResolvedSetOptionsAction* output_set_opt =
                  output_action->GetAs<ResolvedSetOptionsAction>();
              const ResolvedSetOptionsAction* sqlbuilder_set_opt =
                  sqlbuilder_action->GetAs<ResolvedSetOptionsAction>();
              if (!CompareOptionList(output_set_opt->option_list(),
                                     sqlbuilder_set_opt->option_list())) {
                return false;
              }
              break;
            }
            default:
              return false;
          }
        }
        return true;
      }
      case RESOLVED_AUX_LOAD_DATA_STMT: {
        const ResolvedAuxLoadDataStmt* output_create_stmt =
            output_stmt->GetAs<ResolvedAuxLoadDataStmt>();
        const ResolvedAuxLoadDataStmt* sqlbuilder_create_stmt =
            sqlbuilder_stmt->GetAs<ResolvedAuxLoadDataStmt>();
        return CompareColumnDefinitionList(
                   output_create_stmt->column_definition_list(),
                   sqlbuilder_create_stmt->column_definition_list()) &&
               CompareOptionList(output_create_stmt->option_list(),
                                 sqlbuilder_create_stmt->option_list()) &&
               CompareOptionList(
                   output_create_stmt->from_files_option_list(),
                   sqlbuilder_create_stmt->from_files_option_list());
      }
      case RESOLVED_CREATE_FUNCTION_STMT: {
        return CompareNode(output_stmt, sqlbuilder_stmt);
      }
      default:
        ABSL_LOG(ERROR) << "Statement type " << sqlbuilder_stmt->node_kind_string()
                   << " not supported";
        return false;
    }
  }

  bool CompareNode(const ResolvedNode* output_query,
                   const ResolvedNode* sqlbuilder_query) {
    absl::StatusOr<bool> compare_result =
        ResolvedASTComparator::CompareResolvedAST(output_query,
                                                  sqlbuilder_query);
    if (!compare_result.status().ok()) {
      return false;
    }
    return compare_result.value();
  }

  // This compares the final output shape (column names, types,
  // value-table-ness, orderedness, etc), but not the actual nodes in the tree.
  bool CompareStatementShape(const ResolvedStatement* output_stmt,
                             const ResolvedStatement* sqlbuilder_stmt) {
    if (output_stmt->node_kind() != sqlbuilder_stmt->node_kind()) {
      return false;
    }

    switch (sqlbuilder_stmt->node_kind()) {
      case RESOLVED_EXPLAIN_STMT:
        return CompareStatementShape(
            output_stmt->GetAs<ResolvedExplainStmt>()->statement(),
            sqlbuilder_stmt->GetAs<ResolvedExplainStmt>()->statement());
      case RESOLVED_STATEMENT_WITH_PIPE_OPERATORS_STMT:
        return CompareStatementShape(
            output_stmt->GetAs<ResolvedStatementWithPipeOperatorsStmt>()
                ->statement(),
            sqlbuilder_stmt->GetAs<ResolvedStatementWithPipeOperatorsStmt>()
                ->statement());
      case RESOLVED_DEFINE_TABLE_STMT:
        return CompareOptionList(
            output_stmt->GetAs<ResolvedDefineTableStmt>()->option_list(),
            sqlbuilder_stmt->GetAs<ResolvedDefineTableStmt>()->option_list());
      case RESOLVED_QUERY_STMT: {
        const ResolvedQueryStmt* output_query_stmt =
            output_stmt->GetAs<ResolvedQueryStmt>();
        const ResolvedQueryStmt* sqlbuilder_query_stmt =
            sqlbuilder_stmt->GetAs<ResolvedQueryStmt>();
        return CompareOutputColumnList(
            output_query_stmt->output_column_list(),
            sqlbuilder_query_stmt->output_column_list());
        // TODO This should also be checking is_ordered, but that
        // is always broken right now because of http://b/36682469.
        //   output_query_stmt->query()->is_ordered() ==
        //   sqlbuilder_query_stmt->query()->is_ordered();
      }
      case RESOLVED_TERMINAL_QUERY_STMT:
      case RESOLVED_GENERALIZED_QUERY_STMT: {
        // There's no output table, so these outputs are all equivalent.
        return true;
      }
      case RESOLVED_CREATE_INDEX_STMT: {
        const ResolvedCreateIndexStmt* output_create_stmt =
            output_stmt->GetAs<ResolvedCreateIndexStmt>();
        const ResolvedCreateIndexStmt* sqlbuilder_create_stmt =
            sqlbuilder_stmt->GetAs<ResolvedCreateIndexStmt>();
        return CompareIndexItemList(
                   output_create_stmt->index_item_list(),
                   sqlbuilder_create_stmt->index_item_list()) &&
               CompareOptionList(output_create_stmt->option_list(),
                                 sqlbuilder_create_stmt->option_list());
      }
      case RESOLVED_CREATE_DATABASE_STMT: {
        const ResolvedCreateDatabaseStmt* output_create_stmt =
            output_stmt->GetAs<ResolvedCreateDatabaseStmt>();
        const ResolvedCreateDatabaseStmt* sqlbuilder_create_stmt =
            sqlbuilder_stmt->GetAs<ResolvedCreateDatabaseStmt>();
        return CompareOptionList(output_create_stmt->option_list(),
                                 sqlbuilder_create_stmt->option_list());
      }
      case RESOLVED_CREATE_TABLE_STMT: {
        const ResolvedCreateTableStmt* output_create_stmt =
            output_stmt->GetAs<ResolvedCreateTableStmt>();
        const ResolvedCreateTableStmt* sqlbuilder_create_stmt =
            sqlbuilder_stmt->GetAs<ResolvedCreateTableStmt>();
        return CompareColumnDefinitionList(
                   output_create_stmt->column_definition_list(),
                   sqlbuilder_create_stmt->column_definition_list()) &&
               CompareOptionList(output_create_stmt->option_list(),
                                 sqlbuilder_create_stmt->option_list());
        // TODO Also verify primary key, etc.
      }
      case RESOLVED_CREATE_TABLE_AS_SELECT_STMT: {
        const ResolvedCreateTableAsSelectStmt* output_create_stmt =
            output_stmt->GetAs<ResolvedCreateTableAsSelectStmt>();
        const ResolvedCreateTableAsSelectStmt* sqlbuilder_create_stmt =
            sqlbuilder_stmt->GetAs<ResolvedCreateTableAsSelectStmt>();
        return CompareOutputColumnList(
                   output_create_stmt->output_column_list(),
                   sqlbuilder_create_stmt->output_column_list()) &&
               CompareOptionList(output_create_stmt->option_list(),
                                 sqlbuilder_create_stmt->option_list()) &&
               output_create_stmt->is_value_table() ==
                   sqlbuilder_create_stmt->is_value_table();
      }
      case RESOLVED_CREATE_LIVE_TABLE_AS_SELECT_STMT: {
        const ResolvedCreateLiveTableAsSelectStmt* output_create_stmt =
            output_stmt->GetAs<ResolvedCreateLiveTableAsSelectStmt>();
        const ResolvedCreateLiveTableAsSelectStmt* sqlbuilder_create_stmt =
            sqlbuilder_stmt->GetAs<ResolvedCreateLiveTableAsSelectStmt>();
        return CompareOutputColumnList(
                   output_create_stmt->output_column_list(),
                   sqlbuilder_create_stmt->output_column_list()) &&
               CompareOptionList(output_create_stmt->option_list(),
                                 sqlbuilder_create_stmt->option_list()) &&
               output_create_stmt->is_value_table() ==
                   sqlbuilder_create_stmt->is_value_table();
      }
      case RESOLVED_EXPORT_DATA_STMT: {
        const ResolvedExportDataStmt* output_export_stmt =
            output_stmt->GetAs<ResolvedExportDataStmt>();
        const ResolvedExportDataStmt* sqlbuilder_export_stmt =
            sqlbuilder_stmt->GetAs<ResolvedExportDataStmt>();
        return CompareOutputColumnList(
                   output_export_stmt->output_column_list(),
                   sqlbuilder_export_stmt->output_column_list()) &&
               CompareOptionList(output_export_stmt->option_list(),
                                 sqlbuilder_export_stmt->option_list()) &&
               output_export_stmt->is_value_table() ==
                   sqlbuilder_export_stmt->is_value_table();
      }
      case RESOLVED_EXPORT_MODEL_STMT: {
        const ResolvedExportModelStmt* output_export_stmt =
            output_stmt->GetAs<ResolvedExportModelStmt>();
        const ResolvedExportModelStmt* sqlbuilder_export_stmt =
            sqlbuilder_stmt->GetAs<ResolvedExportModelStmt>();
        return ComparePath(output_export_stmt->model_name_path(),
                           sqlbuilder_export_stmt->model_name_path()) &&
               CompareOptionList(output_export_stmt->option_list(),
                                 sqlbuilder_export_stmt->option_list());
      }
      case RESOLVED_EXPORT_METADATA_STMT: {
        const ResolvedExportMetadataStmt* output_export_stmt =
            output_stmt->GetAs<ResolvedExportMetadataStmt>();
        const ResolvedExportMetadataStmt* sqlbuilder_export_stmt =
            sqlbuilder_stmt->GetAs<ResolvedExportMetadataStmt>();
        return ComparePath(output_export_stmt->name_path(),
                           sqlbuilder_export_stmt->name_path()) &&
               CompareOptionList(output_export_stmt->option_list(),
                                 sqlbuilder_export_stmt->option_list());
      }
      case RESOLVED_CREATE_CONSTANT_STMT: {
        return CompareNode(output_stmt, sqlbuilder_stmt);
      }
      case RESOLVED_START_BATCH_STMT: {
        const ResolvedStartBatchStmt* output_batch_stmt =
            output_stmt->GetAs<ResolvedStartBatchStmt>();
        const ResolvedStartBatchStmt* sqlbuilder_batch_stmt =
            sqlbuilder_stmt->GetAs<ResolvedStartBatchStmt>();
        return output_batch_stmt->batch_type() ==
               sqlbuilder_batch_stmt->batch_type();
      }
      case RESOLVED_ASSIGNMENT_STMT:
        return CompareExpressionShape(
                   output_stmt->GetAs<ResolvedAssignmentStmt>()->target(),
                   sqlbuilder_stmt->GetAs<ResolvedAssignmentStmt>()
                       ->target()) &&
               CompareExpressionShape(
                   output_stmt->GetAs<ResolvedAssignmentStmt>()->expr(),
                   sqlbuilder_stmt->GetAs<ResolvedAssignmentStmt>()->expr());
      case RESOLVED_CREATE_PROPERTY_GRAPH_STMT: {
        const ResolvedCreatePropertyGraphStmt* output_create_stmt =
            output_stmt->GetAs<ResolvedCreatePropertyGraphStmt>();
        const ResolvedCreatePropertyGraphStmt* sqlbuilder_create_stmt =
            sqlbuilder_stmt->GetAs<ResolvedCreatePropertyGraphStmt>();

        if (!ComparePath(output_create_stmt->name_path(),
                         sqlbuilder_create_stmt->name_path())) {
          return false;
        }
        if (output_create_stmt->create_mode() !=
            sqlbuilder_create_stmt->create_mode()) {
          return false;
        }
        if (output_create_stmt->create_scope() !=
            sqlbuilder_create_stmt->create_scope()) {
          return false;
        }
        if (!CompareOptionList(output_create_stmt->option_list(),
                               sqlbuilder_create_stmt->option_list())) {
          return false;
        }
        if (!absl::c_equal(
                output_create_stmt->label_list(),
                sqlbuilder_create_stmt->label_list(),
                absl::bind_front(&AnalyzerTestRunner::GraphElementLabelEqual,
                                 this))) {
          return false;
        }
        if (!absl::c_equal(
                output_create_stmt->property_declaration_list(),
                sqlbuilder_create_stmt->property_declaration_list(),
                absl::bind_front(
                    &AnalyzerTestRunner::GraphPropertyDeclarationEqual,
                    this))) {
          return false;
        }
        if (!absl::c_equal(
                output_create_stmt->node_table_list(),
                sqlbuilder_create_stmt->node_table_list(),
                absl::bind_front(&AnalyzerTestRunner::GraphElementTableEqual,
                                 this))) {
          return false;
        }
        if (!absl::c_equal(
                output_create_stmt->edge_table_list(),
                sqlbuilder_create_stmt->edge_table_list(),
                absl::bind_front(&AnalyzerTestRunner::GraphElementTableEqual,
                                 this))) {
          return false;
        }
        if (!CompareConnectionList(output_create_stmt->connection_list(),
                                   sqlbuilder_create_stmt->connection_list())) {
          return false;
        }
        GOOGLESQL_EXPECT_OK(output_create_stmt->CheckFieldsAccessed());
        GOOGLESQL_EXPECT_OK(sqlbuilder_create_stmt->CheckFieldsAccessed());
        return true;
      }
      case RESOLVED_CREATE_PROPERTY_GRAPH_TYPE_STMT: {
        const ResolvedCreatePropertyGraphTypeStmt* output_create_stmt =
            output_stmt->GetAs<ResolvedCreatePropertyGraphTypeStmt>();
        const ResolvedCreatePropertyGraphTypeStmt* sqlbuilder_create_stmt =
            sqlbuilder_stmt->GetAs<ResolvedCreatePropertyGraphTypeStmt>();

        if (!ComparePath(output_create_stmt->name_path(),
                         sqlbuilder_create_stmt->name_path())) {
          return false;
        }
        if (output_create_stmt->create_mode() !=
            sqlbuilder_create_stmt->create_mode()) {
          return false;
        }
        if (output_create_stmt->create_scope() !=
            sqlbuilder_create_stmt->create_scope()) {
          return false;
        }
        if (!CompareOptionList(output_create_stmt->option_list(),
                               sqlbuilder_create_stmt->option_list())) {
          return false;
        }
        if (!absl::c_equal(
                output_create_stmt->node_type_list(),
                sqlbuilder_create_stmt->node_type_list(),
                absl::bind_front(&AnalyzerTestRunner::GraphElementTypeEqual,
                                 this))) {
          return false;
        }
        if (!absl::c_equal(
                output_create_stmt->edge_type_list(),
                sqlbuilder_create_stmt->edge_type_list(),
                absl::bind_front(&AnalyzerTestRunner::GraphElementTypeEqual,
                                 this))) {
          return false;
        }
        if (!absl::c_equal(
                output_create_stmt->label_list(),
                sqlbuilder_create_stmt->label_list(),
                absl::bind_front(&AnalyzerTestRunner::GraphElementLabelEqual,
                                 this))) {
          return false;
        }
        if (!absl::c_equal(
                output_create_stmt->property_declaration_list(),
                sqlbuilder_create_stmt->property_declaration_list(),
                absl::bind_front(
                    &AnalyzerTestRunner::GraphPropertyDeclarationEqual,
                    this))) {
          return false;
        }
        GOOGLESQL_EXPECT_OK(output_create_stmt->CheckFieldsAccessed());
        GOOGLESQL_EXPECT_OK(sqlbuilder_create_stmt->CheckFieldsAccessed());
        return true;
      }

      // There is nothing to test for these statement kinds, or we just
      // haven't implemented any comparison yet.  Some of these could do
      // full CompareNode comparison.
      case RESOLVED_ABORT_BATCH_STMT:
      case RESOLVED_ALTER_CONNECTION_STMT:
      case RESOLVED_ALTER_ALL_ROW_ACCESS_POLICIES_STMT:
      case RESOLVED_ALTER_DATABASE_STMT:
      case RESOLVED_ALTER_MATERIALIZED_VIEW_STMT:
      case RESOLVED_ALTER_APPROX_VIEW_STMT:
      case RESOLVED_ALTER_PRIVILEGE_RESTRICTION_STMT:
      case RESOLVED_ALTER_MODEL_STMT:
      case RESOLVED_ALTER_ROW_ACCESS_POLICY_STMT:
      case RESOLVED_ALTER_DATA_POLICY_STMT:
      case RESOLVED_ALTER_SCHEMA_STMT:
      case RESOLVED_ALTER_EXTERNAL_SCHEMA_STMT:
      case RESOLVED_ALTER_SEQUENCE_STMT:
      case RESOLVED_ALTER_TABLE_SET_OPTIONS_STMT:
      case RESOLVED_ALTER_TABLE_STMT:
      case RESOLVED_ALTER_VIEW_STMT:
      case RESOLVED_ALTER_ENTITY_STMT:
      case RESOLVED_ALTER_INDEX_STMT:
      case RESOLVED_ANALYZE_STMT:
      case RESOLVED_ASSERT_STMT:
      case RESOLVED_BEGIN_STMT:
      case RESOLVED_CALL_STMT:
      case RESOLVED_CLONE_DATA_STMT:
      case RESOLVED_COMMIT_STMT:
      case RESOLVED_CREATE_CONNECTION_STMT:
      case RESOLVED_CREATE_EXTERNAL_TABLE_STMT:
      case RESOLVED_CREATE_FUNCTION_STMT:
      case RESOLVED_CREATE_MATERIALIZED_VIEW_STMT:
      case RESOLVED_CREATE_APPROX_VIEW_STMT:
      case RESOLVED_CREATE_MODEL_STMT:
      case RESOLVED_CREATE_PROCEDURE_STMT:
      case RESOLVED_CREATE_PRIVILEGE_RESTRICTION_STMT:
      case RESOLVED_CREATE_ROW_ACCESS_POLICY_STMT:
      case RESOLVED_CREATE_DATA_POLICY_STMT:
      case RESOLVED_CREATE_SCHEMA_STMT:
      case RESOLVED_CREATE_EXTERNAL_SCHEMA_STMT:
      case RESOLVED_CREATE_SNAPSHOT_TABLE_STMT:
      case RESOLVED_CREATE_TABLE_FUNCTION_STMT:
      case RESOLVED_CREATE_VIEW_STMT:
      case RESOLVED_CREATE_ENTITY_STMT:
      case RESOLVED_CREATE_SEQUENCE_STMT:
      case RESOLVED_CREATE_LIVE_TABLE_STMT:
      case RESOLVED_DELETE_STMT:
      case RESOLVED_DESCRIBE_STMT:
      case RESOLVED_DROP_FUNCTION_STMT:
      case RESOLVED_DROP_INDEX_STMT:
      case RESOLVED_DROP_TABLE_FUNCTION_STMT:
      case RESOLVED_DROP_PRIVILEGE_RESTRICTION_STMT:
      case RESOLVED_DROP_ROW_ACCESS_POLICY_STMT:
      case RESOLVED_DROP_STMT:
      case RESOLVED_DROP_MATERIALIZED_VIEW_STMT:
      case RESOLVED_DROP_SNAPSHOT_TABLE_STMT:
      case RESOLVED_EXECUTE_IMMEDIATE_STMT:
      case RESOLVED_GRANT_STMT:
      case RESOLVED_IMPORT_STMT:
      case RESOLVED_INSERT_STMT:
      case RESOLVED_MERGE_STMT:
      case RESOLVED_MODULE_STMT:
      case RESOLVED_RENAME_STMT:
      case RESOLVED_REVOKE_STMT:
      case RESOLVED_ROLLBACK_STMT:
      case RESOLVED_RUN_BATCH_STMT:
      case RESOLVED_SET_TRANSACTION_STMT:
      case RESOLVED_SHOW_STMT:
      case RESOLVED_TRUNCATE_STMT:
      case RESOLVED_UNDROP_STMT:
      case RESOLVED_UPDATE_STMT:
      case RESOLVED_AUX_LOAD_DATA_STMT:
        return true;

      default:
        ABSL_LOG(ERROR) << "Statement type " << sqlbuilder_stmt->node_kind_string()
                   << " not supported";
        return false;
    }
  }

  bool CompareExpressionShape(const ResolvedExpr* output_expr,
                              const ResolvedExpr* sqlbuilder_expr,
                              const bool mark_fields_accessed = false) {
    if (mark_fields_accessed) {
      output_expr->MarkFieldsAccessed();
      sqlbuilder_expr->MarkFieldsAccessed();
    }
    return output_expr->type()->DebugString() ==
           sqlbuilder_expr->type()->DebugString();
  }

  // returns true if `output_expr` produces the same type of output as
  // `sqlbuilder_expr`. Other fields in these expressions are ignored and marked
  // as accessed.
  bool ExpressionShapeEqual(const ResolvedExpr* output_expr,
                            const ResolvedExpr* sqlbuilder_expr) {
    return CompareExpressionShape(output_expr, sqlbuilder_expr,
                                  /*mark_fields_accessed=*/true);
  }

  bool ExpressionPtrShapeEqual(
      const std::unique_ptr<const ResolvedExpr>& output_expr,
      const std::unique_ptr<const ResolvedExpr>& sqlbuilder_expr) {
    return ExpressionShapeEqual(output_expr.get(), sqlbuilder_expr.get());
  }

  // We do custom comparison of output_column_list of the statement node where
  // we only compare the type and alias (excluding anonymous columns) for the
  // ResolvedOutputColumns.
  // NOTE: We currently allow giving aliases to columns that were anonymous in
  // the original ResolvedAST, but may want to change that at some point.
  bool CompareOutputColumnList(
      absl::Span<const std::unique_ptr<const ResolvedOutputColumn>>
          output_col_list,
      absl::Span<const std::unique_ptr<const ResolvedOutputColumn>>
          sqlbuilder_col_list) {
    if (output_col_list.size() != sqlbuilder_col_list.size()) {
      return false;
    }

    for (int i = 0; i < output_col_list.size(); ++i) {
      const ResolvedOutputColumn* output_col = output_col_list[i].get();
      const ResolvedOutputColumn* sqlbuilder_col = sqlbuilder_col_list[i].get();
      // The SQLBuilder does not generate queries with anonymous columns, so
      // we can't check that IsInternalAlias always matches.
      if (!IsInternalAlias(output_col->name()) &&
          IsInternalAlias(sqlbuilder_col->name())) {
        return false;
      }
      if (!IsInternalAlias(output_col->name()) &&
          output_col->name() != sqlbuilder_col->name()) {
        return false;
      }
      // This uses Equivalent rather than Equals because in tests where
      // we have alternate versions of the same proto (e.g. using
      // alt_descriptor_pool), the SQLBuilder doesn't know how to generate
      // an explicit CAST to get a particular instance of that proto type.
      if (!output_col->column().type()->Equivalent(
              sqlbuilder_col->column().type())) {
        return false;
      }

      if (!AnnotationMap::Equals(
              output_col->column().type_annotation_map(),
              sqlbuilder_col->column().type_annotation_map())) {
        return false;
      }
    }

    return true;
  }

  bool CompareIndexItemList(
      absl::Span<const std::unique_ptr<const ResolvedIndexItem>>
          output_item_list,
      absl::Span<const std::unique_ptr<const ResolvedIndexItem>>
          sqlbuilder_item_list) {
    if (output_item_list.size() != sqlbuilder_item_list.size()) {
      return false;
    }

    for (int i = 0; i < output_item_list.size(); ++i) {
      const ResolvedIndexItem* output_item = output_item_list[i].get();
      const ResolvedIndexItem* sqlbuilder_item = sqlbuilder_item_list[i].get();
      // This uses Equivalent rather than Equals because in tests where
      // we have alternate versions of the same proto (e.g. using
      // alt_descriptor_pool), the SQLBuilder doesn't know how to generate
      // an explicit CAST to get a particular instance of that proto type.
      if (!output_item->column_ref()->column().type()->Equivalent(
              sqlbuilder_item->column_ref()->column().type())) {
        return false;
      }
    }

    return true;
  }

  bool CompareColumnDefinitionList(
      absl::Span<const std::unique_ptr<const ResolvedColumnDefinition>>
          output_col_list,
      absl::Span<const std::unique_ptr<const ResolvedColumnDefinition>>
          sqlbuilder_col_list) {
    if (output_col_list.size() != sqlbuilder_col_list.size()) {
      return false;
    }

    for (int i = 0; i < output_col_list.size(); ++i) {
      const ResolvedColumnDefinition* output_col = output_col_list[i].get();
      const ResolvedColumnDefinition* sqlbuilder_col =
          sqlbuilder_col_list[i].get();
      if (IsInternalAlias(output_col->name()) ||
          IsInternalAlias(sqlbuilder_col->name())) {
        return false;
      }
      if (output_col->name() != sqlbuilder_col->name()) {
        return false;
      }
      if (!output_col->type()->Equals(sqlbuilder_col->type())) {
        return false;
      }
      if (!CompareColumnAnnotations(output_col->annotations(),
                                    sqlbuilder_col->annotations())) {
        return false;
      }
    }

    return true;
  }

  bool CompareColumnAnnotations(
      const ResolvedColumnAnnotations* output_annotations,
      const ResolvedColumnAnnotations* sqlbuilder_annotations) {
    if ((output_annotations == nullptr) !=
        (sqlbuilder_annotations == nullptr)) {
      return false;
    }
    if (output_annotations == nullptr) {
      return true;
    }
    if (output_annotations->not_null() != sqlbuilder_annotations->not_null()) {
      return false;
    }
    if (!CompareOptionList(output_annotations->option_list(),
                           sqlbuilder_annotations->option_list())) {
      return false;
    }
    if (!output_annotations->type_parameters().Equals(
            sqlbuilder_annotations->type_parameters())) {
      return false;
    }
    if (output_annotations->child_list().size() !=
        sqlbuilder_annotations->child_list().size()) {
      return false;
    }
    for (int i = 0; i < output_annotations->child_list().size(); ++i) {
      if (!CompareColumnAnnotations(output_annotations->child_list(i),
                                    sqlbuilder_annotations->child_list(i))) {
        return false;
      }
    }
    return true;
  }

  bool CompareOptionList(absl::Span<const std::unique_ptr<const ResolvedOption>>
                             output_option_list,
                         absl::Span<const std::unique_ptr<const ResolvedOption>>
                             sqlbuilder_option_list) {
    if (output_option_list.size() != sqlbuilder_option_list.size()) {
      return false;
    }

    for (int i = 0; i < sqlbuilder_option_list.size(); ++i) {
      const ResolvedOption* output_option = output_option_list[i].get();
      const ResolvedOption* sqlbuilder_option = sqlbuilder_option_list[i].get();
      // Note that we only check the Type of the option, not the entire
      // expression. This is because STRUCT-type options will have an explicit
      // Type in the SQLBuilder output SQL, even if the original SQL did not
      // specify an explicit Type for them (so we cannot use CompareNode()) on
      // these expressions.  This logic is consistent with
      // CompareOutputColumnList(), which only checks the Type and alias (and
      // not the expressions themselves).
      if (output_option->qualifier() != sqlbuilder_option->qualifier() ||
          output_option->name() != sqlbuilder_option->name() ||
          !ExpressionShapeEqual(output_option->value(),
                                sqlbuilder_option->value())) {
        return false;
      }
    }

    return true;
  }

  bool ComparePath(absl::Span<const std::string> output_path,
                   absl::Span<const std::string> sqlbuilder_path) {
    if (output_path.size() != sqlbuilder_path.size()) {
      return false;
    }

    for (int i = 0; i < sqlbuilder_path.size(); ++i) {
      if (!googlesql_base::CaseEqual(output_path[i], sqlbuilder_path[i])) {
        return false;
      }
    }

    return true;
  }

  bool CompareConnection(const ResolvedConnection* output_conn,
                         const ResolvedConnection* sqlbuilder_conn) {
    if ((output_conn == nullptr) != (sqlbuilder_conn == nullptr)) {
      return false;
    }
    if (output_conn == nullptr) {
      return true;
    }
    return googlesql_base::CaseEqual(output_conn->connection()->FullName(),
                                  sqlbuilder_conn->connection()->FullName());
  }

  bool CompareConnectionList(
      const ResolvedConnectionList* output_conn_list,
      const ResolvedConnectionList* sqlbuilder_conn_list) {
    if ((output_conn_list == nullptr) != (sqlbuilder_conn_list == nullptr)) {
      return false;
    }
    if (output_conn_list == nullptr) {
      return true;
    }
    if (!CompareConnection(output_conn_list->connection(),
                           sqlbuilder_conn_list->connection())) {
      return false;
    }
    if (output_conn_list->connection_kv_list_size() !=
        sqlbuilder_conn_list->connection_kv_list_size()) {
      return false;
    }
    for (int i = 0; i < output_conn_list->connection_kv_list_size(); ++i) {
      const ResolvedConnectionKeyValuePair* output_kv =
          output_conn_list->connection_kv_list(i);
      const ResolvedConnectionKeyValuePair* sqlbuilder_kv =
          sqlbuilder_conn_list->connection_kv_list(i);
      if (!googlesql_base::CaseEqual(output_kv->key(), sqlbuilder_kv->key()) ||
          !CompareConnection(output_kv->connection(),
                             sqlbuilder_kv->connection())) {
        return false;
      }
    }
    return true;
  }

  bool GraphElementTypeEqual(
      const std::unique_ptr<const ResolvedGraphElementType>& output,
      const std::unique_ptr<const ResolvedGraphElementType>& sqlbuilder) {
    return CompareNode(output.get(), sqlbuilder.get());
  }

  bool GraphElementLabelEqual(
      const std::unique_ptr<const ResolvedGraphElementLabel>& output,
      const std::unique_ptr<const ResolvedGraphElementLabel>& sqlbuilder) {
    return CompareNode(output.get(), sqlbuilder.get());
  }

  bool GraphPropertyDeclarationEqual(
      const std::unique_ptr<const ResolvedGraphPropertyDeclaration>&
          output_query,
      const std::unique_ptr<const ResolvedGraphPropertyDeclaration>&
          sqlbuilder_query) {
    return CompareNode(output_query.get(), sqlbuilder_query.get());
  }

  bool GraphPropertyDefinitionEqual(
      const std::unique_ptr<const ResolvedGraphPropertyDefinition>& output,
      const std::unique_ptr<const ResolvedGraphPropertyDefinition>&
          sqlbuilder) {
    return output->property_declaration_name() ==
               sqlbuilder->property_declaration_name() &&
           output->sql() == sqlbuilder->sql() &&
           CompareExpressionShape(output->expr(), sqlbuilder->expr(),
                                  /*mark_fields_accessed=*/true) &&
           output->is_measure() == sqlbuilder->is_measure();
  }

  bool GraphNodeTableReferenceEqual(
      const ResolvedGraphNodeTableReference* output,
      const ResolvedGraphNodeTableReference* sqlbuilder) {
    if ((output == nullptr) != (sqlbuilder == nullptr)) {
      return false;
    }
    if (output == nullptr) {
      return true;
    }
    if (output->node_table_identifier() !=
        sqlbuilder->node_table_identifier()) {
      return false;
    }
    if (!absl::c_equal(
            output->edge_table_column_list(),
            sqlbuilder->edge_table_column_list(),
            absl::bind_front(&AnalyzerTestRunner::ExpressionPtrShapeEqual,
                             this))) {
      return false;
    }
    if (!absl::c_equal(
            output->node_table_column_list(),
            sqlbuilder->node_table_column_list(),
            absl::bind_front(&AnalyzerTestRunner::ExpressionPtrShapeEqual,
                             this))) {
      return false;
    }
    return true;
  }

  bool GraphElementTableEqual(
      const std::unique_ptr<const ResolvedGraphElementTable>& output,
      const std::unique_ptr<const ResolvedGraphElementTable>& sqlbuilder) {
    if (output->alias() != sqlbuilder->alias()) {
      return false;
    }
    if (!CompareNode(output->input_scan(), sqlbuilder->input_scan())) {
      return false;
    }
    if (!absl::c_equal(
            output->key_list(), sqlbuilder->key_list(),
            absl::bind_front(&AnalyzerTestRunner::ExpressionPtrShapeEqual,
                             this))) {
      return false;
    }
    if (output->label_name_list() != sqlbuilder->label_name_list()) {
      return false;
    }
    if (!absl::c_equal(
            output->property_definition_list(),
            sqlbuilder->property_definition_list(),
            absl::bind_front(&AnalyzerTestRunner::GraphPropertyDefinitionEqual,
                             this))) {
      return false;
    }
    if (!GraphNodeTableReferenceEqual(output->source_node_reference(),
                                      sqlbuilder->source_node_reference())) {
      return false;
    }
    if (!GraphNodeTableReferenceEqual(output->dest_node_reference(),
                                      sqlbuilder->dest_node_reference())) {
      return false;
    }
    if (!CompareNode(output->dynamic_label(), sqlbuilder->dynamic_label())) {
      return false;
    }
    if (!CompareNode(output->dynamic_properties(),
                     sqlbuilder->dynamic_properties())) {
      return false;
    }
    return true;
  }

  // This method is executed to populate the output of
  // undeclared_parameters.test.
  void TestUndeclaredParameters(const AnalyzerOutput* analyzer_output,
                                std::string* result_string) {
    std::string parameters_str;
    if (!analyzer_output->undeclared_parameters().empty()) {
      EXPECT_THAT(analyzer_output->undeclared_positional_parameters(),
                  ::testing::IsEmpty());
      parameters_str = absl::StrJoin(
          analyzer_output->undeclared_parameters(), "\n",
          [](std::string* out,
             const std::pair<std::string, const Type*>& name_and_type) {
            absl::StrAppend(out, name_and_type.first, ": ",
                            name_and_type.second->DebugString());
          });
    } else if (!analyzer_output->undeclared_positional_parameters().empty()) {
      EXPECT_THAT(analyzer_output->undeclared_parameters(),
                  ::testing::IsEmpty());
      parameters_str =
          absl::StrJoin(analyzer_output->undeclared_positional_parameters(),
                        "\n", [](std::string* out, const Type* type) {
                          absl::StrAppend(out, type->DebugString());
                        });
    }
    absl::StrAppend(result_string, "[UNDECLARED_PARAMETERS]\n", parameters_str,
                    "\n\n");
  }

  // This method is called to augment test output when
  // show_referenced_property_graph option is specified.
  void TestReferencedPropertyGraph(const AnalyzerOutput* analyzer_output,
                                   std::string* result_string) {
    absl::StrAppend(result_string, "[has_graph_references=",
                    analyzer_output->has_graph_references(), "]");
  }

  // This method is executed to populate the output of parse_locations.test.
  void TestLiteralReplacementInGoldens(absl::string_view sql,
                                       const AnalyzerOptions& analyzer_options,
                                       const AnalyzerOutput* analyzer_output,
                                       std::string* result_string) {
    std::string new_sql;
    LiteralReplacementMap literal_map;
    GeneratedParameterMap generated_parameters;
    absl::Status status = ReplaceLiteralsByParameters(
        sql, literal_replacement_options_, analyzer_options,
        analyzer_output->resolved_statement(), &literal_map,
        &generated_parameters, &new_sql);
    if (status.ok()) {
      absl::StrAppend(result_string, "[REPLACED_LITERALS]\n", new_sql, "\n\n");
    } else {
      absl::StrAppend(result_string,
                      "Failed to replace literals: ", status.message());
    }
  }

  void CheckSupportedStatementKind(
      absl::string_view sql, const ResolvedStatement* stmt,
      AnalyzerOptions options, Catalog* catalog,
      const ASTStatement* parsed_statement = nullptr) {
    // We want `stmt`'s kind to be the only supported statement kind.
    options.mutable_language()->SetSupportedStatementKinds({});

    // Add the statement kind, plus any extra statement kinds that are needed.
    while (true) {
      ResolvedNodeKind kind = stmt->node_kind();
      options.mutable_language()->AddSupportedStatementKind(kind);

      if (kind == RESOLVED_GENERALIZED_QUERY_STMT) {
        // ResolvedGeneralizedQueryStmt comes out for queries, which can't be
        // started unless ResolvedQueryStmt is also enabled.
        options.mutable_language()->AddSupportedStatementKind(
            RESOLVED_QUERY_STMT);
        // Assume that we also support terminal queries (queries with no output)
        // if we support generalized queries.
        options.mutable_language()->AddSupportedStatementKind(
            RESOLVED_TERMINAL_QUERY_STMT);
        break;
      } else if (kind == RESOLVED_TERMINAL_QUERY_STMT) {
        // ResolvedTerminalQueryStmt comes out for queries, which can't be
        // started unless ResolvedQueryStmt is also enabled.
        options.mutable_language()->AddSupportedStatementKind(
            RESOLVED_QUERY_STMT);
        break;
      } else if (kind == RESOLVED_SUBPIPELINE_STMT) {
        // ResolvedSubpipelineStmt can also include generalized pipe operators
        // so add ResolvedGeneralizedQueryStmt too.
        options.mutable_language()->AddSupportedStatementKind(
            RESOLVED_GENERALIZED_QUERY_STMT);
        break;

      } else if (kind == RESOLVED_EXPLAIN_STMT) {
        stmt = stmt->GetAs<ResolvedExplainStmt>()->statement();
      } else if (kind == RESOLVED_STATEMENT_WITH_PIPE_OPERATORS_STMT) {
        stmt =
            stmt->GetAs<ResolvedStatementWithPipeOperatorsStmt>()->statement();
      } else {
        break;
      }
    }

    options.set_column_id_sequence_number(nullptr);

    TypeFactory factory;
    std::unique_ptr<const AnalyzerOutput> output;

    // Analyzer should work when the statement kind is supported.
    GOOGLESQL_EXPECT_OK(AnalyzeStatementWithOptionalAst(sql, parsed_statement, options,
                                              catalog, &factory, &output));

    // Analyzer should fail when the statement kind is not supported.
    options.mutable_language()->SetSupportedStatementKinds(
        {RESOLVED_EXPLAIN_STMT});
    EXPECT_FALSE(AnalyzeStatementWithOptionalAst(sql, parsed_statement, options,
                                                 catalog, &factory, &output)
                     .ok());
  }

  // This method is called for every valid query statement used in the analyzer
  // golden files. It does not produce any golden output, just check that
  // literals can be successfully replaced by parameters. If this test method
  // fails, be sure to add the query that caused the failure to
  // parse_locations.test.
  absl::Status CheckLiteralReplacement(
      absl::string_view sql, const AnalyzerOptions& original_options,
      Catalog* catalog, const AnalyzerOutput* original_analyzer_output,
      const ASTStatement* parsed_statement = nullptr) {
    // Do not attempt literal replacement, since query parameters are disallowed
    // in all of below cases.
    if (original_analyzer_output->resolved_statement()->node_kind() ==
            RESOLVED_CREATE_FUNCTION_STMT ||
        original_analyzer_output->resolved_statement()->node_kind() ==
            RESOLVED_CREATE_TABLE_FUNCTION_STMT ||
        original_analyzer_output->resolved_statement()->node_kind() ==
            RESOLVED_CREATE_PROCEDURE_STMT ||
        original_analyzer_output->resolved_statement()->node_kind() ==
            RESOLVED_CREATE_VIEW_STMT ||
        original_analyzer_output->resolved_statement()->node_kind() ==
            RESOLVED_CREATE_MATERIALIZED_VIEW_STMT ||
        original_analyzer_output->resolved_statement()->node_kind() ==
            RESOLVED_CREATE_APPROX_VIEW_STMT ||
        original_analyzer_output->resolved_statement()->node_kind() ==
            RESOLVED_CREATE_DATA_POLICY_STMT ||
        original_analyzer_output->resolved_statement()->node_kind() ==
            RESOLVED_ALTER_DATA_POLICY_STMT ||
        original_options.statement_context() ==
            StatementContext::CONTEXT_MODULE) {
      return absl::OkStatus();
    }

    // Only attempt literal replacement when the query uses named parameters,
    // not positional ? parameters.
    if (original_options.parameter_mode() != PARAMETER_NAMED) {
      return absl::OkStatus();
    }

    AnalyzerOptions options = original_options;
    options.set_record_parse_locations(true);

    // Don't mess up any shared sequence generator for the original query.
    options.set_column_id_sequence_number(nullptr);

    TypeFactory type_factory;
    std::unique_ptr<const AnalyzerOutput> analyzer_output;
    GOOGLESQL_RET_CHECK_OK(AnalyzeStatementWithOptionalAst(sql, parsed_statement, options,
                                                 catalog, &type_factory,
                                                 &analyzer_output));

    std::string new_sql;
    bool has_replaced_sql = false;
    auto make_dbg_info = [&](const AnalyzerOutput* new_output = nullptr) {
      std::string info = absl::StrCat(
          "\n[QUERY WITH LITERALS]:\n", sql, "\n Initial resolved AST:\n",
          analyzer_output->resolved_statement()->DebugString());
      if (has_replaced_sql) {
        absl::StrAppend(&info, "\n[REPLACED LITERALS]:\n", new_sql);
      }
      if (new_output != nullptr) {
        absl::StrAppend(&info, "\n New resolved AST:\n",
                        new_output->resolved_statement()->DebugString());
      }
      return info;
    };

    LiteralReplacementMap literal_map;
    GeneratedParameterMap generated_parameters;
    absl::Status status = ReplaceLiteralsByParameters(
        sql, literal_replacement_options_, options,
        analyzer_output->resolved_statement(), &literal_map,
        &generated_parameters, &new_sql);
    GOOGLESQL_EXPECT_OK(status) << make_dbg_info();
    GOOGLESQL_RETURN_IF_ERROR(status);

    has_replaced_sql = true;

    // If no literals were replaced and the SQL text is unchanged, re-analyzing
    // `new_sql` with identical `options` and running
    // ReplaceLiteralsByParameters a second time would repeat the exact same
    // work on identical inputs.
    if (literal_map.empty() && generated_parameters.empty() && new_sql == sql) {
      return absl::OkStatus();
    }

    TypeFactory new_type_factory;
    std::unique_ptr<const AnalyzerOutput> new_analyzer_output;

    // Make sure that re-analyzing the statement produces the same output types.
    AnalyzerOptions new_options = options;
    for (const auto& pair : generated_parameters) {
      const std::string& parameter_name = pair.first;
      const Type* parameter_type = pair.second.type();
      GOOGLESQL_RET_CHECK_OK(
          new_options.AddQueryParameter(parameter_name, parameter_type))
          << make_dbg_info();
    }
    status = AnalyzeStatement(new_sql, new_options, catalog, &new_type_factory,
                              &new_analyzer_output);
    // analyzer_function_test.cc has a test that introduces a test function
    // NULL_OF_TYPE that only accepts literals, no parameters. Conversion to
    // parameters will fail for that function. We could introduce an extra
    // test option to turn off literal replacement testing but that's too
    // much bloat for a one-off.
    if (absl::StrContains(status.message(),
                          "Argument to NULL_OF_TYPE must be a literal")) {
      // Expected failure for NULL_OF_TYPE test function, ignore.
      return absl::OkStatus();
    }
    // Another case includes functions that require expressions with values that
    // can be known at compile time. Parameters do not satisfy this property.
    // Approximate distance functions are one such example. This class of
    // functions takes an optional third argument `options` of JSON or PROTO
    // Type, and requires that `options` is a constant expression which can
    // be evaluated at compile-time. Since the value of parameters is known
    // execution time, they should be excluded. Thus, an error is correctly
    // returned if a parameter is passed to one of these functions, and we
    // should also disable literal to parameter replacement in analyzer tests
    // that contain such function calls.
    if (absl::StrContains(
            status.message(),
            "No matching signature for function APPROX_COSINE_DISTANCE")) {
      return absl::OkStatus();
    }
    if (absl::StrContains(
            status.message(),
            "No matching signature for function APPROX_EUCLIDEAN_DISTANCE")) {
      return absl::OkStatus();
    }
    if (absl::StrContains(
            status.message(),
            "No matching signature for function APPROX_DOT_PRODUCT")) {
      return absl::OkStatus();
    }
    // Literal replacement is not supported for GROUPING function. The literal
    // replacer operates by finding character ranges of
    // ResolvedLiteral AST nodes and replacing them with parameters in the
    // original query text. The GROUPING function references the expression via
    // ColumnRef, so literals within the GROUPING function are not replaced.
    if (absl::StrContains(status.message(),
                          "GROUPING must have an argument that exists within "
                          "the group-by expression list")) {
      return absl::OkStatus();
    }
    GOOGLESQL_EXPECT_OK(status) << make_dbg_info(new_analyzer_output.get());
    GOOGLESQL_RETURN_IF_ERROR(status);

    // Check the return types of old and new output.
    if (analyzer_output->resolved_statement()->node_kind() ==
        RESOLVED_QUERY_STMT) {
      const auto& columns = analyzer_output->resolved_statement()
                                ->GetAs<ResolvedQueryStmt>()
                                ->output_column_list();
      const auto& new_columns = new_analyzer_output->resolved_statement()
                                    ->GetAs<ResolvedQueryStmt>()
                                    ->output_column_list();
      EXPECT_EQ(columns.size(), new_columns.size())
          << make_dbg_info(new_analyzer_output.get());
      for (int i = 0; i < std::min(columns.size(), new_columns.size()); i++) {
        EXPECT_EQ(columns[i]->column().type()->DebugString(),
                  new_columns[i]->column().type()->DebugString())
            << "\ncolumns[" << i
            << "]: " << columns[i]->column().type()->DebugString()
            << "\nnew_columns[" << i
            << "]: " << new_columns[i]->column().type()->DebugString() << "\n"
            << make_dbg_info(new_analyzer_output.get());
      }
    }
    // Replacing literals by parameters again should not change the output nor
    // detect any new literals.
    std::string new_new_sql;
    LiteralReplacementMap new_literal_map;
    GeneratedParameterMap new_generated_parameters;
    status = ReplaceLiteralsByParameters(
        new_sql, literal_replacement_options_, new_options,
        new_analyzer_output->resolved_statement(), &new_literal_map,
        &new_generated_parameters, &new_new_sql);
    GOOGLESQL_EXPECT_OK(status) << make_dbg_info(new_analyzer_output.get());
    GOOGLESQL_RETURN_IF_ERROR(status);
    EXPECT_EQ(new_sql, new_new_sql) << make_dbg_info(new_analyzer_output.get());
    EXPECT_EQ(new_literal_map.size(), 0)
        << make_dbg_info(new_analyzer_output.get());
    EXPECT_EQ(new_generated_parameters.size(), 0)
        << make_dbg_info(new_analyzer_output.get());
    return absl::OkStatus();
  }

  void TestSqlBuilder(absl::string_view test_case,
                      const AnalyzerOptions& orig_options, Catalog* catalog,
                      bool is_statement, const AnalyzerOutput* analyzer_output,
                      std::string* result_string) {
    ABSL_CHECK(analyzer_output != nullptr);
    result_string->clear();

    absl::string_view target_syntax_mode =
        test_case_options_.GetString(kSqlBuilderTargetSyntaxMode);
    if (target_syntax_mode == kSqlBuilderTargetSyntaxModePipe) {
      TestSqlBuilderForTargetSyntaxMode(
          test_case, SQLBuilder::TargetSyntaxMode::kPipe,
          kSqlBuilderTargetSyntaxModePipe, false, orig_options, catalog,
          is_statement, analyzer_output, result_string);
    } else if (target_syntax_mode == kSqlBuilderTargetSyntaxModeStandard) {
      TestSqlBuilderForTargetSyntaxMode(
          test_case, SQLBuilder::TargetSyntaxMode::kStandard,
          kSqlBuilderTargetSyntaxModeStandard, false, orig_options, catalog,
          is_statement, analyzer_output, result_string);
    } else if (target_syntax_mode == kSqlBuilderTargetSyntaxModeBoth) {
      SqlBuilderCachedVerification standard_result;
      TestSqlBuilderForTargetSyntaxMode(
          test_case, SQLBuilder::TargetSyntaxMode::kStandard,
          kSqlBuilderTargetSyntaxModeStandard, true, orig_options, catalog,
          is_statement, analyzer_output, result_string,
          /*cached_standard_result=*/nullptr, &standard_result);
      TestSqlBuilderForTargetSyntaxMode(
          test_case, SQLBuilder::TargetSyntaxMode::kPipe,
          kSqlBuilderTargetSyntaxModePipe, true, orig_options, catalog,
          is_statement, analyzer_output, result_string,
          /*cached_standard_result=*/&standard_result, /*out_result=*/nullptr);
    } else {
      FAIL() << "Unrecognized value for " << kSqlBuilderTargetSyntaxMode
             << ": '" << target_syntax_mode << "'";
    }
  }

  void FillTargetSyntaxMapFromOptions(const ResolvedNode* root_node,
                                      TargetSyntaxMap* target_syntax_map) {
    absl::string_view mode =
        test_case_options_.GetString(kSqlBuilderTargetSyntaxMapMode);
    if (mode.empty()) {
      return;
    } else if (mode == "kChainedFunctionCall") {
      // Set this TargetSyntaxMap mode on all ResolvedFunctionCalls.
      std::vector<const ResolvedNode*> function_call_nodes;
      root_node->GetDescendantsSatisfying(
          &ResolvedNode::Is<ResolvedFunctionCallBase>, &function_call_nodes);
      for (const ResolvedNode* node : function_call_nodes) {
        (*target_syntax_map)[node] = SQLBuildTargetSyntax::kChainedFunctionCall;
      }
    } else {
      FAIL() << "Unrecognized value for " << kSqlBuilderTargetSyntaxMapMode
             << ": '" << mode << "'";
    }
  }

  void TestSqlBuilderForTargetSyntaxMode(
      absl::string_view test_case,
      SQLBuilder::TargetSyntaxMode target_syntax_mode,
      absl::string_view target_syntax_mode_name, bool show_target_syntax_mode,
      const AnalyzerOptions& orig_options, Catalog* catalog, bool is_statement,
      const AnalyzerOutput* analyzer_output, std::string* result_string,
      const SqlBuilderCachedVerification* cached_standard_result = nullptr,
      SqlBuilderCachedVerification* out_result = nullptr) {
    const ResolvedNode* ast;
    if (is_statement) {
      ast = analyzer_output->resolved_statement();
    } else {
      ast = analyzer_output->resolved_expr();
    }
    ABSL_CHECK(ast != nullptr)
        << "ResolvedAST passed to SQLBuilder should be either a "
           "ResolvedStatement or a ResolvedExpr";

    AnalyzerOptions options = orig_options;
    // Don't mess up any shared sequence generator for the original query.
    options.set_column_id_sequence_number(nullptr);
    // The SQLBuilder sometimes adds an outer project to fix column names,
    // which can result in WITH clauses in subqueries, so we always enable
    // that feature.
    options.mutable_language()->EnableLanguageFeature(FEATURE_WITH_ON_SUBQUERY);

    SQLBuilder::SQLBuilderOptions builder_options(options.language());
    builder_options.undeclared_parameters =
        analyzer_output->undeclared_parameters();
    builder_options.undeclared_positional_parameters =
        analyzer_output->undeclared_positional_parameters();
    builder_options.catalog = catalog;
    builder_options.target_syntax_map =
        InternalAnalyzerOutputProperties::GetTargetSyntaxMap(
            analyzer_output->analyzer_output_properties());
    FillTargetSyntaxMapFromOptions(ast, &builder_options.target_syntax_map);
    builder_options.target_syntax_mode = target_syntax_mode;
    const std::string positional_parameter_mode =
        test_case_options_.GetString(kSqlBuilderPositionalParameterMode);
    if (positional_parameter_mode == "question_mark") {
      builder_options.positional_parameter_mode =
          SQLBuilder::SQLBuilderOptions::kQuestionMark;
    } else if (positional_parameter_mode == "named") {
      options.clear_positional_query_parameters();
      options.set_parameter_mode(ParameterMode::PARAMETER_NAMED);
      options.set_allow_undeclared_parameters(true);
      builder_options.positional_parameter_mode =
          SQLBuilder::SQLBuilderOptions::kNamed;
    } else {
      FAIL() << "Unrecognized value for " << kSqlBuilderPositionalParameterMode
             << ": '" << positional_parameter_mode << "'";
    }

    SQLBuilderWithNestedCatalogSupport builder(builder_options);
    absl::Status visitor_status = builder.Process(*ast);

    std::string builder_sql;
    if (visitor_status.ok()) {
      auto sql_or_error = builder.GetSql();
      if (sql_or_error.ok()) {
        builder_sql = sql_or_error.value();
      } else {
        visitor_status = sql_or_error.status();
      }
    }

    if (!visitor_status.ok()) {
      if (test_case_options_.GetString(kAllowInternalErrorTodoBug).empty()) {
        EXPECT_EQ(visitor_status.code(), absl::StatusCode::kInternal)
            << "Query cannot return internal error without non-empty ["
            << kAllowInternalErrorTodoBug << "] option: " << visitor_status
            << "; input_ast: " << ast->DebugString();
      } else {
        GOOGLESQL_EXPECT_OK(visitor_status) << "; input_ast: " << ast->DebugString();
      }

      *result_string =
          absl::StrCat("ERROR from SQLBuilder: ", FormatError(visitor_status));
      FAIL() << *result_string;
    }

    // If kPipe SQLBuilder produced the exact same SQL string as kStandard,
    // reuse the verified FormatSql, re-analysis, and tree/shape comparison
    // results from kStandard. Enabling FEATURE_PIPES is purely additive syntax
    // (never reserves keywords or alters parsing/resolution/builtins of a
    // non-pipe query that already succeeded without FEATURE_PIPES).
    if (cached_standard_result != nullptr && cached_standard_result->valid &&
        builder_sql == cached_standard_result->builder_sql) {
      if (test_case_options_.GetBool(kShowSqlBuilderOutput)) {
        if (show_target_syntax_mode) {
          absl::StrAppend(result_string, "[SQLBUILDER_TARGET_SYNTAX_MODE ",
                          target_syntax_mode_name, "]\n");
        }
        absl::StrAppend(result_string, "[SQLBUILDER_OUTPUT]\n",
                        cached_standard_result->formatted_sql, "\n\n");
      }
      absl::StrAppend(result_string,
                      cached_standard_result->diff_and_shape_suffix);
      return;
    }

    std::string formatted_sql;
    bool has_formatted_sql = false;
    auto ensure_formatted_sql = [&]() -> const std::string& {
      if (!has_formatted_sql) {
        has_formatted_sql = true;
        if (is_statement) {
          const absl::Status status = FormatSql(builder_sql, &formatted_sql);
          if (!status.ok()) {
            GOOGLESQL_VLOG(1) << "FormatSql error: " << FormatError(status);
          }
        } else {
          formatted_sql = builder_sql;
        }
      }
      return formatted_sql;
    };

    // Enable Pipes syntax in reanalyzer if the target syntax mode is kPipe.
    // Reuse `catalog` rather than calling CreateCatalog(options): neither
    // FEATURE_WITH_ON_SUBQUERY nor FEATURE_PIPES changes SampleCatalog, and
    // rebuilding would miss the catalog cache on [language_features=NONE]
    // tests.
    if (target_syntax_mode == QueryExpression::TargetSyntaxMode::kPipe) {
      options.mutable_language()->EnableLanguageFeature(FEATURE_PIPES);
    }
    TypeFactory type_factory;

    std::unique_ptr<const AnalyzerOutput> sqlbuilder_output;
    absl::Status re_analyze_status =
        is_statement ? AnalyzeStatement(builder_sql, options, catalog,
                                        &type_factory, &sqlbuilder_output)
                     : AnalyzeExpression(builder_sql, options, catalog,
                                         &type_factory, &sqlbuilder_output);
    if (GOOGLESQL_VLOG_IS_ON(1)) {
      ensure_formatted_sql();
    }
    bool sqlbuilder_tree_matches_original_tree = false;
    // Re-analyzing the query should never fail.
    if (!re_analyze_status.ok()) {
      std::string status_string = absl::StrCat(re_analyze_status);
      static constexpr LazyRE2 kPathRegex = {
          R"((?m)^([a-zA-Z0-9_/.-]+):[0-9]+$)"};
      RE2::GlobalReplace(&status_string, *kPathRegex, "\\1:X");
      // Normalize header lines so that "==" isn't confused with the file based
      // test driver's separator.
      static constexpr LazyRE2 kHeaderRegex = {R"((?m)^=== (.*) ===\s*$)"};
      RE2::GlobalReplace(&status_string, *kHeaderRegex, "~~~ \\1 ~~~");
      *result_string = absl::StrCat(
          "ERROR while analyzing SQLBuilder output: ", status_string,
          "\n[SQLBUILDER SQL]\n", ensure_formatted_sql());

      FAIL() << *result_string;
    }

    sqlbuilder_tree_matches_original_tree =
        is_statement ? CompareStatement(analyzer_output->resolved_statement(),
                                        sqlbuilder_output->resolved_statement())
                     : CompareNode(analyzer_output->resolved_expr(),
                                   sqlbuilder_output->resolved_expr());

    if (test_case_options_.GetBool(kShowSqlBuilderOutput)) {
      if (show_target_syntax_mode) {
        absl::StrAppend(result_string, "[SQLBUILDER_TARGET_SYNTAX_MODE ",
                        target_syntax_mode_name, "]\n");
      }
      absl::StrAppend(result_string, "[SQLBUILDER_OUTPUT]\n",
                      ensure_formatted_sql(), "\n\n");
    }

    // Skip printing analysis of the SQLBuilder output if positional parameters
    // were output with names.
    if (options.parameter_mode() == PARAMETER_POSITIONAL &&
        builder_options.positional_parameter_mode ==
            SQLBuilder::SQLBuilderOptions::kNamed) {
      if (out_result != nullptr) {
        out_result->valid = true;
        out_result->builder_sql = std::move(builder_sql);
        out_result->formatted_sql = std::move(formatted_sql);
      }
      return;
    }

    const size_t suffix_start = result_string->size();
    if (!sqlbuilder_tree_matches_original_tree &&
        test_case_options_.GetBool(kShowSqlBuilderResolvedASTDiff)) {
      absl::StrAppend(
          result_string, "[SQLBUILDER_ANALYSIS]\n",
          "* Resolved AST tree of SQLBuilder output does not match the "
          "original resolved tree\n",
          "\n[SQLBUILDER_RESOLVED_AST]\n",
          sqlbuilder_output->resolved_statement()->DebugString(),
          "\n[ORIGINAL_RESOLVED_AST]\n",
          analyzer_output->resolved_statement()->DebugString(), "\n");
    }

    const bool shape_matches =
        is_statement
            ? CompareStatementShape(analyzer_output->resolved_statement(),
                                    sqlbuilder_output->resolved_statement())
            : CompareExpressionShape(analyzer_output->resolved_expr(),
                                     sqlbuilder_output->resolved_expr());
    if (!shape_matches) {
      if (!test_case_options_.GetBool(kShowSqlBuilderOutput)) {
        absl::StrAppend(result_string, "[SQLBUILDER_OUTPUT]\n",
                        ensure_formatted_sql(), "\n\n");
      }
      absl::StrAppend(result_string, "[SQLBUILDER_RESOLVED_AST_SHAPE]\n",
                      "* Resolved tree of SQLBuilder output does not have the "
                      "same shape as the original resolved tree\n",
                      "\n[SQLBUILDER_RESOLVED_AST]\n",
                      sqlbuilder_output->resolved_statement()->DebugString(),
                      "\n");
    }
    if (out_result != nullptr) {
      out_result->valid = true;
      out_result->builder_sql = std::move(builder_sql);
      out_result->formatted_sql = std::move(formatted_sql);
      out_result->diff_and_shape_suffix = result_string->substr(suffix_start);
    }
  }

  file_based_test_driver::TestCaseOptions test_case_options_;
  googlesql_base::SequenceNumber custom_id_sequence_;
  TestDumperCallback test_dumper_callback_ = nullptr;
  std::vector<std::unique_ptr<AnnotationSpec>>
      engine_specific_annotation_specs_;
  std::vector<AnalyzerRuntimeInfo> runtime_info_list_;
  LiteralReplacementOptions literal_replacement_options_;
  CatalogFactory catalog_factory_;
  std::string prev_prepare_database_name_;
  absl::flat_hash_map<std::string, RewriteOptions>
      parsed_rewrite_options_cache_;
  absl::flat_hash_map<std::string, LanguageOptions::LanguageFeatureSet>
      parsed_language_features_cache_;
  FileDescriptorSetMap serialize_fds_map_;
};

void ValidateRuntimeInfo(const AnalyzerRuntimeInfo& info) {
  // We can't really check the absolute values, since timers are weird. But
  // we should able to check that some relative properties hold.
  for (ResolvedASTRewrite rewriter :
       googlesql_base::EnumerateEnumValues<ResolvedASTRewrite>()) {
    EXPECT_LE(info.rewriters_details(rewriter).elapsed_duration(),
              info.rewriters_timed_value().elapsed_duration());
    if (info.rewriters_details(rewriter).elapsed_duration() >
        absl::Duration{}) {
      EXPECT_GE(info.rewriters_details(rewriter).count, 0);
    }
  }
  EXPECT_GT(info.sum_elapsed_duration(), absl::ZeroDuration());
  EXPECT_GT(info.parser_runtime_info().parser_timed_value().elapsed_duration(),
            absl::ZeroDuration());
  EXPECT_GT(info.overall_timed_value().elapsed_duration(),
            absl::ZeroDuration());

  AnalyzerLogEntry log_entry = info.log_entry();

  EXPECT_GT(log_entry.num_lexical_tokens(), 0);

  std::vector<AnalyzerLogEntry::LoggedOperationCategory> expected_categories = {
      AnalyzerLogEntry::RESOLVER, AnalyzerLogEntry::PARSER};
  for (auto& stage : expected_categories) {
    int count = 0;
    for (const AnalyzerLogEntry::ExecutionStatsByOpEntry& op :
         log_entry.execution_stats_by_op()) {
      if (op.key() == stage) {
        const auto& stats = op.value();
        EXPECT_GT(1e9 * stats.wall_time().seconds() + stats.wall_time().nanos(),
                  0)
            << stage << " has " << stats.DebugString();
        ++count;
      }
    }
    EXPECT_EQ(count, 1) << stage;
  }
}

bool RunAllTests(TestDumperCallback callback) {
  AnalyzerTestRunner runner(std::move(callback));
  std::string filename = absl::GetFlag(FLAGS_test_file);
  file_based_test_driver::FileBasedTestDriverConfig config;

  bool result = file_based_test_driver::RunTestCasesFromFiles(
      filename, absl::bind_front(&AnalyzerTestRunner::RunTest, &runner),
      config);

  AnalyzerRuntimeInfo aggregate_info;
  for (const AnalyzerRuntimeInfo& info : runner.runtime_info_list()) {
    ValidateRuntimeInfo(info);
    aggregate_info.AccumulateAll(info);
  }

  ABSL_LOG(INFO) << "Aggregate Runtime Info:\n"
            << aggregate_info.DebugString(runner.runtime_info_list().size());

  return result;
}

class RunAnalyzerTest : public ::testing::Test {};

TEST_F(RunAnalyzerTest, AnalyzeQueries) {
  // Run all test files that matches the pattern flag.
  EXPECT_TRUE(RunAllTests(nullptr /* test_dumper_callback */));
}

}  // namespace googlesql

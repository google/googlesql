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

#include "googlesql/common/sql_function_utils.h"

#include <optional>
#include <string>
#include <vector>

#include "googlesql/public/function.h"
#include "googlesql/public/sql_function.h"
#include "googlesql/public/templated_sql_function.h"
#include "googlesql/resolved_ast/resolved_ast.h"
#include "googlesql/resolved_ast/resolved_node_kind.pb.h"
#include "absl/base/nullability.h"
#include "absl/status/statusor.h"
#include "googlesql/base/ret_check.h"

namespace googlesql {

bool IsSqlDefined(const Function* /*absl_nullable*/ function) {
  return function != nullptr && (function->Is<SQLFunctionInterface>() ||
                                 function->Is<TemplatedSQLFunction>());
}

absl::StatusOr<std::vector<std::string>> GetSqlFunctionArgumentNames(
    const Function* /*absl_nullable*/ function) {
  GOOGLESQL_RET_CHECK(function != nullptr);
  if (function->Is<TemplatedSQLFunction>()) {
    return function->GetAs<TemplatedSQLFunction>()->GetArgumentNames();
  }
  if (function->Is<SQLFunctionInterface>()) {
    return function->GetAs<SQLFunctionInterface>()->GetArgumentNames();
  }
  GOOGLESQL_RET_CHECK_FAIL() << "Expected a SQL-defined function, got: "
                   << function->DebugString();
}

absl::StatusOr<std::optional<SqlFunctionBodyInfo>> ExtractSqlFunctionBodyInfo(
    const Function* /*absl_nullable*/ function,
    const ResolvedFunctionCallInfo* /*absl_nullable*/ function_call_info) {
  if (function == nullptr || !IsSqlDefined(function)) {
    return std::nullopt;
  }
  if (function_call_info != nullptr &&
      function_call_info->Is<TemplatedSQLFunctionCall>()) {
    const auto* templated_call =
        function_call_info->GetAs<TemplatedSQLFunctionCall>();
    return SqlFunctionBodyInfo{
        .body_expr = templated_call->expr(),
        .aggregate_expression_list =
            &templated_call->aggregate_expression_list(),
    };
  }
  GOOGLESQL_RET_CHECK(!function->Is<TemplatedSQLFunction>())
      << "Expected TemplatedSQLFunctionCall info for TemplatedSQLFunction: "
      << function->DebugString();
  const auto* sql_fn = function->GetAs<SQLFunctionInterface>();
  return SqlFunctionBodyInfo{
      .body_expr = sql_fn->FunctionExpression(),
      .aggregate_expression_list = sql_fn->aggregate_expression_list(),
  };
}

absl::StatusOr<std::optional<SqlFunctionBodyInfo>> ExtractSqlFunctionBodyInfo(
    const ResolvedFunctionCall& call) {
  return ExtractSqlFunctionBodyInfo(call.function(),
                                    call.function_call_info().get());
}

absl::StatusOr<std::optional<SqlFunctionBodyInfo>> ExtractSqlFunctionBodyInfo(
    const ResolvedAggregateFunctionCall& call) {
  return ExtractSqlFunctionBodyInfo(call.function(),
                                    call.function_call_info().get());
}

absl::StatusOr<std::optional<SqlFunctionBodyInfo>> ExtractSqlFunctionBodyInfo(
    const ResolvedFunctionCallBase& call) {
  if (!IsSqlDefined(call.function())) {
    return std::nullopt;
  }
  switch (call.node_kind()) {
    case RESOLVED_FUNCTION_CALL:
      return ExtractSqlFunctionBodyInfo(*call.GetAs<ResolvedFunctionCall>());
    case RESOLVED_AGGREGATE_FUNCTION_CALL:
      return ExtractSqlFunctionBodyInfo(
          *call.GetAs<ResolvedAggregateFunctionCall>());
    default:
      GOOGLESQL_RET_CHECK_FAIL() << "Unsupported node kind for SQL-defined function: "
                       << call.node_kind_string();
  }
}

}  // namespace googlesql

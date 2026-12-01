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

#ifndef GOOGLESQL_COMMON_SQL_FUNCTION_UTILS_H_
#define GOOGLESQL_COMMON_SQL_FUNCTION_UTILS_H_

#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "googlesql/public/function.h"
#include "googlesql/resolved_ast/resolved_ast.h"
#include "absl/base/nullability.h"
#include "absl/status/statusor.h"

namespace googlesql {

// Returns true iff `function` is non-null and its body is defined in SQL
// (i.e. it is a `SQLFunctionInterface` or `TemplatedSQLFunction`).
bool IsSqlDefined(const Function* /*absl_nullable*/ function);

// Returns the argument names of a SQL-defined function (`SQLFunctionInterface`
// or `TemplatedSQLFunction`). Returns an internal error if `function` is null
// or not SQL-defined.
absl::StatusOr<std::vector<std::string>> GetSqlFunctionArgumentNames(
    const Function* /*absl_nullable*/ function);

// Non-owning view of the resolved body expression and optional aggregate
// expression list for a call to a SQL-defined function (`SQLFunctionInterface`
// or `TemplatedSQLFunction`).
//
// `body_expr` and `aggregate_expression_list` are backed by either the call's
// `TemplatedSQLFunctionCall` or the `SQLFunctionInterface` declaration.
struct SqlFunctionBodyInfo {
  const ResolvedExpr* /*absl_nullable*/ body_expr = nullptr;
  const std::vector<
      std::unique_ptr<const ResolvedComputedColumnBase>>* /*absl_nullable*/
      aggregate_expression_list = nullptr;
};

// Extracts the resolved body expression and aggregate expression list (if any)
// for a call to a SQL-defined function.
//
// Returns `std::nullopt` if `function` is null or not SQL-defined.
// Otherwise prefers a re-resolved `TemplatedSQLFunctionCall` in
// `function_call_info` (required for `TemplatedSQLFunction`, optional for
// `SQLFunctionInterface` when re-resolved with annotated arguments) over the
// declaration body on `SQLFunctionInterface`.
absl::StatusOr<std::optional<SqlFunctionBodyInfo>> ExtractSqlFunctionBodyInfo(
    const Function* /*absl_nullable*/ function,
    const ResolvedFunctionCallInfo* /*absl_nullable*/ function_call_info);

// Overloads for resolved function call nodes.
absl::StatusOr<std::optional<SqlFunctionBodyInfo>> ExtractSqlFunctionBodyInfo(
    const ResolvedFunctionCall& call);
absl::StatusOr<std::optional<SqlFunctionBodyInfo>> ExtractSqlFunctionBodyInfo(
    const ResolvedAggregateFunctionCall& call);
absl::StatusOr<std::optional<SqlFunctionBodyInfo>> ExtractSqlFunctionBodyInfo(
    const ResolvedFunctionCallBase& call);

}  // namespace googlesql

#endif  // GOOGLESQL_COMMON_SQL_FUNCTION_UTILS_H_

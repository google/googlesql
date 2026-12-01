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

#ifndef GOOGLESQL_ANALYZER_REWRITERS_UNAGGREGATED_ROW_MEASURE_ERASER_H_
#define GOOGLESQL_ANALYZER_REWRITERS_UNAGGREGATED_ROW_MEASURE_ERASER_H_

#include <memory>

#include "googlesql/public/types/type_factory.h"
#include "googlesql/resolved_ast/resolved_node.h"
#include "absl/status/statusor.h"

namespace googlesql {

// Replaces all measure-typed `ResolvedGetRowField` expressions in `node` with
// empty struct literals (`STRUCT<>`), propagates the `STRUCT<>` type across
// all columns, expressions, and composite types referencing those measures,
// and prunes any correlated parameters that become unreferenced.
//
// Enforces via `GOOGLESQL_RET_CHECK` that none of the row-sourced measures in `node` are
// aggregated by `AGG(...)`.
//
// Input:
// - `node`: Root of the Resolved AST to rewrite. Must not be nullptr, and must
//   not contain any aggregated row-sourced measures (`AGG(...)`).
// - `type_factory`: Factory used to allocate rewritten composite types and
//   normalized annotation maps.
//
// Returns:
// - The rewritten Resolved AST with no measure-typed `ResolvedGetRowField`
//   nodes remaining, or `node` unchanged if none were present.
// - `absl::InternalError` if any row-sourced measure in `node` is aggregated
//   by `AGG(...)`.
absl::StatusOr<std::unique_ptr<const ResolvedNode>> EraseRowMeasures(
    std::unique_ptr<const ResolvedNode> node, TypeFactory& type_factory);

}  // namespace googlesql

#endif  // GOOGLESQL_ANALYZER_REWRITERS_UNAGGREGATED_ROW_MEASURE_ERASER_H_

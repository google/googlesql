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

#include "googlesql/analyzer/rewriters/measure_type_rewriter.h"

#include <memory>
#include <string>
#include <utility>

#include "googlesql/analyzer/annotation_propagator.h"
#include "googlesql/analyzer/rewriters/measure_collector.h"
#include "googlesql/analyzer/rewriters/measure_reference_rewrite_util.h"
#include "googlesql/analyzer/rewriters/measure_source_scan_rewrite_util.h"
#include "googlesql/analyzer/rewriters/measure_type_rewriter_util.h"
#include "googlesql/public/analyzer_options.h"
#include "googlesql/public/function.h"
#include "googlesql/public/options.pb.h"
#include "googlesql/public/rewriter_interface.h"
#include "googlesql/resolved_ast/column_factory.h"
#include "googlesql/resolved_ast/resolved_node.h"
#include "googlesql/resolved_ast/rewrite_utils.h"
#include "absl/status/status.h"
#include "googlesql/base/status_macros.h"
#include "absl/status/statusor.h"
#include "googlesql/base/ret_check.h"

namespace googlesql {

class MeasureTypeRewriter : public Rewriter {
 public:
  absl::StatusOr<std::unique_ptr<const ResolvedNode>> Rewrite(
      const AnalyzerOptions& options, std::unique_ptr<const ResolvedNode> input,
      Catalog& catalog, TypeFactory& type_factory,
      AnalyzerOutputProperties& output_properties) const override {
    if (!options.language().LanguageFeatureEnabled(
            FEATURE_MULTILEVEL_AGGREGATION)) {
      return absl::UnimplementedError(
          "Multi-level aggregation is needed to rewrite measures.");
    }
    if (!options.language().LanguageFeatureEnabled(FEATURE_GROUP_BY_STRUCT)) {
      return absl::UnimplementedError(
          "Grouping by STRUCT types is needed to rewrite measures.");
    }

    GOOGLESQL_RET_CHECK(options.id_string_pool() != nullptr);
    GOOGLESQL_RET_CHECK(options.column_id_sequence_number() != nullptr);
    ColumnFactory column_factory(/*max_seen_col_id=*/0,
                                 *options.id_string_pool(),
                                 *options.column_id_sequence_number());

    // Step 0: Find unsupported query shapes, and return an error if any are
    // found.
    GOOGLESQL_RETURN_IF_ERROR(HasUnsupportedQueryShape(input.get(), options.language()));

    const Function* any_value_fn = nullptr;
    GOOGLESQL_RET_CHECK_OK(catalog.FindFunction({"any_value"}, &any_value_fn,
                                      options.find_options()));
    FunctionCallBuilder function_call_builder(options, catalog, type_factory);

    // The high-level rewrite algorithm is as follows:
    //
    // Step 1: Identify the measure columns that are AGG'ed, i.e., there is an
    // AGG(m) function call. Only the AGG'ed measure columns need to be
    // rewritten.
    //
    // Step 2: Identify the measure source columns, and rewrite their source
    // scans to replace the measure source columns with their computed closures.
    // Note only AGG'ed measure columns are rewritten.
    //
    // Step 3: Rewrite the measure column references.
    //
    // For each AGG(m) function call, we replace it with its measure definition
    // expression rewritten with multi-level aggregation to do grain locking.
    // The referenced columns are replaced with the corresponding struct field
    // access to the closure struct. For example, consider a measure column
    // m := SUM(col) with closure struct column s. We rewrite AGG(m) to
    //
    // ```
    // SUM(
    //   ANY_VALUE(s.referenced_columns.col)
    //   WHERE s IS NOT NULL
    //   GROUP BY s.key_columns
    // )
    // ```
    //
    // For other measure column references, we replace them with the
    // corresponding struct closure columns to propagate the struct closure.

    MeasureCollector measure_collector(column_factory);
    AnnotationPropagator annotation_propagator(options, type_factory);

    // Step 1: Find AGG(measure) calls and mark measures as AGG'ed.
    GOOGLESQL_RETURN_IF_ERROR(MarkAggedMeasures(input.get(), measure_collector));

    // Step 2: Identify the measure source columns.
    GOOGLESQL_ASSIGN_OR_RETURN(
        std::unique_ptr<const ResolvedNode> node,
        AddClosures(measure_collector, std::move(input), type_factory,
                    column_factory, annotation_propagator));

    // All required measure information has been collected. Perform the final
    // correctness check.
    GOOGLESQL_RETURN_IF_ERROR(measure_collector.Validate());

    // Step 3: Rewrite the measure column references. Unused correlated
    // parameters (e.g., for constant measures like `m := 1`) are pruned locally
    // by `MeasureColumnRewriter` via auto-pruning.
    return RewriteMeasureColumns(std::move(node), measure_collector,
                                 any_value_fn, function_call_builder,
                                 options.language(), column_factory,
                                 type_factory, annotation_propagator);
  }

  std::string Name() const override { return "MeasureTypeRewriter"; }
};

const Rewriter* GetMeasureTypeRewriter() {
  static const Rewriter* rewriter = new MeasureTypeRewriter();
  return rewriter;
}

}  // namespace googlesql

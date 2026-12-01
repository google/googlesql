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

// Tests of analytic function code.

#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "googlesql/base/logging.h"
#include "googlesql/common/match_recognize/test_pattern_resolver.h"
#include "googlesql/base/testing/status_matchers.h"
#include "googlesql/public/analyzer_options.h"
#include "googlesql/public/functions/match_recognize/compiled_pattern.h"
#include "googlesql/public/type.h"
#include "googlesql/public/type.pb.h"
#include "googlesql/public/value.h"
#include "googlesql/reference_impl/evaluation.h"
#include "googlesql/reference_impl/function.h"
#include "googlesql/reference_impl/operator.h"
#include "googlesql/reference_impl/test_relational_op.h"
#include "googlesql/reference_impl/tuple.h"
#include "googlesql/reference_impl/tuple_comparator.h"
#include "googlesql/reference_impl/tuple_test_util.h"
#include "googlesql/reference_impl/variable_id.h"
#include "googlesql/resolved_ast/resolved_ast.h"
#include "googlesql/testing/test_value.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "absl/status/status.h"
#include "googlesql/base/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/string_view.h"
#include "absl/types/span.h"

using ::testing::_;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;

using googlesql::test_values::Array;
using googlesql::test_values::kIgnoresOrder;
using googlesql::test_values::kPreservesOrder;
using googlesql::test_values::MakeStructType;
using googlesql::test_values::Map;
using googlesql::test_values::Struct;
using googlesql::values::Bool;
using googlesql::values::Int64;
using googlesql::values::NullInt64;
using googlesql::values::NullString;
using googlesql::values::String;

namespace googlesql {
namespace {

EvaluationOptions GetScramblingEvaluationOptions() {
  EvaluationOptions options;
  options.scramble_undefined_orderings = true;
  return options;
}

EvaluationOptions GetIntermediateMemoryEvaluationOptions(int64_t total_bytes) {
  EvaluationOptions options;
  options.max_intermediate_byte_size = total_bytes;
  return options;
}

class PatternMatchingOpTest : public ::testing::Test {
 protected:
  absl::StatusOr<std::unique_ptr<PatternMatchingOp>> CreatePatternMatchingOp() {
    VariableId a("a"), b("b"), c("c");
    VariableId match_id("match_id"), row_number("row_number"),
        assigned_label("assigned_label"), is_sentinel("is_sentinel");

    // PatternMatchingOp expects the input to be sorted by the partition keys,
    // followed by the order keys.
    auto input_op =
        std::make_unique<TestRelationalOp>(input_variables_, input_tuples_,
                                           /*preserves_order=*/true);

    GOOGLESQL_ASSIGN_OR_RETURN(auto deref_a, DerefExpr::Create(a, types::Int64Type()));
    GOOGLESQL_ASSIGN_OR_RETURN(auto deref_b, DerefExpr::Create(b, types::Int64Type()));

    std::vector<std::unique_ptr<KeyArg>> partition_keys;
    partition_keys.emplace_back(
        std::make_unique<KeyArg>(a, std::move(deref_a), KeyArg::kAscending));

    std::vector<std::unique_ptr<KeyArg>> order_keys;
    order_keys.emplace_back(
        std::make_unique<KeyArg>(b, std::move(deref_b), KeyArg::kAscending));

    functions::match_recognize::TestPatternResolver pattern_resolver;

    // Intentionally choosing a pattern with a query parameter so we can test
    // code paths in PatternMatchingOp that plumb the param value to the
    // CompiledPattern library.
    GOOGLESQL_ASSIGN_OR_RETURN(
        auto resolved_pattern,
        pattern_resolver.ResolvePattern(
            "p q{@n}",
            {.parameters = QueryParametersMap{{"n", types::Int64Type()}}}));
    GOOGLESQL_ASSIGN_OR_RETURN(
        auto pattern,
        functions::match_recognize::CompiledPattern::Create(
            *resolved_pattern, functions::match_recognize::PatternOptions{}));

    std::vector<std::unique_ptr<ValueExpr>> predicates;

    LanguageOptions language_options;
    GOOGLESQL_ASSIGN_OR_RETURN(auto deref_c1, DerefExpr::Create(c, types::Int64Type()));
    std::vector<std::unique_ptr<ValueExpr>> c1_arg;
    c1_arg.push_back(std::move(deref_c1));
    GOOGLESQL_ASSIGN_OR_RETURN(
        auto c_is_null,
        BuiltinScalarFunction::CreateCall(
            FunctionKind::kIsNull, language_options, types::BoolType(),
            ConvertValueExprsToAlgebraArgs(std::move(c1_arg)),
            ResolvedFunctionCallBase::DEFAULT_ERROR_MODE));
    GOOGLESQL_ASSIGN_OR_RETURN(auto always_true, ConstExpr::Create(Bool(true)));

    predicates.emplace_back(std::move(c_is_null));
    predicates.emplace_back(std::move(always_true));

    std::vector<std::string> param_keys = {"n"};
    std::vector<std::unique_ptr<ValueExpr>> param_values;
    GOOGLESQL_ASSIGN_OR_RETURN(auto deref_n,
                     DerefExpr::Create(VariableId("n"), types::Int64Type()));
    std::vector<std::unique_ptr<ValueExpr>> n_arg;
    n_arg.push_back(std::move(deref_n));

    return PatternMatchingOp::Create(
        std::move(partition_keys), std::move(order_keys),
        /*match_result_variables=*/
        {match_id, row_number, assigned_label, is_sentinel},
        /*pattern_variable_names=*/{"p", "q"}, std::move(predicates),
        std::move(pattern), param_keys,
        /*query_parameter_values=*/std::move(n_arg), std::move(input_op));
  }

  void SetUp() override {
    params_variables_ = std::make_unique<std::vector<VariableId>>();
    params_variables_->push_back(VariableId("n"));
    params_schema_ = std::make_unique<TupleSchema>(*params_variables_);
  }

  // For readability.
  std::vector<const TupleSchema*> ParamsSchemas() {
    return {params_schema_.get()};
  }
  std::vector<const TupleData*> ParamsData() { return {&params_data_[0]}; }

  functions::match_recognize::TestPatternResolver pattern_resolver_;

  std::unique_ptr<std::vector<VariableId>> params_variables_;
  std::unique_ptr<TupleSchema> params_schema_;
  const std::vector<TupleData> params_data_ =
      CreateTestTupleDatas({{Int64(1)}});

  const std::vector<VariableId> input_variables_ = {
      VariableId("a"), VariableId("b"), VariableId("c")};
  const std::vector<TupleData> input_tuples_ =
      CreateTestTupleDatas({{Int64(0), NullInt64(), Int64(1)},
                            {Int64(0), NullInt64(), NullInt64()},
                            {Int64(0), Int64(1), Int64(1)},
                            {Int64(0), Int64(1), NullInt64()},
                            {Int64(1), Int64(1), NullInt64()},
                            {Int64(1), Int64(2), Int64(1)},
                            {Int64(1), Int64(2), Int64(2)},
                            {Int64(1), Int64(3), Int64(1)}});
};

TEST_F(PatternMatchingOpTest, CorrectlyReturnsMatches) {
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(std::unique_ptr<PatternMatchingOp> pattern_matching_op,
                       CreatePatternMatchingOp());

  GOOGLESQL_ASSERT_OK(pattern_matching_op->SetSchemasForEvaluation(ParamsSchemas()));

  std::unique_ptr<TupleSchema> output_schema =
      pattern_matching_op->CreateOutputSchema();
  EXPECT_THAT(
      output_schema->variables(),
      ElementsAre(VariableId("a"), VariableId("b"), VariableId("c"),
                  VariableId("match_id"), VariableId("row_number"),
                  VariableId("assigned_label"), VariableId("is_sentinel")));

  EvaluationContext context((EvaluationOptions()));

  // Create an iterator and test it.
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<TupleIterator> iter,
      pattern_matching_op->CreateIterator(ParamsData(),
                                          /*num_extra_slots=*/1, &context));
  EXPECT_EQ(iter->DebugString(),
            "PatternMatchingTupleIterator(TestTupleIterator)");
  EXPECT_TRUE(iter->PreservesOrder());
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(std::vector<TupleData> data,
                       ReadFromTupleIterator(iter.get()));

  const std::vector<TupleData> expected_tuples = CreateTestTupleDatas({
      // 1st match is from the 1st partition, with a sentinel row.
      {Int64(0), NullInt64(), NullInt64(), Int64(1), Int64(2), String("p"),
       Bool(false)},
      {Int64(0), Int64(1), Int64(1), Int64(1), Int64(3), String("q"),
       Bool(false)},
      // Sentinel row. Partition keys must be set, as well as `match_id` and
      // `is_sentinel`.
      {Int64(0), NullInt64(), Int64(1), Int64(1), NullInt64(), NullString(),
       Bool(true)},
      // 2nd match is from the 2nd partition, with a sentinel row
      {Int64(1), Int64(1), NullInt64(), Int64(1), Int64(1), String("p"),
       Bool(false)},
      {Int64(1), Int64(2), Int64(1), Int64(1), Int64(2), String("q"),
       Bool(false)},
      // Sentinel row. Partition keys must be set, as well as `match_id` and
      // `is_sentinel`.
      {Int64(1), Int64(1), NullInt64(), Int64(1), NullInt64(), NullString(),
       Bool(true)},
  });

  ASSERT_EQ(data.size(), expected_tuples.size());
  for (int i = 0; i < expected_tuples.size(); ++i) {
    EXPECT_EQ(Tuple(output_schema.get(), &data[i]).DebugString(),
              Tuple(output_schema.get(), &expected_tuples[i]).DebugString());
    // Check for the extra slot.
    EXPECT_EQ(data[i].num_slots(), output_schema->num_variables());
  }

  // Check that scrambling works
  EvaluationContext scramble_context(GetScramblingEvaluationOptions());
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(iter, pattern_matching_op->CreateIterator(
                                 ParamsData(),
                                 /*num_extra_slots=*/1, &scramble_context));
  EXPECT_EQ(iter->DebugString(),
            "ReorderingTupleIterator(PatternMatchingTupleIterator("
            "TestTupleIterator))");
  EXPECT_FALSE(iter->PreservesOrder());

  GOOGLESQL_ASSERT_OK_AND_ASSIGN(data, ReadFromTupleIterator(iter.get()));
  ASSERT_EQ(data.size(), expected_tuples.size());
}

TEST_F(PatternMatchingOpTest, Cancellation) {
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(std::unique_ptr<PatternMatchingOp> pattern_matching_op,
                       CreatePatternMatchingOp());

  GOOGLESQL_ASSERT_OK(pattern_matching_op->SetSchemasForEvaluation(ParamsSchemas()));

  std::unique_ptr<TupleSchema> output_schema =
      pattern_matching_op->CreateOutputSchema();
  EXPECT_THAT(
      output_schema->variables(),
      ElementsAre(VariableId("a"), VariableId("b"), VariableId("c"),
                  VariableId("match_id"), VariableId("row_number"),
                  VariableId("assigned_label"), VariableId("is_sentinel")));

  EvaluationContext context((EvaluationOptions()));
  context.ClearDeadlineAndCancellationState();

  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<TupleIterator> iter,
      pattern_matching_op->CreateIterator(ParamsData(),
                                          /*num_extra_slots=*/1, &context));

  GOOGLESQL_ASSERT_OK(context.CancelStatement());
  absl::Status status;
  std::vector<TupleData> data = ReadFromTupleIteratorFull(iter.get(), &status);
  EXPECT_TRUE(data.empty());
  EXPECT_THAT(status, StatusIs(absl::StatusCode::kCancelled, _));
}

TEST_F(PatternMatchingOpTest, ReturnsErrorIfMemorIsTooLow) {
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(std::unique_ptr<PatternMatchingOp> pattern_matching_op,
                       CreatePatternMatchingOp());

  GOOGLESQL_ASSERT_OK(pattern_matching_op->SetSchemasForEvaluation(ParamsSchemas()));

  EvaluationContext memory_context(GetIntermediateMemoryEvaluationOptions(
      /*total_bytes=*/1000));
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(std::unique_ptr<TupleIterator> memory_iter,
                       pattern_matching_op->CreateIterator(
                           ParamsData(),
                           /*num_extra_slots=*/1, &memory_context));
  EXPECT_THAT(ReadFromTupleIterator(memory_iter.get()),
              StatusIs(absl::StatusCode::kResourceExhausted,
                       HasSubstr("Out of memory")));
}

absl::StatusOr<std::unique_ptr<PatternMatchingOp>>
BuildPatternMatchingOpForDeterminism(
    std::vector<const Type*> key_types,
    std::vector<std::vector<Value>> key_rows, absl::string_view pattern_sql,
    std::vector<std::string> pattern_var_names) {
  const int num_keys = static_cast<int>(key_types.size());
  std::vector<VariableId> input_vars;
  input_vars.reserve(num_keys + 1);
  for (int i = 0; i < num_keys; ++i) {
    input_vars.emplace_back(absl::StrCat("k", i));
  }
  VariableId order_var("o");
  input_vars.push_back(order_var);

  std::vector<TupleData> tuples;
  tuples.reserve(key_rows.size());
  for (int row_idx = 0; row_idx < static_cast<int>(key_rows.size());
       ++row_idx) {
    TupleData tuple(/*num_slots=*/num_keys + 1);
    for (int i = 0; i < num_keys; ++i) {
      tuple.mutable_slot(i)->SetValue(std::move(key_rows[row_idx][i]));
    }
    // Use unique row indices as the order key so order ties never mask
    // partition-key determinism behavior.
    tuple.mutable_slot(num_keys)->SetValue(Int64(row_idx));
    tuples.push_back(std::move(tuple));
  }

  auto input_op = std::make_unique<TestRelationalOp>(
      input_vars, std::move(tuples), /*preserves_order=*/true);

  std::vector<std::unique_ptr<KeyArg>> partition_keys;
  partition_keys.reserve(num_keys);
  for (int i = 0; i < num_keys; ++i) {
    GOOGLESQL_ASSIGN_OR_RETURN(std::unique_ptr<ValueExpr> deref_key,
                     DerefExpr::Create(input_vars[i], key_types[i]));
    partition_keys.push_back(std::make_unique<KeyArg>(
        input_vars[i], std::move(deref_key), KeyArg::kAscending));
  }

  GOOGLESQL_ASSIGN_OR_RETURN(std::unique_ptr<ValueExpr> deref_order,
                   DerefExpr::Create(order_var, types::Int64Type()));
  std::vector<std::unique_ptr<KeyArg>> order_keys;
  order_keys.push_back(std::make_unique<KeyArg>(
      order_var, std::move(deref_order), KeyArg::kAscending));

  functions::match_recognize::TestPatternResolver pattern_resolver;
  GOOGLESQL_ASSIGN_OR_RETURN(const ResolvedMatchRecognizeScan* resolved_pattern,
                   pattern_resolver.ResolvePattern(pattern_sql));
  GOOGLESQL_ASSIGN_OR_RETURN(
      std::unique_ptr<const functions::match_recognize::CompiledPattern>
          compiled_pattern,
      functions::match_recognize::CompiledPattern::Create(
          *resolved_pattern, functions::match_recognize::PatternOptions{}));

  std::vector<std::unique_ptr<ValueExpr>> predicates;
  predicates.reserve(pattern_var_names.size());
  for (int i = 0; i < static_cast<int>(pattern_var_names.size()); ++i) {
    GOOGLESQL_ASSIGN_OR_RETURN(std::unique_ptr<ConstExpr> always_true,
                     ConstExpr::Create(Bool(true)));
    predicates.push_back(std::move(always_true));
  }

  GOOGLESQL_ASSIGN_OR_RETURN(
      std::unique_ptr<PatternMatchingOp> op,
      PatternMatchingOp::Create(
          std::move(partition_keys), std::move(order_keys),
          /*match_result_variables=*/
          {VariableId("match_id"), VariableId("row_number"),
           VariableId("assigned_label"), VariableId("is_sentinel")},
          std::move(pattern_var_names), std::move(predicates),
          std::move(compiled_pattern),
          /*query_parameter_keys=*/std::vector<std::string>{},
          /*query_parameter_values=*/{}, std::move(input_op)));
  GOOGLESQL_RETURN_IF_ERROR(op->SetSchemasForEvaluation(/*params_schemas=*/{}));
  return op;
}

absl::StatusOr<bool> RunPatternMatchingPartitionDeterminism(
    std::vector<const Type*> key_types,
    std::vector<std::vector<Value>> key_rows,
    absl::string_view pattern_sql = "p",
    std::vector<std::string> pattern_var_names = {"p"},
    EvaluationOptions eval_options = EvaluationOptions()) {
  GOOGLESQL_ASSIGN_OR_RETURN(std::unique_ptr<PatternMatchingOp> op,
                   BuildPatternMatchingOpForDeterminism(
                       std::move(key_types), std::move(key_rows), pattern_sql,
                       std::move(pattern_var_names)));

  EvaluationContext context(eval_options);
  GOOGLESQL_ASSIGN_OR_RETURN(
      std::unique_ptr<TupleIterator> iter,
      op->CreateIterator(/*params=*/{}, /*num_extra_slots=*/0, &context));
  GOOGLESQL_RETURN_IF_ERROR(ReadFromTupleIterator(iter.get()).status());
  return context.IsDeterministicOutput();
}

TEST(PatternMatchingOpPartitionKeyDeterminismTest, UnorderedArrayKeys) {
  const std::vector<const Type*> key_types = {types::Int64ArrayType()};

  // Empty input remains deterministic.
  EXPECT_THAT(RunPatternMatchingPartitionDeterminism(key_types, {}),
              IsOkAndHolds(true));

  // Single row with an unordered array cannot split or merge partitions.
  EXPECT_THAT(RunPatternMatchingPartitionDeterminism(
                  key_types, {{Array({Int64(1), Int64(2)}, kIgnoresOrder)}}),
              IsOkAndHolds(true));

  // Same permutation across two rows with unordered arrays (single partition)
  // must still be reported as non-deterministic because element order is
  // arbitrary.
  EXPECT_THAT(RunPatternMatchingPartitionDeterminism(
                  key_types, {{Array({Int64(1), Int64(2)}, kIgnoresOrder)},
                              {Array({Int64(1), Int64(2)}, kIgnoresOrder)}}),
              IsOkAndHolds(false));

  // Different permutations across two rows with unordered arrays (split into
  // separate partitions) must be reported as non-deterministic even when no
  // pattern matches are produced for "p q".
  EXPECT_THAT(RunPatternMatchingPartitionDeterminism(
                  key_types,
                  {{Array({Int64(1), Int64(2)}, kIgnoresOrder)},
                   {Array({Int64(2), Int64(1)}, kIgnoresOrder)}},
                  /*pattern_sql=*/"p q",
                  /*pattern_var_names=*/{"p", "q"}),
              IsOkAndHolds(false));

  // Mixed ordered and unordered arrays of the same length, in either order.
  EXPECT_THAT(RunPatternMatchingPartitionDeterminism(
                  key_types, {{Array({Int64(1), Int64(2)}, kPreservesOrder)},
                              {Array({Int64(2), Int64(1)}, kIgnoresOrder)}}),
              IsOkAndHolds(false));
  EXPECT_THAT(RunPatternMatchingPartitionDeterminism(
                  key_types, {{Array({Int64(2), Int64(1)}, kIgnoresOrder)},
                              {Array({Int64(1), Int64(2)}, kPreservesOrder)}}),
              IsOkAndHolds(false));

  // Collision across a later partition boundary (`[1]`, then `[1, 2]` vs
  // `[2, 1]`).
  EXPECT_THAT(RunPatternMatchingPartitionDeterminism(
                  key_types, {{Array({Int64(1)}, kPreservesOrder)},
                              {Array({Int64(1), Int64(2)}, kIgnoresOrder)},
                              {Array({Int64(2), Int64(1)}, kIgnoresOrder)}}),
              IsOkAndHolds(false));

  // Ordered arrays of the same length remain deterministic.
  EXPECT_THAT(RunPatternMatchingPartitionDeterminism(
                  key_types, {{Array({Int64(1), Int64(2)}, kPreservesOrder)},
                              {Array({Int64(2), Int64(1)}, kPreservesOrder)}}),
              IsOkAndHolds(true));

  // Unordered arrays with only identical elements have a unique permutation and
  // remain deterministic.
  EXPECT_THAT(RunPatternMatchingPartitionDeterminism(
                  key_types, {{Array({Int64(1), Int64(1)}, kIgnoresOrder)},
                              {Array({Int64(1), Int64(1)}, kIgnoresOrder)}}),
              IsOkAndHolds(true));

  // Distinct array lengths across a partition boundary stay deterministic.
  // Also verifies that a peeked `first_tuple_in_next_partition_` tuple is not
  // double-counted when transitioning to the next partition.
  EXPECT_THAT(
      RunPatternMatchingPartitionDeterminism(
          key_types, {{Array({Int64(1), Int64(2)}, kIgnoresOrder)},
                      {Array({Int64(1), Int64(2), Int64(3)}, kIgnoresOrder)}}),
      IsOkAndHolds(true));

  // NULL paired with a single unordered array remains deterministic.
  EXPECT_THAT(RunPatternMatchingPartitionDeterminism(
                  key_types, {{Value::Null(types::Int64ArrayType())},
                              {Array({Int64(1), Int64(2)}, kIgnoresOrder)}}),
              IsOkAndHolds(true));

  // Scrambling wrapper (`MaybeReorder`) preserves the non-determinism signal.
  EXPECT_THAT(
      RunPatternMatchingPartitionDeterminism(
          key_types,
          {{Array({Int64(1), Int64(2)}, kIgnoresOrder)},
           {Array({Int64(2), Int64(1)}, kIgnoresOrder)}},
          /*pattern_sql=*/"p",
          /*pattern_var_names=*/{"p"}, GetScramblingEvaluationOptions()),
      IsOkAndHolds(false));
}

TEST(PatternMatchingOpPartitionKeyDeterminismTest,
     NestedUnorderedArrayInStruct) {
  const StructType* struct_type = MakeStructType(
      {{"id", types::Int64Type()}, {"arr", types::Int64ArrayType()}});

  // Ordered nested arrays stay deterministic.
  EXPECT_THAT(
      RunPatternMatchingPartitionDeterminism(
          {struct_type},
          {{Struct({"id", "arr"},
                   {Int64(1), Array({Int64(1), Int64(2)}, kPreservesOrder)})},
           {Struct({"id", "arr"},
                   {Int64(1), Array({Int64(2), Int64(1)}, kPreservesOrder)})}}),
      IsOkAndHolds(true));

  // Nested unordered arrays of equal length trigger non-determinism.
  EXPECT_THAT(
      RunPatternMatchingPartitionDeterminism(
          {struct_type},
          {{Struct({"id", "arr"},
                   {Int64(1), Array({Int64(1), Int64(2)}, kIgnoresOrder)})},
           {Struct({"id", "arr"},
                   {Int64(2), Array({Int64(2), Int64(1)}, kIgnoresOrder)})}}),
      IsOkAndHolds(false));

  // Distinct nested array lengths across partitions stay deterministic.
  EXPECT_THAT(
      RunPatternMatchingPartitionDeterminism(
          {struct_type},
          {{Struct({"id", "arr"},
                   {Int64(1), Array({Int64(1), Int64(2)}, kIgnoresOrder)})},
           {Struct({"id", "arr"},
                   {Int64(2),
                    Array({Int64(1), Int64(2), Int64(3)}, kIgnoresOrder)})}}),
      IsOkAndHolds(true));
}

TEST(PatternMatchingOpPartitionKeyDeterminismTest, MultiplePartitionKeys) {
  const std::vector<const Type*> key_types = {types::Int64Type(),
                                              types::Int64ArrayType()};

  EXPECT_THAT(
      RunPatternMatchingPartitionDeterminism(
          key_types, {{Int64(1), Array({Int64(1), Int64(2)}, kIgnoresOrder)},
                      {Int64(1), Array({Int64(2), Int64(1)}, kIgnoresOrder)}}),
      IsOkAndHolds(false));

  EXPECT_THAT(
      RunPatternMatchingPartitionDeterminism(
          key_types,
          {{Int64(1), Array({Int64(1), Int64(2)}, kIgnoresOrder)},
           {Int64(2), Array({Int64(1), Int64(2), Int64(3)}, kIgnoresOrder)}}),
      IsOkAndHolds(true));
}

TEST(PatternMatchingOpPartitionKeyDeterminismTest, EmptyPartitionKeys) {
  EXPECT_THAT(RunPatternMatchingPartitionDeterminism(
                  /*key_types=*/{}, /*key_rows=*/{{}, {}}),
              IsOkAndHolds(true));
}

TEST(PatternMatchingOpPartitionKeyDeterminismTest,
     EarlyStopDetectsCollisionOnFirstPartition) {
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(std::unique_ptr<PatternMatchingOp> op,
                       BuildPatternMatchingOpForDeterminism(
                           {types::Int64ArrayType()},
                           {{Array({Int64(1), Int64(2)}, kIgnoresOrder)},
                            {Array({Int64(1), Int64(2)}, kIgnoresOrder)}},
                           /*pattern_sql=*/"p",
                           /*pattern_var_names=*/{"p"}));

  EvaluationContext context((EvaluationOptions()));
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<TupleIterator> iter,
      op->CreateIterator(/*params=*/{}, /*num_extra_slots=*/0, &context));

  // Stopping after a single output row (e.g., LIMIT 1) must still report
  // non-determinism because the entire first partition was already loaded.
  ASSERT_NE(iter->Next(), nullptr);
  GOOGLESQL_EXPECT_OK(iter->Status());
  EXPECT_FALSE(context.IsDeterministicOutput());
}

TEST(PatternMatchingOpPartitionKeyDeterminismTest,
     MapPartitionKeyReturnsError) {
  const Value map_value = Map({{Int64(1), Int64(2)}});
  const Type* map_type = map_value.type();

  // First-row path (`first_tuple_in_next_partition_ == nullptr`).
  EXPECT_THAT(RunPatternMatchingPartitionDeterminism({map_type}, {{map_value}}),
              StatusIs(absl::StatusCode::kInternal));

  // Partition-loading loop path (first row NULL, second row non-NULL MAP).
  EXPECT_THAT(RunPatternMatchingPartitionDeterminism(
                  {map_type}, {{Value::Null(map_type)}, {map_value}}),
              StatusIs(absl::StatusCode::kInternal));
}

TEST(PatternMatchingOpPartitionKeyDeterminismTest,
     SortOpBeforePatternMatchingOp) {
  // Mirrors Algebrizer::AlgebrizeMatchRecognizeScan: a SortOp precedes
  // PatternMatchingOp and must preserve the kIgnoresOrder tag on array
  // partition keys.
  VariableId k("k"), o("o");
  std::vector<TupleData> tuples = CreateTestTupleDatas(
      {{Array({Int64(2), Int64(1)}, kIgnoresOrder), Int64(1)},
       {Array({Int64(1), Int64(2)}, kIgnoresOrder), Int64(2)}});
  auto input_op = std::make_unique<TestRelationalOp>(
      std::vector<VariableId>{k, o}, std::move(tuples),
      /*preserves_order=*/true);

  GOOGLESQL_ASSERT_OK_AND_ASSIGN(std::unique_ptr<ValueExpr> sort_deref_k,
                       DerefExpr::Create(k, types::Int64ArrayType()));
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(std::unique_ptr<ValueExpr> sort_deref_o,
                       DerefExpr::Create(o, types::Int64Type()));
  std::vector<std::unique_ptr<KeyArg>> sort_keys;
  sort_keys.push_back(
      std::make_unique<KeyArg>(k, std::move(sort_deref_k), KeyArg::kAscending));
  sort_keys.push_back(
      std::make_unique<KeyArg>(o, std::move(sort_deref_o), KeyArg::kAscending));

  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<SortOp> sort_op,
      SortOp::Create(std::move(sort_keys), /*values=*/{},
                     /*limit=*/nullptr, /*offset=*/nullptr, std::move(input_op),
                     /*is_order_preserving=*/true,
                     /*is_stable_sort=*/false));

  GOOGLESQL_ASSERT_OK_AND_ASSIGN(std::unique_ptr<ValueExpr> part_deref_k,
                       DerefExpr::Create(k, types::Int64ArrayType()));
  std::vector<std::unique_ptr<KeyArg>> partition_keys;
  partition_keys.push_back(
      std::make_unique<KeyArg>(k, std::move(part_deref_k), KeyArg::kAscending));

  GOOGLESQL_ASSERT_OK_AND_ASSIGN(std::unique_ptr<ValueExpr> order_deref_o,
                       DerefExpr::Create(o, types::Int64Type()));
  std::vector<std::unique_ptr<KeyArg>> order_keys;
  order_keys.push_back(std::make_unique<KeyArg>(o, std::move(order_deref_o),
                                                KeyArg::kAscending));

  functions::match_recognize::TestPatternResolver pattern_resolver;
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(const ResolvedMatchRecognizeScan* resolved_pattern,
                       pattern_resolver.ResolvePattern("p"));
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<const functions::match_recognize::CompiledPattern>
          compiled_pattern,
      functions::match_recognize::CompiledPattern::Create(
          *resolved_pattern, functions::match_recognize::PatternOptions{}));

  GOOGLESQL_ASSERT_OK_AND_ASSIGN(std::unique_ptr<ConstExpr> always_true,
                       ConstExpr::Create(Bool(true)));
  std::vector<std::unique_ptr<ValueExpr>> predicates;
  predicates.push_back(std::move(always_true));

  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<PatternMatchingOp> pattern_matching_op,
      PatternMatchingOp::Create(
          std::move(partition_keys), std::move(order_keys),
          /*match_result_variables=*/
          {VariableId("match_id"), VariableId("row_number"),
           VariableId("assigned_label"), VariableId("is_sentinel")},
          /*pattern_variable_names=*/{"p"}, std::move(predicates),
          std::move(compiled_pattern),
          /*query_parameter_keys=*/std::vector<std::string>{},
          /*query_parameter_values=*/{}, std::move(sort_op)));
  GOOGLESQL_ASSERT_OK(
      pattern_matching_op->SetSchemasForEvaluation(/*params_schemas=*/{}));

  EvaluationContext context((EvaluationOptions()));
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(std::unique_ptr<TupleIterator> iter,
                       pattern_matching_op->CreateIterator(
                           /*params=*/{}, /*num_extra_slots=*/0, &context));
  GOOGLESQL_ASSERT_OK(ReadFromTupleIterator(iter.get()));
  EXPECT_FALSE(context.IsDeterministicOutput());
}

}  // namespace
}  // namespace googlesql

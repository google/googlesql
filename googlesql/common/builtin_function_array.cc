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

#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "googlesql/common/builtin_function_internal.h"
#include "googlesql/proto/anon_output_with_report.pb.h"
#include "googlesql/public/analyzer_options.h"
#include "googlesql/public/builtin_function.pb.h"
#include "googlesql/public/builtin_function_options.h"
#include "googlesql/public/catalog.h"
#include "googlesql/public/function.h"
#include "googlesql/public/function.pb.h"
#include "googlesql/public/function_signature.h"
#include "googlesql/public/functions/array_zip_mode.pb.h"
#include "googlesql/public/functions/differential_privacy.pb.h"
#include "googlesql/public/language_options.h"
#include "googlesql/public/options.pb.h"
#include "googlesql/public/types/annotation.h"
#include "googlesql/public/types/enum_type.h"
#include "googlesql/public/types/struct_type.h"
#include "googlesql/public/types/type.h"
#include "googlesql/public/types/type_factory.h"
#include "googlesql/public/value.h"
#include "googlesql/resolved_ast/resolved_ast.h"
#include "absl/container/flat_hash_map.h"
#include "absl/container/flat_hash_set.h"
#include "absl/functional/bind_front.h"
#include "absl/status/status.h"
#include "googlesql/base/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/string_view.h"
#include "absl/types/span.h"
#include "googlesql/base/ret_check.h"

namespace googlesql {

// Returns true if `arg` can match an enum argument of `enum_type` during
// ARRAY_SORT signature matching.
//
// ARRAY_SORT has two 2-argument signatures, one taking SORT_ORDER and one
// taking NULL_ORDER, so string literals, untyped NULLs, and untyped or
// non-enum query parameters cannot be disambiguated by type alone:
// - If `arg` already has `enum_type` (any expression, column, CAST, named
//   constant, or typed query parameter), it matches.
// - If `arg` is a string literal, it must name a valid enum value. Case and
//   surrounding whitespace are ignored here, because the literal coercion that
//   follows is exact and produces a "Did you mean '...'?" error for wrong case
//   or whitespace.
// - Untyped NULL and untyped/undeclared query parameters are allowed only when
//   `allow_untyped` is true (the 3-argument signature, where the argument
//   types are unambiguous).
// - All other arguments (including STRING/INT64 query parameters, integer
//   literals, non-literal STRINGs, and unrelated types) return false.
static bool IsValidEnumArgument(const InputArgumentType& arg,
                                const EnumType* enum_type, bool allow_untyped) {
  if (arg.is_untyped_null() || arg.is_untyped_query_parameter()) {
    return allow_untyped;
  }
  if (arg.type() == nullptr) {
    return false;
  }
  if (arg.type()->IsEnum()) {
    return arg.type()->Equivalent(enum_type);
  }
  if (arg.is_literal() && arg.type()->IsString()) {
    if (arg.literal_value() == nullptr || arg.literal_value()->is_null()) {
      return false;
    }
    std::string val =
        absl::AsciiStrToUpper(arg.literal_value()->string_value());
    absl::StripAsciiWhitespace(&val);
    int number = 0;
    return enum_type->FindNumber(val, &number);
  }
  return false;
}

// Signature constraint for the ARRAY_SORT signatures with a sort order
// argument, optionally followed by a null order argument. Returns an empty
// string if the enum arguments are valid, and an error message otherwise.
static std::string CheckArraySortWithSortOrderArguments(
    const EnumType* sort_order_type, const EnumType* null_order_type,
    const FunctionSignature& matched_signature,
    const std::vector<InputArgumentType>& arguments) {
  const bool allow_untyped = matched_signature.context_id() ==
                             FN_ARRAY_SORT_WITH_SORT_ORDER_AND_NULL_ORDER;
  if (arguments.size() > 1 &&
      !IsValidEnumArgument(arguments[1], sort_order_type, allow_untyped)) {
    return "Argument 2 to ARRAY_SORT must be a valid SORT_ORDER ('ASC' or "
           "'DESC')";
  }
  if (arguments.size() > 2 &&
      !IsValidEnumArgument(arguments[2], null_order_type, allow_untyped)) {
    return "Argument 3 to ARRAY_SORT must be a valid NULL_ORDER ('NULLS_FIRST' "
           "or 'NULLS_LAST')";
  }
  return "";
}

// Signature constraint for the ARRAY_SORT signature with only a null order
// argument. Returns an empty string if the argument is valid, and an error
// message otherwise.
static std::string CheckArraySortWithNullOrderArguments(
    const EnumType* null_order_type, const FunctionSignature& matched_signature,
    const std::vector<InputArgumentType>& arguments) {
  if (arguments.size() > 1 &&
      !IsValidEnumArgument(arguments[1], null_order_type,
                           /*allow_untyped=*/false)) {
    return "Argument 2 to ARRAY_SORT must be a valid NULL_ORDER ('NULLS_FIRST' "
           "or 'NULLS_LAST')";
  }
  return "";
}

// Create a `FunctionSignatureOptions` that configures a SQL definition that
// will be inlined by `REWRITE_BUILTIN_FUNCTION_INLINER`.
static FunctionSignatureOptions SetDefinitionForInliningWithGroups(
    absl::string_view sql, bool enabled = true,
    std::vector<std::string> allowed_function_groups = {}) {
  auto rewrite_options = FunctionSignatureRewriteOptions()
                             .set_enabled(enabled)
                             .set_rewriter(REWRITE_BUILTIN_FUNCTION_INLINER)
                             .set_sql(sql);
  if (!allowed_function_groups.empty()) {
    rewrite_options.set_allowed_function_groups(
        std::move(allowed_function_groups));
  }
  return FunctionSignatureOptions().set_rewrite_options(
      std::move(rewrite_options));
}

static bool IsRewriteEnabled(FunctionSignatureId id,
                             const GoogleSQLBuiltinFunctionOptions& options,
                             bool default_value = true) {
  auto found_override = options.rewrite_enabled.find(id);
  return found_override != options.rewrite_enabled.end()
             ? found_override->second
             : default_value;
}

void GetArrayMiscFunctions(TypeFactory* type_factory,
                           const GoogleSQLBuiltinFunctionOptions& options,
                           NameToFunctionMap* functions) {
  const Type* bool_type = type_factory->get_bool();
  const Type* int64_type = type_factory->get_int64();
  const Type* uint64_type = type_factory->get_uint64();
  const Type* numeric_type = type_factory->get_numeric();
  const Type* bignumeric_type = type_factory->get_bignumeric();
  const Type* double_type = type_factory->get_double();
  const Type* date_type = type_factory->get_date();
  const Type* timestamp_type = type_factory->get_timestamp();
  const Type* datepart_type = types::DatePartEnumType();

  const Type* string_type = type_factory->get_string();
  const Type* bytes_type = type_factory->get_bytes();
  const Type* array_string_type = types::StringArrayType();
  const Type* array_bytes_type = types::BytesArrayType();
  const Type* int64_array_type = types::Int64ArrayType();
  const Type* uint64_array_type = types::Uint64ArrayType();
  const Type* numeric_array_type = types::NumericArrayType();
  const Type* bignumeric_array_type = types::BigNumericArrayType();
  const Type* double_array_type = types::DoubleArrayType();
  const Type* date_array_type = types::DateArrayType();
  const Type* timestamp_array_type = types::TimestampArrayType();

  const Function::Mode SCALAR = Function::SCALAR;

  const FunctionArgumentType::ArgumentCardinality OPTIONAL =
      FunctionArgumentType::OPTIONAL;
  const FunctionArgumentType::ArgumentCardinality REPEATED =
      FunctionArgumentType::REPEATED;

  // ARRAY_LENGTH(expr1): returns the length of the array
  InsertSimpleFunction(
      functions, options, "array_length", SCALAR,
      {{int64_type, {ARG_KIND_EXPR_ARRAY_ANY_1}, FN_ARRAY_LENGTH}});

  // This function is only used during internal resolution and will never
  // appear in a resolved AST. Instead a ResolvedFlatten node will be
  // generated.
  // TODO: Flatten function disallows collations on input arrays.
  // This constraint is temporary and we will supported collated arrays for
  // Flatten later.
  InsertFunction(
      functions, options, "flatten", SCALAR,
      {{ARG_KIND_EXPR_ARRAY_ANY_1,
        {{ARG_KIND_EXPR_ARRAY_ANY_1},
         {int64_type,
          FunctionArgumentTypeOptions(FunctionArgumentType::OPTIONAL)
              .set_default(Value::NullInt64())
              .set_must_be_analysis_constant()
              .set_argument_name("depth", kNamedOnly)}},
        FN_FLATTEN,
        FunctionSignatureOptions()
            .set_rejects_collation(true)
            .AddRequiredLanguageFeature(FEATURE_UNNEST_AND_FLATTEN_ARRAYS)}});

  // Usage: [...], ARRAY[...], ARRAY<T>[...]
  // * Array elements would be the list of expressions enclosed within [].
  // * T (if mentioned) would define the array element type. Otherwise the
  //   common supertype among all the elements would define the element type.
  // * All element types when not equal should implicitly coerce to the defined
  //   element type.
  InsertFunction(
      functions, options, "$make_array", SCALAR,
      {{{ARG_KIND_EXPR_ARRAY_ANY_1,
         FunctionArgumentTypeOptions().set_uses_array_element_for_collation()},
        {{ARG_KIND_EXPR_ANY_1, REPEATED}},
        FN_MAKE_ARRAY}},
      FunctionOptions()
          .set_supports_safe_error_mode(false)
          .set_sql_name("array[...]")
          .set_get_sql_callback(&MakeArrayFunctionSQL));

  // ARRAY_CONCAT(repeated array): returns the concatenation of the input
  // arrays.
  InsertSimpleFunction(
      functions, options, "array_concat", SCALAR,
      {{ARG_KIND_EXPR_ARRAY_ANY_1,
        {ARG_KIND_EXPR_ARRAY_ANY_1, {ARG_KIND_EXPR_ARRAY_ANY_1, REPEATED}},
        FN_ARRAY_CONCAT}},
      FunctionOptions().set_pre_resolution_argument_constraint(
          &CheckArrayConcatArguments));

  // ARRAY_TO_STRING: returns concatentation of elements of the input array.
  InsertFunction(
      functions, options, "array_to_string", SCALAR,
      {{string_type,
        {{array_string_type,
          FunctionArgumentTypeOptions().set_uses_array_element_for_collation()},
         string_type,
         {string_type, OPTIONAL}},
        FN_ARRAY_TO_STRING},
       {bytes_type,
        {array_bytes_type, bytes_type, {bytes_type, OPTIONAL}},
        FN_ARRAY_TO_BYTES}});

  // ARRAY_REVERSE: returns the input array with its elements in reverse order.
  InsertSimpleFunction(functions, options, "array_reverse", SCALAR,
                       {{ARG_KIND_EXPR_ARRAY_ANY_1,
                         {ARG_KIND_EXPR_ARRAY_ANY_1},
                         FN_ARRAY_REVERSE}});

  // ARRAY_IS_DISTINCT: returns true if the array has no duplicate entries.
  InsertSimpleFunction(
      functions, options, "array_is_distinct", SCALAR,
      {{bool_type, {ARG_KIND_EXPR_ARRAY_ANY_1}, FN_ARRAY_IS_DISTINCT}},
      FunctionOptions().set_pre_resolution_argument_constraint(
          &CheckArrayIsDistinctArguments));

  // ARRAY_DISTINCT: returns an array with distinct entries.
  constexpr absl::string_view kArrayDistinctSql = R"sql(
    IF(
      input_array IS NULL,
      NULL,
      ARRAY(
        SELECT first_element
        FROM
          (
            SELECT ARRAY_AGG(element ORDER BY idx)[0] AS first_element, MIN(idx) AS min_idx
            FROM UNNEST(input_array) AS element WITH OFFSET idx
            GROUP BY element
          )
        ORDER BY min_idx
      ))
  )sql";
  InsertFunction(
      functions, options, "array_distinct", SCALAR,
      {{FunctionArgumentType(ARG_KIND_EXPR_ARRAY_ANY_1,
                             FunctionArgumentTypeOptions()
                                 .set_uses_array_element_for_collation()),
        {FunctionArgumentType(
            ARG_KIND_EXPR_ARRAY_ANY_1,
            FunctionArgumentTypeOptions()
                .set_uses_array_element_for_collation()
                .set_array_element_must_support_grouping()
                .set_argument_name("input_array", kPositionalOnly))},
        FN_ARRAY_DISTINCT,
        SetDefinitionForInlining(kArrayDistinctSql)
            .set_uses_operation_collation()
            .AddRequiredLanguageFeature(FEATURE_ARRAY_DISTINCT)}},
      FunctionOptions()
          .set_pre_resolution_argument_constraint(&CheckArrayDistinctArguments)
          .AddRequiredLanguageFeature(FEATURE_ARRAY_DISTINCT));

  FunctionSignatureOptions has_numeric_type_argument;
  has_numeric_type_argument.set_constraints(&CheckHasNumericTypeArgument);
  FunctionSignatureOptions has_bignumeric_type_argument;
  has_bignumeric_type_argument.set_constraints(&CheckHasBigNumericTypeArgument);

  // Usage: generate_array(begin_range, end_range, [step]).
  // Returns an array spanning the range [begin_range, end_range] with a step
  // size of 'step', or 1 if unspecified.
  // - If begin_range is greater than end_range and 'step' is positive, returns
  //   an empty array.
  // - If begin_range is greater than end_range and 'step' is negative, returns
  //   an array spanning [end_range, begin_range] with a step size of -'step'.
  // - If 'step' is 0 or +/-inf, raises an error.
  // - If any input is nan, raises an error.
  // - If any input is null, returns a null array.
  // Implementations may enforce a limit on the number of elements in an array.
  // In the reference implementation, for instance, the limit is 16000.
  InsertFunction(
      functions, options, "generate_array", SCALAR,
      {{int64_array_type,
        {int64_type, int64_type, {int64_type, OPTIONAL}},
        FN_GENERATE_ARRAY_INT64},
       {uint64_array_type,
        {uint64_type, uint64_type, {uint64_type, OPTIONAL}},
        FN_GENERATE_ARRAY_UINT64},
       {numeric_array_type,
        {numeric_type, numeric_type, {numeric_type, OPTIONAL}},
        FN_GENERATE_ARRAY_NUMERIC,
        has_numeric_type_argument},
       {bignumeric_array_type,
        {bignumeric_type, bignumeric_type, {bignumeric_type, OPTIONAL}},
        FN_GENERATE_ARRAY_BIGNUMERIC,
        has_bignumeric_type_argument},
       {double_array_type,
        {double_type, double_type, {double_type, OPTIONAL}},
        FN_GENERATE_ARRAY_DOUBLE}});
  InsertSimpleFunction(
      functions, options, "generate_date_array", SCALAR,
      {{date_array_type,
        {date_type,
         date_type,
         {int64_type, OPTIONAL},
         {datepart_type, OPTIONAL}},
        FN_GENERATE_DATE_ARRAY}},
      FunctionOptions()
          .set_no_matching_signature_callback(
              &NoMatchingSignatureForGenerateDateOrTimestampArrayFunction)
          .set_pre_resolution_argument_constraint(
              &CheckGenerateDateArrayArguments)
          .set_get_sql_callback(absl::bind_front(
              &GenerateDateTimestampArrayFunctionSQL, "GENERATE_DATE_ARRAY")));
  InsertSimpleFunction(
      functions, options, "generate_timestamp_array", SCALAR,
      {{timestamp_array_type,
        {timestamp_type, timestamp_type, int64_type, datepart_type},
        FN_GENERATE_TIMESTAMP_ARRAY}},
      FunctionOptions()
          .set_no_matching_signature_callback(
              &NoMatchingSignatureForGenerateDateOrTimestampArrayFunction)
          .set_pre_resolution_argument_constraint(
              &CheckGenerateTimestampArrayArguments)
          .set_get_sql_callback(
              absl::bind_front(&GenerateDateTimestampArrayFunctionSQL,
                               "GENERATE_TIMESTAMP_ARRAY")));

  FunctionArgumentType array_input_for_collation(
      ARG_KIND_EXPR_ARRAY_ANY_1,
      FunctionArgumentTypeOptions()
          .set_uses_array_element_for_collation()
          .set_argument_name("input_array", kPositionalOnly));
  constexpr absl::string_view kArrayFirstSql = R"sql(
      CASE
        WHEN input_array IS NULL THEN NULL
        WHEN ARRAY_LENGTH(input_array) = 0
          THEN
              ERROR(
                'ARRAY_FIRST cannot get the first element of an empty array')
        ELSE input_array[OFFSET(0)]
        END
    )sql";
  InsertFunction(functions, options, "array_first", SCALAR,
                 {{ARG_KIND_EXPR_ANY_1,
                   {array_input_for_collation},
                   FN_ARRAY_FIRST,
                   SetDefinitionForInlining(kArrayFirstSql)}});

  constexpr absl::string_view kArrayLastSql = R"sql(
      CASE
        WHEN input_array IS NULL THEN NULL
        WHEN ARRAY_LENGTH(input_array) = 0
          THEN
            ERROR('ARRAY_LAST cannot get the last element of an empty array')
        ELSE input_array[ORDINAL(ARRAY_LENGTH(input_array))]
      END
    )sql";
  InsertFunction(functions, options, "array_last", SCALAR,
                 /*signatures=*/
                 {{ARG_KIND_EXPR_ANY_1,
                   {array_input_for_collation},
                   FN_ARRAY_LAST,
                   SetDefinitionForInlining(kArrayLastSql)}});
}

static FunctionSignatureOnHeap UnaryArrayFuncConcreteSig(
    const Type* output_type, const Type* input_type, FunctionSignatureId id,
    absl::string_view sql,
    std::vector<std::string> allowed_function_groups = {}) {
  FunctionArgumentType input_arg{
      input_type, FunctionArgumentTypeOptions().set_argument_name(
                      "input_array", kPositionalOnly)};
  return FunctionSignatureOnHeap(
      output_type, {input_arg}, id,
      SetDefinitionForInliningWithGroups(sql, /*enabled=*/true,
                                         std::move(allowed_function_groups)));
}

static FunctionSignatureOnHeap ArraySumSig(const Type* output_type,
                                           const Type* input_type,
                                           FunctionSignatureId id) {
  constexpr absl::string_view kArraySumSql = R"sql(
      IF(
        input_array IS NULL,
        NULL,
        (SELECT SUM(e) FROM UNNEST(input_array) AS e))
    )sql";
  return UnaryArrayFuncConcreteSig(output_type, input_type, id, kArraySumSql);
}

static FunctionSignatureOnHeap ArrayAvgSig(const Type* output_type,
                                           const Type* input_type,
                                           FunctionSignatureId id) {
  constexpr absl::string_view kArrayAvgSql = R"sql(
      IF(
        input_array IS NULL,
        NULL,
        (SELECT AVG(e) FROM UNNEST(input_array) AS e))
    )sql";
  return UnaryArrayFuncConcreteSig(output_type, input_type, id, kArrayAvgSql);
}

void GetArrayAggregationFunctions(
    TypeFactory* type_factory, const GoogleSQLBuiltinFunctionOptions& options,
    NameToFunctionMap* functions) {
  const Type* int64_type = type_factory->get_int64();
  const Type* uint64_type = type_factory->get_uint64();
  const Type* numeric_type = type_factory->get_numeric();
  const Type* bignumeric_type = type_factory->get_bignumeric();
  const Type* double_type = type_factory->get_double();
  const Type* float_type = type_factory->get_float();
  const Type* interval_type = types::IntervalType();

  const Type* int32_array_type = types::Int32ArrayType();
  const Type* int64_array_type = types::Int64ArrayType();
  const Type* uint32_array_type = types::Uint32ArrayType();
  const Type* uint64_array_type = types::Uint64ArrayType();
  const Type* numeric_array_type = types::NumericArrayType();
  const Type* bignumeric_array_type = types::BigNumericArrayType();
  const Type* float_array_type = types::FloatArrayType();
  const Type* double_array_type = types::DoubleArrayType();
  const Type* interval_array_type = types::IntervalArrayType();

  const Function::Mode SCALAR = Function::SCALAR;

  if (options.language_options.LanguageFeatureEnabled(
          FEATURE_ARRAY_AGGREGATION_FUNCTIONS)
  ) {
    // ARRAY_SUM follows the same input and output types mapping rule defined
    // for SUM, which implicitly coerced the following types:
    //   INT32 -> INT64, UINT32 -> UINT64, and FLOAT -> DOUBLE
    // Note that there are no defined rules for ARRAY<T1> type to be implicitly
    // coerced to ARRAY<T2>. For example:
    //   ARRAY<INT32> -> ARRAY<INT64>
    //   ARRAY<UINT32> -> ARRAY<UINT64>
    //   ARRAY<FLOAT> -> ARRAY<DOUBLE>
    // So concrete typed signatures are required to fill the gap for the above
    // mapping.
    InsertFunction(
        functions, options, "array_sum", SCALAR,
        {ArraySumSig(int64_type, int32_array_type, FN_ARRAY_SUM_INT32),
         ArraySumSig(uint64_type, uint32_array_type, FN_ARRAY_SUM_UINT32),
         ArraySumSig(double_type, float_array_type, FN_ARRAY_SUM_FLOAT),
         ArraySumSig(int64_type, int64_array_type, FN_ARRAY_SUM_INT64),
         ArraySumSig(uint64_type, uint64_array_type, FN_ARRAY_SUM_UINT64),
         ArraySumSig(double_type, double_array_type, FN_ARRAY_SUM_DOUBLE),
         ArraySumSig(numeric_type, numeric_array_type, FN_ARRAY_SUM_NUMERIC),
         ArraySumSig(bignumeric_type, bignumeric_array_type,
                     FN_ARRAY_SUM_BIGNUMERIC),
         ArraySumSig(interval_type, interval_array_type,
                     FN_ARRAY_SUM_INTERVAL)});
    InsertFunction(
        functions, options, "array_avg", SCALAR,
        {ArrayAvgSig(double_type, int32_array_type, FN_ARRAY_AVG_INT32),
         ArrayAvgSig(double_type, int64_array_type, FN_ARRAY_AVG_INT64),
         ArrayAvgSig(double_type, uint32_array_type, FN_ARRAY_AVG_UINT32),
         ArrayAvgSig(double_type, uint64_array_type, FN_ARRAY_AVG_UINT64),
         ArrayAvgSig(double_type, float_array_type, FN_ARRAY_AVG_FLOAT),
         ArrayAvgSig(double_type, double_array_type, FN_ARRAY_AVG_DOUBLE),
         ArrayAvgSig(numeric_type, numeric_array_type, FN_ARRAY_AVG_NUMERIC),
         ArrayAvgSig(bignumeric_type, bignumeric_array_type,
                     FN_ARRAY_AVG_BIGNUMERIC),
         ArrayAvgSig(interval_type, interval_array_type,
                     FN_ARRAY_AVG_INTERVAL)});
  }

  if (!options.language_options.LanguageFeatureEnabled(
          FEATURE_DISABLE_ARRAY_MIN_AND_MAX)) {
    FunctionArgumentType array_min_max_arg(
        ARG_KIND_EXPR_ARRAY_ANY_1,
        FunctionArgumentTypeOptions()
            .set_uses_array_element_for_collation()
            .set_array_element_must_support_ordering()
            .set_argument_name("input_array", kPositionalOnly));

    constexpr absl::string_view kArrayMinSql = R"sql(
        IF(
          input_array IS NULL,
          NULL,
          (
            SELECT e
            FROM UNNEST(input_array) AS e WITH OFFSET AS idx
            WHERE e IS NOT NULL
            ORDER BY e ASC, idx ASC LIMIT 1
          ))
      )sql";
    InsertFunction(functions, options, "array_min", SCALAR,
                   {{ARG_KIND_EXPR_ANY_1,
                     {array_min_max_arg},
                     FN_ARRAY_MIN,
                     SetDefinitionForInlining(kArrayMinSql)
                         .set_uses_operation_collation()}});

    constexpr absl::string_view kArrayMaxFPSql = R"sql(
        IF(
          input_array IS NULL,
          NULL,
          (
            SELECT e
            FROM UNNEST(input_array) AS e WITH OFFSET AS idx
            WHERE e IS NOT NULL
            ORDER BY IS_NAN(e) DESC, e DESC, idx ASC LIMIT 1
          ))
      )sql";

    constexpr absl::string_view kArrayMaxSql = R"sql(
        IF(
          input_array IS NULL,
          NULL,
          (
            SELECT e
            FROM UNNEST(input_array) AS e WITH OFFSET AS idx
            WHERE e IS NOT NULL
            ORDER BY e DESC, idx ASC LIMIT 1
          ))
      )sql";

    InsertFunction(
        functions, options, "array_max", SCALAR,
         {UnaryArrayFuncConcreteSig(float_type, float_array_type,
                                    FN_ARRAY_MAX_FLOAT, kArrayMaxFPSql),
          UnaryArrayFuncConcreteSig(double_type, double_array_type,
                                    FN_ARRAY_MAX_DOUBLE, kArrayMaxFPSql),
         {ARG_KIND_EXPR_ANY_1,
          {array_min_max_arg},
          FN_ARRAY_MAX,
          SetDefinitionForInlining(kArrayMaxSql)
              .set_uses_operation_collation()}});
  }
}

void GetArraySlicingFunctions(TypeFactory* type_factory,
                              const GoogleSQLBuiltinFunctionOptions& options,
                              NameToFunctionMap* functions) {
  FunctionArgumentType array_to_slice_arg(
      ARG_KIND_EXPR_ARRAY_ANY_1,
      FunctionArgumentTypeOptions().set_argument_name("array_to_slice",
                                                      kPositionalOnly));
  FunctionArgumentType start_offset_arg(
      type_factory->get_int64(),
      FunctionArgumentTypeOptions().set_argument_name("start_offset",
                                                      kPositionalOnly));
  FunctionArgumentType end_offset_arg(
      type_factory->get_int64(),
      FunctionArgumentTypeOptions().set_argument_name("end_offset",
                                                      kPositionalOnly));

  constexpr absl::string_view kArraySliceSql = R"sql(
      CASE
        WHEN
          array_to_slice IS NULL
          OR start_offset IS NULL
          OR end_offset IS NULL
          THEN NULL
        WHEN ARRAY_LENGTH(array_to_slice) = 0
          THEN []
        ELSE
          WITH(
            start_offset AS
              IF(
                start_offset < 0,
                start_offset + ARRAY_LENGTH(array_to_slice),
                start_offset),
            end_offset AS
              IF(
                end_offset < 0,
                end_offset + ARRAY_LENGTH(array_to_slice),
                end_offset),
            ARRAY(
              SELECT e
              FROM UNNEST(array_to_slice) AS e WITH OFFSET idx
              WHERE idx BETWEEN start_offset AND end_offset
              ORDER BY idx
            ))
        END
    )sql";
  InsertFunction(functions, options, "array_slice", Function::SCALAR,
                 {{ARG_KIND_EXPR_ARRAY_ANY_1,
                   {array_to_slice_arg, start_offset_arg, end_offset_arg},
                   FN_ARRAY_SLICE,
                   SetDefinitionForInlining(kArraySliceSql)}});

  FunctionArgumentType input_array_arg(
      ARG_KIND_EXPR_ARRAY_ANY_1,
      FunctionArgumentTypeOptions().set_argument_name("input_array",
                                                      kPositionalOnly));
  FunctionArgumentType n_arg(
      type_factory->get_int64(),
      FunctionArgumentTypeOptions().set_argument_name("n", kPositionalOnly));

  constexpr absl::string_view kArrayFirstNSql = R"sql(
      CASE
        WHEN input_array IS NULL OR n IS NULL
          THEN NULL
        WHEN n < 0
          THEN
            ERROR("The n argument to ARRAY_FIRST_N must not be negative.")
        ELSE
          ARRAY(
            SELECT e
            FROM UNNEST(input_array) AS e WITH OFFSET
            WHERE offset < n
            ORDER BY offset
          )
      END
    )sql";
  InsertFunction(functions, options, "array_first_n", Function::SCALAR,
                 {{ARG_KIND_EXPR_ARRAY_ANY_1,
                   {input_array_arg, n_arg},
                   FN_ARRAY_FIRST_N,
                   SetDefinitionForInlining(kArrayFirstNSql, true)
                       .AddRequiredLanguageFeature(FEATURE_FIRST_AND_LAST_N)}});

  constexpr absl::string_view kArrayLastNSql = R"sql(
      CASE
        WHEN input_array IS NULL OR n IS NULL
          THEN NULL
        WHEN n < 0
          THEN ERROR("The n argument to ARRAY_LAST_N must not be negative.")
        ELSE
          WITH (
            start_offset AS ARRAY_LENGTH(input_array) - n,
            ARRAY(
              SELECT e
              FROM UNNEST(input_array) AS e WITH OFFSET
              WHERE offset >= start_offset
              ORDER BY offset
            )
          )
      END
    )sql";
  InsertFunction(functions, options, "array_last_n", Function::SCALAR,
                 {{ARG_KIND_EXPR_ARRAY_ANY_1,
                   {input_array_arg, n_arg},
                   FN_ARRAY_LAST_N,
                   SetDefinitionForInlining(kArrayLastNSql, true)
                       .AddRequiredLanguageFeature(FEATURE_FIRST_AND_LAST_N)}});

  constexpr absl::string_view kArrayRemoveFirstNSql = R"sql(
      CASE
        WHEN input_array IS NULL OR n IS NULL
          THEN NULL
        WHEN n < 0
          THEN ERROR(
            "The n argument to ARRAY_REMOVE_FIRST_N must not be negative.")
        ELSE
          ARRAY(
            SELECT e
            FROM UNNEST(input_array) AS e WITH OFFSET
            WHERE offset >= n
            ORDER BY offset
          )
      END
    )sql";
  InsertFunction(functions, options, "array_remove_first_n", Function::SCALAR,
                 {{ARG_KIND_EXPR_ARRAY_ANY_1,
                   {input_array_arg, n_arg},
                   FN_ARRAY_REMOVE_FIRST_N,
                   SetDefinitionForInlining(kArrayRemoveFirstNSql, true)
                       .AddRequiredLanguageFeature(FEATURE_FIRST_AND_LAST_N)}});

  constexpr absl::string_view kArrayRemoveLastNSql = R"sql(
      CASE
        WHEN input_array IS NULL OR n IS NULL
          THEN NULL
        WHEN n < 0
          THEN ERROR(
            "The n argument to ARRAY_REMOVE_LAST_N must not be negative.")
        ELSE
          WITH (
            end_offset AS ARRAY_LENGTH(input_array) - n,
            ARRAY(
              SELECT e
              FROM UNNEST(input_array) AS e WITH OFFSET
              WHERE offset < end_offset
              ORDER BY offset
            )
          )
      END
    )sql";
  InsertFunction(functions, options, "array_remove_last_n", Function::SCALAR,
                 {{ARG_KIND_EXPR_ARRAY_ANY_1,
                   {input_array_arg, n_arg},
                   FN_ARRAY_REMOVE_LAST_N,
                   SetDefinitionForInlining(kArrayRemoveLastNSql, true)
                       .AddRequiredLanguageFeature(FEATURE_FIRST_AND_LAST_N)}});
}

absl::Status GetArrayFindFunctions(
    TypeFactory* type_factory, const GoogleSQLBuiltinFunctionOptions& options,
    NameToFunctionMap* functions, NameToTypeMap* types) {
  const Type* array_find_mode_type = types::ArrayFindModeEnumType();

  // TODO: implement the behavior below for all lambda signatures
  // in the ARRAY_FIND family.
  // If there is collation attached to ARG_KIND_EXPR_ARRAY_ANY_1, the
  // collation is always attached to lambda argument ARG_KIND_EXPR_ANY_1
  // and used during the resolution of the body of the lambda function.

  FunctionArgumentType input_array_arg(
      ARG_KIND_EXPR_ARRAY_ANY_1,
      FunctionArgumentTypeOptions()
          .set_array_element_must_support_equality()
          .set_uses_array_element_for_collation()
          .set_argument_name("input_array", kPositionalOnly));
  FunctionArgumentType input_array_arg_for_lambda_sig(
      ARG_KIND_EXPR_ARRAY_ANY_1,
      FunctionArgumentTypeOptions()
          .set_uses_array_element_for_collation()
          .set_argument_name("input_array", kPositionalOnly));
  FunctionArgumentType target_element_arg(
      ARG_KIND_EXPR_ANY_1,
      FunctionArgumentTypeOptions()
          .set_must_support_equality()
          .set_argument_name("target_element", kPositionalOnly));
  // The default value for optional enum argument is "FIRST".
  FunctionArgumentType find_mode_arg(
      array_find_mode_type,
      FunctionArgumentTypeOptions(FunctionArgumentType::OPTIONAL)
          .set_default(Value::Enum(array_find_mode_type->AsEnum(), 1))
          .set_argument_name("find_mode", kPositionalOnly));
  FunctionArgumentType lambda_arg = FunctionArgumentType::Lambda(
      {ARG_KIND_EXPR_ANY_1}, type_factory->get_bool(),
      FunctionArgumentTypeOptions().set_argument_name("condition",
                                                      kPositionalOnly));

  constexpr absl::string_view kArrayOffsetSql = R"sql(
      IF(
        input_array IS NULL OR target_element IS NULL OR find_mode IS NULL,
        NULL,
        CASE find_mode
          WHEN 'FIRST'
            THEN (
              SELECT offset
              FROM UNNEST(input_array) AS e WITH OFFSET
              WHERE e = target_element
              ORDER BY offset LIMIT 1
            )
          WHEN 'LAST'
            THEN (
              SELECT offset
              FROM UNNEST(input_array) AS e WITH OFFSET
              WHERE e = target_element
              ORDER BY offset DESC LIMIT 1
            )
          ELSE
            ERROR(
              CONCAT(
                'ARRAY_FIND_MODE ',
                CAST(find_mode AS STRING),
                ' in ARRAY_OFFSET is unsupported.'))
          END)
    )sql";
  constexpr absl::string_view kArrayOffsetLambdaSql = R"sql(
      IF(
        input_array IS NULL OR find_mode IS NULL,
        NULL,
        CASE find_mode
          WHEN 'FIRST'
            THEN (
              SELECT offset
              FROM UNNEST(input_array) AS e WITH OFFSET
              WHERE condition(e)
              ORDER BY offset LIMIT 1
            )
          WHEN 'LAST'
            THEN (
              SELECT offset
              FROM UNNEST(input_array) AS e WITH OFFSET
              WHERE condition(e)
              ORDER BY offset DESC LIMIT 1
            )
          ELSE
            ERROR(
              CONCAT(
                'ARRAY_FIND_MODE ',
                CAST(find_mode AS STRING),
                ' in ARRAY_OFFSET is unsupported.'))
          END)
    )sql";
  GOOGLESQL_RETURN_IF_ERROR(InsertFunctionAndTypes(
      functions, types, options, "array_offset", Function::SCALAR,
      {{type_factory->get_int64(),
        {input_array_arg, target_element_arg, find_mode_arg},
        FN_ARRAY_OFFSET,
        SetDefinitionForInlining(kArrayOffsetSql)
            .set_uses_operation_collation()},
       {type_factory->get_int64(),
        {input_array_arg_for_lambda_sig, lambda_arg, find_mode_arg},
        FN_ARRAY_OFFSET_LAMBDA,
        SetDefinitionForInlining(kArrayOffsetLambdaSql)
            .set_uses_operation_collation()}},
      FunctionOptions()
          .AddRequiredLanguageFeature(FEATURE_ARRAY_FIND_FUNCTIONS)
          .set_supports_safe_error_mode(
              options.language_options.LanguageFeatureEnabled(
                  FEATURE_SAFE_FUNCTION_CALL_WITH_LAMBDA_ARGS)),
      /*types_to_insert=*/{array_find_mode_type}));

  constexpr absl::string_view kArrayOffsetsSql = R"sql(
      IF(input_array IS NULL OR target_element IS NULL,
        NULL,
        ARRAY(
          SELECT offset
          FROM UNNEST(input_array) AS e WITH OFFSET
          WHERE e = target_element
          ORDER BY offset
        ))
    )sql";
  constexpr absl::string_view kArrayOffsetsLambdaSql = R"sql(
      IF(input_array IS NULL,
        NULL,
        ARRAY(
          SELECT offset
          FROM UNNEST(input_array) AS e WITH OFFSET
          WHERE condition(e)
          ORDER BY offset
        ))
    )sql";
  InsertFunction(functions, options, "array_offsets", Function::SCALAR,
                 {{types::Int64ArrayType(),
                   {input_array_arg, target_element_arg},
                   FN_ARRAY_OFFSETS,
                   SetDefinitionForInlining(kArrayOffsetsSql)
                       .set_uses_operation_collation()},
                  {types::Int64ArrayType(),
                   {input_array_arg_for_lambda_sig, lambda_arg},
                   FN_ARRAY_OFFSETS_LAMBDA,
                   SetDefinitionForInlining(kArrayOffsetsLambdaSql)
                       .set_uses_operation_collation()}},
                 FunctionOptions()
                     .AddRequiredLanguageFeature(FEATURE_ARRAY_FIND_FUNCTIONS)
                     .set_supports_safe_error_mode(
                         options.language_options.LanguageFeatureEnabled(
                             FEATURE_SAFE_FUNCTION_CALL_WITH_LAMBDA_ARGS)));

  constexpr absl::string_view kArrayFindSql = R"sql(
      IF(
        input_array IS NULL OR target_element IS NULL OR find_mode IS NULL,
        NULL,
        CASE find_mode
          WHEN 'FIRST'
            THEN (
              SELECT e
              FROM UNNEST(input_array) AS e WITH OFFSET
              WHERE e = target_element
              ORDER BY offset LIMIT 1
            )
          WHEN 'LAST'
            THEN (
              SELECT e
              FROM UNNEST(input_array) AS e WITH OFFSET
              WHERE e = target_element
              ORDER BY offset DESC LIMIT 1
            )
          ELSE
            ERROR(
              CONCAT(
                'ARRAY_FIND_MODE ',
                CAST(find_mode AS STRING),
                ' ARRAY_FIND_MODE in ARRAY_FIND is unsupported.'))
          END)
    )sql";
  constexpr absl::string_view kArrayFindLambdaSql = R"sql(
      IF(
        input_array IS NULL OR find_mode IS NULL,
        NULL,
        CASE find_mode
          WHEN 'FIRST'
            THEN (
              SELECT e
              FROM UNNEST(input_array) AS e WITH OFFSET
              WHERE condition(e)
              ORDER BY offset LIMIT 1
            )
          WHEN 'LAST'
            THEN (
              SELECT e
              FROM UNNEST(input_array) AS e WITH OFFSET
              WHERE condition(e)
              ORDER BY offset DESC LIMIT 1
            )
          ELSE
            ERROR(
              CONCAT(
                'ARRAY_FIND_MODE ',
                CAST(find_mode AS STRING),
                ' ARRAY_FIND_MODE in ARRAY_FIND is unsupported.'))
          END)
    )sql";
  GOOGLESQL_RETURN_IF_ERROR(InsertFunctionAndTypes(
      functions, types, options, "array_find", Function::SCALAR,
      {{ARG_KIND_EXPR_ANY_1,
        {input_array_arg, target_element_arg, find_mode_arg},
        FN_ARRAY_FIND,
        SetDefinitionForInlining(kArrayFindSql).set_uses_operation_collation()},
       {ARG_KIND_EXPR_ANY_1,
        {input_array_arg_for_lambda_sig, lambda_arg, find_mode_arg},
        FN_ARRAY_FIND_LAMBDA,
        SetDefinitionForInlining(kArrayFindLambdaSql)
            .set_uses_operation_collation()}},
      FunctionOptions()
          .AddRequiredLanguageFeature(FEATURE_ARRAY_FIND_FUNCTIONS)
          .set_supports_safe_error_mode(
              options.language_options.LanguageFeatureEnabled(
                  FEATURE_SAFE_FUNCTION_CALL_WITH_LAMBDA_ARGS)),
      /*types_to_insert=*/{array_find_mode_type}));

  constexpr absl::string_view kArrayFindAllSql = R"sql(
      IF(input_array IS NULL OR target_element IS NULL,
        NULL,
        ARRAY(
          SELECT e
          FROM UNNEST(input_array) AS e WITH OFFSET
          WHERE e = target_element
          ORDER BY offset
        ))
    )sql";
  constexpr absl::string_view kArrayFindAllLambdaSql = R"sql(
      IF(input_array IS NULL,
        NULL,
        ARRAY(
          SELECT e
          FROM UNNEST(input_array) AS e WITH OFFSET
          WHERE condition(e)
          ORDER BY offset
        ))
    )sql";
  InsertFunction(
      functions, options, "array_find_all", Function::SCALAR,
      {{{ARG_KIND_EXPR_ARRAY_ANY_1,
         FunctionArgumentTypeOptions().set_uses_array_element_for_collation()},
        {input_array_arg, target_element_arg},
        FN_ARRAY_FIND_ALL,
        SetDefinitionForInlining(kArrayFindAllSql)
            .set_uses_operation_collation()},
       {{ARG_KIND_EXPR_ARRAY_ANY_1,
         FunctionArgumentTypeOptions().set_uses_array_element_for_collation()},
        {input_array_arg_for_lambda_sig, lambda_arg},
        FN_ARRAY_FIND_ALL_LAMBDA,
        SetDefinitionForInlining(kArrayFindAllLambdaSql)
            .set_uses_operation_collation()}},
      FunctionOptions()
          .AddRequiredLanguageFeature(FEATURE_ARRAY_FIND_FUNCTIONS)
          .set_supports_safe_error_mode(
              options.language_options.LanguageFeatureEnabled(
                  FEATURE_SAFE_FUNCTION_CALL_WITH_LAMBDA_ARGS)));

  return absl::OkStatus();
}

void GetArrayFilteringFunctions(TypeFactory* type_factory,
                                const GoogleSQLBuiltinFunctionOptions& options,
                                NameToFunctionMap* functions) {
  FunctionArgumentType input_array_arg(
      ARG_KIND_EXPR_ARRAY_ANY_1,
      FunctionArgumentTypeOptions().set_argument_name("array_to_filter",
                                                      kPositionalOnly));
  FunctionArgumentType output_array(ARG_KIND_EXPR_ARRAY_ANY_1);
  FunctionArgumentType filter_function_arg = FunctionArgumentType::Lambda(
      {ARG_KIND_EXPR_ANY_1}, type_factory->get_bool(),
      FunctionArgumentTypeOptions().set_argument_name("condition",
                                                      kPositionalOnly));
  FunctionArgumentType filter_function_arg_with_offset =
      FunctionArgumentType::Lambda(
          {ARG_KIND_EXPR_ANY_1, type_factory->get_int64()},
          type_factory->get_bool(),
          FunctionArgumentTypeOptions().set_argument_name("condition",
                                                          kPositionalOnly));

  // TODO: implement the behavior below
  // If there is collation attached to ARG_KIND_EXPR_ARRAY_ANY_1, the
  // collation is always attached to lambda argument ARG_KIND_EXPR_ANY_1
  // and used during the resolution of the body of the lambda function.

  constexpr absl::string_view kArrayFilterSql = R"sql(
      IF (array_to_filter IS NULL,
          NULL,
          ARRAY(
            SELECT element
            FROM UNNEST(array_to_filter) AS element WITH OFFSET off
            WHERE condition(element)
            ORDER BY off
          )
        )
      )sql";

  constexpr absl::string_view kArrayFilterSqlWithOffset = R"sql(
      IF (array_to_filter IS NULL,
          NULL,
          ARRAY(
            SELECT element
            FROM UNNEST(array_to_filter) AS element WITH OFFSET off
            WHERE condition(element, off)
            ORDER BY off
          )
        )
      )sql";

  InsertFunction(
      functions, options, "array_filter", Function::SCALAR,
      {{output_array,
        {input_array_arg, filter_function_arg},
        FN_ARRAY_FILTER,
        SetDefinitionForInlining(kArrayFilterSql,
                                 IsRewriteEnabled(FN_ARRAY_FILTER, options))},
       {output_array,
        {input_array_arg, filter_function_arg_with_offset},
        FN_ARRAY_FILTER_WITH_INDEX,
        SetDefinitionForInlining(
            kArrayFilterSqlWithOffset,
            IsRewriteEnabled(FN_ARRAY_FILTER_WITH_INDEX, options))}},
      FunctionOptions().set_supports_safe_error_mode(
          options.language_options.LanguageFeatureEnabled(
              FEATURE_SAFE_FUNCTION_CALL_WITH_LAMBDA_ARGS)));
}

void GetArrayTransformFunctions(TypeFactory* type_factory,
                                const GoogleSQLBuiltinFunctionOptions& options,
                                NameToFunctionMap* functions) {
  FunctionArgumentType input_array_arg(
      ARG_KIND_EXPR_ARRAY_ANY_1,
      FunctionArgumentTypeOptions()
          .set_argument_name("array_to_transform", kPositionalOnly)
          .set_argument_collation_mode(FunctionEnums::AFFECTS_NONE));
  FunctionArgumentType output_array(
      ARG_KIND_EXPR_ARRAY_ANY_2,
      FunctionArgumentTypeOptions().set_uses_array_element_for_collation());
  FunctionArgumentType transform_function_arg = FunctionArgumentType::Lambda(
      {ARG_KIND_EXPR_ANY_1}, ARG_KIND_EXPR_ANY_2,
      FunctionArgumentTypeOptions().set_argument_name("transformation",
                                                      kPositionalOnly));
  FunctionArgumentType transform_function_arg_with_offset =
      FunctionArgumentType::Lambda(
          {ARG_KIND_EXPR_ANY_1, type_factory->get_int64()}, ARG_KIND_EXPR_ANY_2,
          FunctionArgumentTypeOptions().set_argument_name("transformation",
                                                          kPositionalOnly));

  constexpr absl::string_view kArrayTransformSql = R"sql(
      IF (array_to_transform IS NULL,
          NULL,
          ARRAY(
            SELECT transformation(element)
            FROM UNNEST(array_to_transform) AS element WITH OFFSET off
            ORDER BY off
          )
      )
      )sql";

  constexpr absl::string_view kArrayTransformWithIndexSql = R"sql(
      IF (array_to_transform IS NULL,
          NULL,
          ARRAY(
            SELECT transformation(element, off)
            FROM UNNEST(array_to_transform) AS element WITH OFFSET off
            ORDER BY off
          )
      )
      )sql";

  // The collation propagation on the signature:
  // (
  //   ARRAY_TYPE_ANY_1,
  //   Lambda(TYPE_ANY_1 [, int64]) -> TYPE_ANY_2)
  // ) -> ARRAY_TYPE_ANY_2
  //
  // 1) on the first argument, setting collation_mode to AFFECTS_NONE so that
  // the collation on the ARRAY_TYPE_ANY_1 doesn't directly propagate to the
  // return type.
  // TODO: implement the behavior in 2)
  // 2) the lambda resolution is not affected by the collation_mode setting. If
  // there is collation attached to ARG_KIND_EXPR_ARRAY_ANY_1, the
  // collation is always attached to lambda argument ARG_KIND_EXPR_ANY_1
  // and used during the resolution of the body of the lambda function. 3) the
  // collation of return type ARRAY_TYPE_ANY_2 is decided by lambda return type
  // TYPE_ANY_2.
  InsertFunction(
      functions, options, "array_transform", Function::SCALAR,
      {{output_array,
        {input_array_arg, transform_function_arg},
        FN_ARRAY_TRANSFORM,
        SetDefinitionForInlining(
            kArrayTransformSql, IsRewriteEnabled(FN_ARRAY_TRANSFORM, options))},
       {output_array,
        {input_array_arg, transform_function_arg_with_offset},
        FN_ARRAY_TRANSFORM_WITH_INDEX,
        SetDefinitionForInlining(
            kArrayTransformWithIndexSql,
            IsRewriteEnabled(FN_ARRAY_TRANSFORM_WITH_INDEX, options))}},
      FunctionOptions().set_supports_safe_error_mode(
          options.language_options.LanguageFeatureEnabled(
              FEATURE_SAFE_FUNCTION_CALL_WITH_LAMBDA_ARGS)));
}

void GetArrayReduceFunctions(TypeFactory* type_factory,
                             const GoogleSQLBuiltinFunctionOptions& options,
                             NameToFunctionMap* functions) {
  constexpr absl::string_view kArrayToReduceArgName = "array_to_reduce";
  constexpr absl::string_view kInitialValueArgName = "initial_value";
  constexpr absl::string_view kReducerArgName = "reducer";
  constexpr absl::string_view kFinisherArgName = "finisher";
  constexpr absl::string_view kIgnoreNullsArgName = "ignore_nulls";

  FunctionArgumentType ignore_nulls_arg(
      type_factory->get_bool(),
      FunctionArgumentTypeOptions(FunctionArgumentType::OPTIONAL)
          .set_default(Value::Bool(false))
          .set_argument_name(kIgnoreNullsArgName, kNamedOnly));

  std::vector<FunctionSignatureOnHeap> signatures;

  // Case 1: With initial_value, without finisher.
  // Output type: ANY_2 (accumulator type).
  // ARRAY_REDUCE(
  //   array: ARRAY<T1>,
  //   init: T2,
  //   reducer: (T2, T1 [, INT64]) -> T2
  //   [, ignore_nulls: BOOL])
  // -> T2
  {
    FunctionArgumentType input_array_arg(
        ARG_KIND_EXPR_ARRAY_ANY_1,
        FunctionArgumentTypeOptions().set_argument_name(kArrayToReduceArgName,
                                                        kPositionalOnly));
    FunctionArgumentType initial_value_arg(
        ARG_KIND_EXPR_ANY_2, FunctionArgumentTypeOptions().set_argument_name(
                                 kInitialValueArgName, kPositionalOnly));
    FunctionArgumentType output(ARG_KIND_EXPR_ANY_2,
                                FunctionArgumentTypeOptions());

    FunctionArgumentType reduce_function_arg = FunctionArgumentType::Lambda(
        {ARG_KIND_EXPR_ANY_2, ARG_KIND_EXPR_ANY_1}, ARG_KIND_EXPR_ANY_2,
        FunctionArgumentTypeOptions().set_argument_name(kReducerArgName,
                                                        kPositionalOnly));
    FunctionArgumentType reduce_function_arg_with_offset =
        FunctionArgumentType::Lambda(
            {ARG_KIND_EXPR_ANY_2, ARG_KIND_EXPR_ANY_1,
             type_factory->get_int64()},
            ARG_KIND_EXPR_ANY_2,
            FunctionArgumentTypeOptions().set_argument_name(kReducerArgName,
                                                            kPositionalOnly));

    signatures.push_back({output,
                          {input_array_arg, initial_value_arg,
                           reduce_function_arg, ignore_nulls_arg},
                          FN_ARRAY_REDUCE});
    signatures.push_back({output,
                          {input_array_arg, initial_value_arg,
                           reduce_function_arg_with_offset, ignore_nulls_arg},
                          FN_ARRAY_REDUCE_WITH_INDEX});
  }

  // Case 2: With initial_value, with finisher.
  // Output type: ANY_3 (finisher return type).
  // ARRAY_REDUCE(
  //   array: ARRAY<T1>,
  //   init: T2,
  //   reducer: (T2, T1 [, INT64]) -> T2,
  //   finisher: (T2) -> T3
  //   [, ignore_nulls: BOOL])
  // -> T3
  {
    FunctionArgumentType input_array_arg(
        ARG_KIND_EXPR_ARRAY_ANY_1,
        FunctionArgumentTypeOptions().set_argument_name(kArrayToReduceArgName,
                                                        kPositionalOnly));
    FunctionArgumentType initial_value_arg(
        ARG_KIND_EXPR_ANY_2, FunctionArgumentTypeOptions().set_argument_name(
                                 kInitialValueArgName, kPositionalOnly));
    FunctionArgumentType finisher_output(ARG_KIND_EXPR_ANY_3,
                                         FunctionArgumentTypeOptions());

    FunctionArgumentType reduce_function_arg = FunctionArgumentType::Lambda(
        {ARG_KIND_EXPR_ANY_2, ARG_KIND_EXPR_ANY_1}, ARG_KIND_EXPR_ANY_2,
        FunctionArgumentTypeOptions().set_argument_name(kReducerArgName,
                                                        kPositionalOnly));
    FunctionArgumentType reduce_function_arg_with_offset =
        FunctionArgumentType::Lambda(
            {ARG_KIND_EXPR_ANY_2, ARG_KIND_EXPR_ANY_1,
             type_factory->get_int64()},
            ARG_KIND_EXPR_ANY_2,
            FunctionArgumentTypeOptions().set_argument_name(kReducerArgName,
                                                            kPositionalOnly));

    FunctionArgumentType finisher_function_arg = FunctionArgumentType::Lambda(
        {ARG_KIND_EXPR_ANY_2}, ARG_KIND_EXPR_ANY_3,
        FunctionArgumentTypeOptions().set_argument_name(kFinisherArgName,
                                                        kPositionalOnly));

    signatures.push_back(
        {finisher_output,
         {input_array_arg, initial_value_arg, reduce_function_arg,
          finisher_function_arg, ignore_nulls_arg},
         FN_ARRAY_REDUCE_WITH_FINISHER});
    signatures.push_back(
        {finisher_output,
         {input_array_arg, initial_value_arg, reduce_function_arg_with_offset,
          finisher_function_arg, ignore_nulls_arg},
         FN_ARRAY_REDUCE_WITH_INDEX_AND_FINISHER});
  }

  // Case 3: Without initial_value, without finisher.
  // Output type: ANY_1 (array element type).
  // ARRAY_REDUCE(
  //   array: ARRAY<T1>,
  //   reducer: (T1, T1 [, INT64]) -> T1
  //   [, ignore_nulls: BOOL])
  // -> T1
  {
    FunctionArgumentType input_array_arg(
        ARG_KIND_EXPR_ARRAY_ANY_1,
        FunctionArgumentTypeOptions().set_argument_name(kArrayToReduceArgName,
                                                        kPositionalOnly));
    FunctionArgumentType output_without_initial_value(
        ARG_KIND_EXPR_ANY_1, FunctionArgumentTypeOptions());

    FunctionArgumentType reduce_function_arg_without_initial_value =
        FunctionArgumentType::Lambda(
            {ARG_KIND_EXPR_ANY_1, ARG_KIND_EXPR_ANY_1}, ARG_KIND_EXPR_ANY_1,
            FunctionArgumentTypeOptions().set_argument_name(kReducerArgName,
                                                            kPositionalOnly));
    FunctionArgumentType reduce_function_arg_with_offset_without_initial_value =
        FunctionArgumentType::Lambda(
            {ARG_KIND_EXPR_ANY_1, ARG_KIND_EXPR_ANY_1,
             type_factory->get_int64()},
            ARG_KIND_EXPR_ANY_1,
            FunctionArgumentTypeOptions().set_argument_name(kReducerArgName,
                                                            kPositionalOnly));

    signatures.push_back(
        {output_without_initial_value,
         {input_array_arg, reduce_function_arg_without_initial_value,
          ignore_nulls_arg},
         FN_ARRAY_REDUCE_WITHOUT_INITIAL_VALUE});
    signatures.push_back(
        {output_without_initial_value,
         {input_array_arg,
          reduce_function_arg_with_offset_without_initial_value,
          ignore_nulls_arg},
         FN_ARRAY_REDUCE_WITHOUT_INITIAL_VALUE_WITH_INDEX});
  }

  // Case 4: Without initial_value, with finisher.
  // Output type: ANY_2 (finisher return type).
  // ARRAY_REDUCE(
  //   array: ARRAY<T1>,
  //   reducer: (T1, T1 [, INT64]) -> T1,
  //   finisher: (T1) -> T2
  //   [, ignore_nulls: BOOL])
  // -> T2
  {
    FunctionArgumentType input_array_arg(
        ARG_KIND_EXPR_ARRAY_ANY_1,
        FunctionArgumentTypeOptions().set_argument_name(kArrayToReduceArgName,
                                                        kPositionalOnly));
    FunctionArgumentType finisher_output_without_initial_value(
        ARG_KIND_EXPR_ANY_2, FunctionArgumentTypeOptions());

    FunctionArgumentType reduce_function_arg_without_initial_value =
        FunctionArgumentType::Lambda(
            {ARG_KIND_EXPR_ANY_1, ARG_KIND_EXPR_ANY_1}, ARG_KIND_EXPR_ANY_1,
            FunctionArgumentTypeOptions().set_argument_name(kReducerArgName,
                                                            kPositionalOnly));
    FunctionArgumentType reduce_function_arg_with_offset_without_initial_value =
        FunctionArgumentType::Lambda(
            {ARG_KIND_EXPR_ANY_1, ARG_KIND_EXPR_ANY_1,
             type_factory->get_int64()},
            ARG_KIND_EXPR_ANY_1,
            FunctionArgumentTypeOptions().set_argument_name(kReducerArgName,
                                                            kPositionalOnly));

    FunctionArgumentType finisher_function_arg_without_initial_value =
        FunctionArgumentType::Lambda(
            {ARG_KIND_EXPR_ANY_1}, ARG_KIND_EXPR_ANY_2,
            FunctionArgumentTypeOptions().set_argument_name(kFinisherArgName,
                                                            kPositionalOnly));

    signatures.push_back(
        {finisher_output_without_initial_value,
         {input_array_arg, reduce_function_arg_without_initial_value,
          finisher_function_arg_without_initial_value, ignore_nulls_arg},
         FN_ARRAY_REDUCE_WITHOUT_INITIAL_VALUE_WITH_FINISHER});
    signatures.push_back(
        {finisher_output_without_initial_value,
         {input_array_arg,
          reduce_function_arg_with_offset_without_initial_value,
          finisher_function_arg_without_initial_value, ignore_nulls_arg},
         FN_ARRAY_REDUCE_WITHOUT_INITIAL_VALUE_WITH_INDEX_AND_FINISHER});
  }

  InsertFunction(functions, options, "array_reduce", Function::SCALAR,
                 signatures,
                 FunctionOptions()
                     .AddRequiredLanguageFeature(FEATURE_ARRAY_REDUCE)
                     .set_supports_safe_error_mode(
                         options.language_options.LanguageFeatureEnabled(
                             FEATURE_SAFE_FUNCTION_CALL_WITH_LAMBDA_ARGS)));
}

void GetArrayIncludesFunctions(TypeFactory* type_factory,
                               const GoogleSQLBuiltinFunctionOptions& options,
                               NameToFunctionMap* functions) {
  const Type* bool_type = type_factory->get_bool();
  FunctionArgumentType array_to_search_arg(
      ARG_KIND_EXPR_ARRAY_ANY_1,
      FunctionArgumentTypeOptions()
          .set_array_element_must_support_equality()
          .set_uses_array_element_for_collation(true)
          .set_argument_name("array_to_search", kPositionalOnly));
  FunctionArgumentType array_to_search_arg_2(
      ARG_KIND_EXPR_ARRAY_ANY_1,
      FunctionArgumentTypeOptions().set_argument_name("array_to_search",
                                                      kPositionalOnly));
  FunctionArgumentType search_value_arg(
      ARG_KIND_EXPR_ANY_1, FunctionArgumentTypeOptions().set_argument_name(
                               "search_value", kPositionalOnly));
  FunctionArgumentType search_values_arg(
      ARG_KIND_EXPR_ARRAY_ANY_1,
      FunctionArgumentTypeOptions()
          .set_array_element_must_support_equality()
          .set_uses_array_element_for_collation(true)
          .set_argument_name("search_values", kPositionalOnly));
  FunctionArgumentType array_include_lambda_arg = FunctionArgumentType::Lambda(
      {ARG_KIND_EXPR_ANY_1}, type_factory->get_bool(),
      FunctionArgumentTypeOptions().set_argument_name("condition",
                                                      kPositionalOnly));

  constexpr absl::string_view kArrayIncludesSql = R"sql(
      IF (array_to_search IS NULL OR search_value is NULL,
      NULL,
      EXISTS(SELECT 1
              FROM UNNEST(array_to_search) AS element
              WHERE element = search_value)
      )
      )sql";

  constexpr absl::string_view kArrayIncludesLambdaSql = R"sql(
      IF (array_to_search IS NULL,
          NULL,
          EXISTS(SELECT 1
                  FROM UNNEST(array_to_search) AS element
                  WHERE condition(element)
          )
      )
      )sql";

  constexpr absl::string_view kArrayIncludesAnySql = R"sql(
      IF (array_to_search IS NULL OR search_values is NULL,
          NULL,
          EXISTS(SELECT 1
                  FROM UNNEST(array_to_search) AS element
                  WHERE element IN UNNEST(search_values)
          )
      )
      )sql";

  constexpr absl::string_view kArrayIncludesAllSql = R"sql(
      IF (array_to_search IS NULL OR search_values is NULL, NULL,
          IF (ARRAY_LENGTH(search_values) = 0,
              TRUE,
              (SELECT LOGICAL_AND(IFNULL(element IN UNNEST(array_to_search), FALSE))
                FROM UNNEST(search_values) AS element)))
      )sql";

  // TODO: implement the behavior below
  // If there is collation attached to ARG_KIND_EXPR_ARRAY_ANY_1, the
  // collation is always attached to lambda argument ARG_KIND_EXPR_ANY_1
  // and used during the resolution of the body of the lambda function.
  InsertFunction(
      functions, options, "array_includes", Function::SCALAR,
      {{bool_type,
        {array_to_search_arg, search_value_arg},
        FN_ARRAY_INCLUDES,
        SetDefinitionForInlining(kArrayIncludesSql,
                                 IsRewriteEnabled(FN_ARRAY_INCLUDES, options))
            .set_uses_operation_collation(true)},
       {bool_type,
        {array_to_search_arg_2, array_include_lambda_arg},
        FN_ARRAY_INCLUDES_LAMBDA,
        SetDefinitionForInlining(
            kArrayIncludesLambdaSql,
            IsRewriteEnabled(FN_ARRAY_INCLUDES_LAMBDA, options))}},
      FunctionOptions().set_supports_safe_error_mode(
          options.language_options.LanguageFeatureEnabled(
              FEATURE_SAFE_FUNCTION_CALL_WITH_LAMBDA_ARGS)));

  InsertFunction(functions, options, "array_includes_any", Function::SCALAR,
                 {{bool_type,
                   {array_to_search_arg, search_values_arg},
                   FN_ARRAY_INCLUDES_ANY,
                   SetDefinitionForInlining(
                       kArrayIncludesAnySql,
                       IsRewriteEnabled(FN_ARRAY_INCLUDES_ANY, options))
                       .set_uses_operation_collation(true)}},
                 FunctionOptions().set_supports_safe_error_mode(
                     options.language_options.LanguageFeatureEnabled(
                         FEATURE_SAFE_FUNCTION_CALL_WITH_LAMBDA_ARGS)));

  InsertFunction(functions, options, "array_includes_all", Function::SCALAR,
                 {{bool_type,
                   {array_to_search_arg, search_values_arg},
                   FN_ARRAY_INCLUDES_ALL,
                   SetDefinitionForInlining(
                       kArrayIncludesAllSql,
                       IsRewriteEnabled(FN_ARRAY_INCLUDES_ALL, options))
                       .set_uses_operation_collation(true)}},
                 FunctionOptions().set_supports_safe_error_mode(
                     options.language_options.LanguageFeatureEnabled(
                         FEATURE_SAFE_FUNCTION_CALL_WITH_LAMBDA_ARGS)));
}

// Adds the ARRAY_SORT function, which requires FEATURE_ARRAY_SORT. It has four
// signatures:
// - FN_ARRAY_SORT: ARRAY_SORT(array_expression [AS alias] [ORDER BY ...])
// - FN_ARRAY_SORT_WITH_SORT_ORDER: ARRAY_SORT(array_expression, sort_order)
// - FN_ARRAY_SORT_WITH_NULL_ORDER: ARRAY_SORT(array_expression, null_order)
// - FN_ARRAY_SORT_WITH_SORT_ORDER_AND_NULL_ORDER:
//   ARRAY_SORT(array_expression, sort_order, null_order)
// The ORDER BY clause is a modifier of the call, not an argument, so the ORDER
// BY form also matches FN_ARRAY_SORT. The resolver then turns it into a
// ResolvedArraySortExpr (see Resolver::ResolveArraySortWithOrderBy()).
absl::Status GetArraySortFunctions(
    TypeFactory* type_factory, const GoogleSQLBuiltinFunctionOptions& options,
    NameToFunctionMap* functions) {
  GOOGLESQL_ASSIGN_OR_RETURN(const EnumType* sort_order_type, types::SortOrderEnumType());
  GOOGLESQL_ASSIGN_OR_RETURN(const EnumType* null_order_type, types::NullOrderEnumType());

  FunctionArgumentType output_array_arg(
      ARG_KIND_EXPR_ARRAY_ANY_1,
      FunctionArgumentTypeOptions().set_uses_array_element_for_collation());
  FunctionArgumentType input_array_with_ordering_arg(
      ARG_KIND_EXPR_ARRAY_ANY_1,
      FunctionArgumentTypeOptions()
          .set_uses_array_element_for_collation()
          .set_array_element_must_support_ordering()
          .set_argument_name("input_array", kPositionalOnly));

  // Any expression of type SORT_ORDER or NULL_ORDER is accepted (including
  // columns, query parameters, CASTs, and conditional expressions), as well as
  // string literals naming valid enum values. The signature constraints below
  // disambiguate the two 2-argument signatures and reject non-enum literals
  // such as integers.
  FunctionArgumentType sort_order_arg(
      sort_order_type, FunctionArgumentTypeOptions().set_argument_name(
                           "sort_order", kPositionalOnly));
  FunctionArgumentType null_order_arg(
      null_order_type, FunctionArgumentTypeOptions().set_argument_name(
                           "null_order", kPositionalOnly));

  InsertFunction(
      functions, options, "array_sort", Function::SCALAR,
      {// Unlike the input array of the other signatures, this argument:
       // - Is ARGUMENT_ALIASED, so that the ORDER BY form can name the array
       //   element with `AS alias`. Without ORDER BY, the resolver rejects an
       //   explicit alias and moves the argument to `argument_list`.
       // - Doesn't require an element type that supports ordering, because the
       //   ORDER BY form sorts by the ORDER BY expressions instead. Without
       //   ORDER BY, the resolver checks the element type.
       {output_array_arg,
        {FunctionArgumentType(
            ARG_KIND_EXPR_ARRAY_ANY_1,
            FunctionArgumentTypeOptions()
                .set_uses_array_element_for_collation()
                .set_argument_name("input_array", kPositionalOnly)
                .set_argument_alias_kind(FunctionEnums::ARGUMENT_ALIASED))},
        FN_ARRAY_SORT,
        FunctionSignatureOptions().set_uses_operation_collation()},
       // This signature and FN_ARRAY_SORT_WITH_NULL_ORDER both take two
       // arguments. A string literal such as 'DESC' matches at most one of
       // them, because SORT_ORDER and NULL_ORDER have no value names in common.
       {output_array_arg,
        {input_array_with_ordering_arg, sort_order_arg},
        FN_ARRAY_SORT_WITH_SORT_ORDER,
        FunctionSignatureOptions()
            .set_uses_operation_collation()
            .set_constraints(
                absl::bind_front(&CheckArraySortWithSortOrderArguments,
                                 sort_order_type, null_order_type))},
       {output_array_arg,
        {input_array_with_ordering_arg, sort_order_arg, null_order_arg},
        FN_ARRAY_SORT_WITH_SORT_ORDER_AND_NULL_ORDER,
        FunctionSignatureOptions()
            .set_uses_operation_collation()
            .set_constraints(
                absl::bind_front(&CheckArraySortWithSortOrderArguments,
                                 sort_order_type, null_order_type))},
       {output_array_arg,
        {input_array_with_ordering_arg, null_order_arg},
        FN_ARRAY_SORT_WITH_NULL_ORDER,
        FunctionSignatureOptions()
            .set_uses_operation_collation()
            .set_constraints(absl::bind_front(
                &CheckArraySortWithNullOrderArguments, null_order_type))}},
      FunctionOptions().AddRequiredLanguageFeature(FEATURE_ARRAY_SORT));
  return absl::OkStatus();
}

// TODO: Add signatures as we implement ARRAY_ZIP.
static absl::StatusOr<bool> ArrayZipSignatureHasLambda(
    const FunctionSignature& signature) {
  switch (signature.context_id()) {
    case FN_ARRAY_ZIP_TWO_ARRAY:
    case FN_ARRAY_ZIP_THREE_ARRAY:
    case FN_ARRAY_ZIP_FOUR_ARRAY:
      return false;
    case FN_ARRAY_ZIP_TWO_ARRAY_LAMBDA:
    case FN_ARRAY_ZIP_THREE_ARRAY_LAMBDA:
    case FN_ARRAY_ZIP_FOUR_ARRAY_LAMBDA:
      return true;
    default:
      GOOGLESQL_RET_CHECK_FAIL() << "Invalid ARRAY_ZIP signature "
                       << signature.DebugString();
  }
}

// The `ComputeResultTypeCallback` used by the ARRAY_ZIP(<arr_1>, ..., <arr_n>,
// [mode=><mode>]) signatures. If the input element types are <alias_1,
// T1>, ..., <alias_n, Tn>, the returned ARRAY has element type = STRUCT<alias_1
// T1, ..., alias_n TN>.
static absl::StatusOr<const Type*> ComputeArrayZipOutputType(
    Catalog* catalog, TypeFactory* type_factory, CycleDetector* cycle_detector,
    const FunctionSignature& signature,
    absl::Span<const InputArgumentType> arguments,
    const AnalyzerOptions& analyzer_options) {
  GOOGLESQL_ASSIGN_OR_RETURN(bool has_lambda, ArrayZipSignatureHasLambda(signature));
  if (has_lambda) {
    // The return type is determined by lambda.
    return signature.result_type().type();
  }
  std::vector<StructField> fields;
  fields.reserve(arguments.size());
  // Must at least have two arrays and one array_zip_mode.
  GOOGLESQL_RET_CHECK_GE(arguments.size(), 3);
  for (int i = 0; i < arguments.size() - 1; ++i) {
    const Type* element_type;
    if (arguments[i].is_untyped()) {
      // NULL Literals (`NULL`), NULL query parameters (e.g. `SET @mode =
      // NULL`), and empty array literals (`[]`) are interpreted as
      // ARRAY<INT64>.
      element_type = type_factory->get_int64();
    } else {
      GOOGLESQL_RET_CHECK(arguments[i].type());
      element_type = arguments[i].type()->AsArray()->element_type();
    }
    fields.push_back(
        StructField(arguments[i].argument_alias()->ToString(), element_type));
  }

  const StructType* element_type = nullptr;
  GOOGLESQL_RETURN_IF_ERROR(type_factory->MakeStructType(fields, &element_type));
  return type_factory->MakeArrayType(element_type, analyzer_options.language());
}

// The `ComputeResultAnnotationsCallback` used by the ARRAY_ZIP(<arr_1>, ...,
// <arr_n>, [mode=><mode>]) signatures.
// ARRAY_ZIP(ARRAY<collation_1>, ..., ARRAY<collation_n>) ->
// ARRAY<STRUCT<collation_1, ..., collation_n>>.
static absl::StatusOr<const AnnotationMap*> ComputeArrayZipOutputAnnotations(
    const ResolvedFunctionCallBase& function_call, TypeFactory& type_factory) {
  // The last argument is array_zip_mode, so exclude it.
  std::vector<const AnnotationMap*> array_annotations;
  if (!function_call.argument_list().empty()) {
    GOOGLESQL_RET_CHECK(function_call.generic_argument_list().empty());
    GOOGLESQL_RET_CHECK_GE(function_call.argument_list_size(), 3);
    for (int i = 0; i < function_call.argument_list_size() - 1; ++i) {
      array_annotations.push_back(
          function_call.argument_list(i)->type_annotation_map());
    }
  } else {
    GOOGLESQL_RET_CHECK_GE(function_call.generic_argument_list_size(), 3);

    for (int i = 0; i < function_call.generic_argument_list_size() - 1; ++i) {
      // These are signatures without lambda, so all arguments are exprs.
      array_annotations.push_back(function_call.generic_argument_list(i)
                                      ->expr()
                                      ->type_annotation_map());
    }
  }

  // The return type must be ARRAY<STRUCT>.
  const Type* result_type = function_call.type();
  GOOGLESQL_RET_CHECK(result_type->IsArray());
  GOOGLESQL_RET_CHECK(result_type->AsArray()->element_type()->IsStruct());
  GOOGLESQL_RET_CHECK_EQ(result_type->AsArray()->element_type()->AsStruct()->num_fields(),
               array_annotations.size());

  for (const AnnotationMap* argument : array_annotations) {
    if (argument == nullptr) {
      continue;
    }
    GOOGLESQL_RET_CHECK(argument->IsArrayMap());
    // Only the array elements may have annotations, not the array themselves.
    if (!argument->IsTopLevelColumnAnnotationEmpty()) {
      return absl::InvalidArgumentError(
          "Input arrays to function ARRAY_ZIP cannot have annotations on the "
          "arrays themselves");
    }
  }

  std::unique_ptr<AnnotationMap> annotation_map =
      AnnotationMap::Create(result_type);
  GOOGLESQL_RET_CHECK(annotation_map->IsStructMap());
  GOOGLESQL_RET_CHECK_EQ(annotation_map->AsStructMap()->num_fields(), 1);
  GOOGLESQL_RET_CHECK(annotation_map->AsStructMap()->field(0)->IsStructMap());
  StructAnnotationMap* element_struct_annotation_map =
      annotation_map->AsStructMap()->mutable_field(0)->AsStructMap();
  // The annotations of each array become the field annotations for the result
  // struct element.
  GOOGLESQL_RET_CHECK_EQ(element_struct_annotation_map->num_fields(),
               array_annotations.size());

  // Propagate the array element collations to the elements of the result array.
  for (int i = 0; i < array_annotations.size(); ++i) {
    if (array_annotations[i] == nullptr) {
      continue;
    }
    const AnnotationMap* argument_element_annotation_map =
        array_annotations[i]->AsStructMap()->field(0);
    GOOGLESQL_RETURN_IF_ERROR(element_struct_annotation_map->CloneIntoField(
        i, argument_element_annotation_map));
  }
  if (annotation_map->Empty()) {
    // Use nullptr rather than an empty annotation map when there are no
    // annotations.
    return nullptr;
  }
  return type_factory.TakeOwnership(std::move(annotation_map));
}

// Adds the no-lambda array zip signatures to `signatures`.
static void AddArrayZipNoLambdaSignatures(
    const Type* array_zip_mode_type,
    const GoogleSQLBuiltinFunctionOptions& options,
    std::vector<FunctionSignatureOnHeap>& signatures) {
  FunctionArgumentType array_zip_mode_arg(
      array_zip_mode_type,
      FunctionArgumentTypeOptions(FunctionArgumentType::OPTIONAL)
          .set_default(Value::Enum(
              array_zip_mode_type->AsEnum(),
              static_cast<int>(googlesql::functions::ArrayZipEnums::STRICT)))
          .set_argument_name("mode", kNamedOnly));

  // The result annotations are calculated by the custom annotation callback, so
  // all array arguments should have `argument_collation_mode` = AFFECTS_NONE.
  FunctionArgumentType input_array_1(
      ARG_KIND_EXPR_ARRAY_ANY_1,
      FunctionArgumentTypeOptions()
          .set_argument_name("input_array_1", kPositionalOnly)
          .set_argument_collation_mode(FunctionEnums::AFFECTS_NONE)
          .set_argument_alias_kind(FunctionEnums::ARGUMENT_ALIASED));
  FunctionArgumentType input_array_2(
      ARG_KIND_EXPR_ARRAY_ANY_2,
      FunctionArgumentTypeOptions()
          .set_argument_name("input_array_2", kPositionalOnly)
          .set_argument_collation_mode(FunctionEnums::AFFECTS_NONE)
          .set_argument_alias_kind(FunctionEnums::ARGUMENT_ALIASED));

  // The concrete return type will be determined by the
  // `ComputeArrayZipOutputType` function during function resolution.
  FunctionArgumentType output_array(ARG_KIND_EXPR_ARBITRARY);

  // 2-array: ARRAY_ZIP(arr1, arr2[, mode])
  constexpr absl::string_view kTwoArray = R"sql(
    IF(
      (input_array_1 IS NULL) OR (input_array_2 IS NULL) OR (mode IS NULL),
      NULL,
      CASE mode
        WHEN 'STRICT'
          THEN
            IF(
              ARRAY_LENGTH(input_array_1) != ARRAY_LENGTH(input_array_2),
              ERROR('Unequal array length in ARRAY_ZIP using STRICT mode'),
              ARRAY(
                SELECT STRUCT(e1, e2)
                FROM UNNEST(input_array_1) AS e1 WITH OFFSET
                INNER JOIN UNNEST(input_array_2) AS e2 WITH OFFSET
                  USING (offset)
                ORDER BY offset
              ))
        WHEN 'TRUNCATE'
          THEN
            ARRAY(
              SELECT STRUCT(e1, e2)
              FROM UNNEST(input_array_1) AS e1 WITH OFFSET
              INNER JOIN UNNEST(input_array_2) AS e2 WITH OFFSET
                USING (offset)
              ORDER BY offset
            )
        WHEN 'PAD'
          THEN
            ARRAY(
              SELECT STRUCT(e1, e2)
              FROM UNNEST(input_array_1) AS e1 WITH OFFSET
              FULL JOIN UNNEST(input_array_2) AS e2 WITH OFFSET
                USING (offset)
              ORDER BY offset
            )
        ELSE ERROR(CONCAT('Unrecognized mode: ', CAST(mode AS STRING)))
        END)
      )sql";
  signatures.push_back(FunctionSignatureOnHeap(
      output_array, {input_array_1, input_array_2, array_zip_mode_arg},
      FN_ARRAY_ZIP_TWO_ARRAY,
      SetDefinitionForInlining(
          kTwoArray, IsRewriteEnabled(FN_ARRAY_ZIP_TWO_ARRAY, options))
          .set_compute_result_annotations_callback(
              &ComputeArrayZipOutputAnnotations)));

  // 3-array: ARRAY_ZIP(arr1, arr2, arr3[, mode])
  FunctionArgumentType input_array_3(
      ARG_KIND_EXPR_ARRAY_ANY_3,
      FunctionArgumentTypeOptions()
          .set_argument_name("input_array_3", kPositionalOnly)
          .set_argument_collation_mode(FunctionEnums::AFFECTS_NONE)
          .set_argument_alias_kind(FunctionEnums::ARGUMENT_ALIASED));
  constexpr absl::string_view kThreeArray = R"sql(
    IF(
      (input_array_1 IS NULL) OR (input_array_2 IS NULL) OR
      (input_array_3 IS NULL) OR (mode IS NULL),
      NULL,
      CASE mode
        WHEN 'STRICT'
          THEN
            IF(
              ARRAY_LENGTH(input_array_1) != ARRAY_LENGTH(input_array_2) OR
              ARRAY_LENGTH(input_array_2) != ARRAY_LENGTH(input_array_3),
              ERROR('Unequal array length in ARRAY_ZIP using STRICT mode'),
              ARRAY(
                SELECT STRUCT(e1, e2, e3)
                FROM UNNEST(input_array_1) AS e1 WITH OFFSET
                INNER JOIN UNNEST(input_array_2) AS e2 WITH OFFSET
                  USING (OFFSET)
                INNER JOIN UNNEST(input_array_3) AS e3 WITH OFFSET
                  USING (OFFSET)
                ORDER BY offset
              ))
        WHEN 'TRUNCATE'
          THEN
            ARRAY(
              SELECT STRUCT(e1, e2, e3)
              FROM UNNEST(input_array_1) AS e1 WITH OFFSET
              INNER JOIN UNNEST(input_array_2) AS e2 WITH OFFSET
                USING (OFFSET)
              INNER JOIN UNNEST(input_array_3) AS e3 WITH OFFSET
                USING (offset)
              ORDER BY offset
            )
        WHEN 'PAD'
          THEN
            ARRAY(
              SELECT STRUCT(e1, e2, e3)
              FROM UNNEST(input_array_1) AS e1 WITH OFFSET
              FULL JOIN UNNEST(input_array_2) AS e2 WITH OFFSET
                USING (offset)
              FULL JOIN UNNEST(input_array_3) AS e3 WITH OFFSET
                USING (offset)
              ORDER BY offset
            )
        ELSE ERROR(CONCAT('Unrecognized mode: ', CAST(mode AS STRING)))
        END)
      )sql";
  signatures.push_back(FunctionSignatureOnHeap(
      output_array,
      {input_array_1, input_array_2, input_array_3, array_zip_mode_arg},
      FN_ARRAY_ZIP_THREE_ARRAY,
      SetDefinitionForInlining(
          kThreeArray, IsRewriteEnabled(FN_ARRAY_ZIP_THREE_ARRAY, options))
          .set_compute_result_annotations_callback(
              &ComputeArrayZipOutputAnnotations)));

  // 4-array: ARRAY_ZIP(arr1, arr2, arr3, arr4[, mode])
  FunctionArgumentType input_array_4(
      ARG_KIND_EXPR_ARRAY_ANY_4,
      FunctionArgumentTypeOptions()
          .set_argument_name("input_array_4", kPositionalOnly)
          .set_argument_collation_mode(FunctionEnums::AFFECTS_NONE)
          .set_argument_alias_kind(FunctionEnums::ARGUMENT_ALIASED));
  constexpr absl::string_view kFourArray = R"sql(
    IF(
      (input_array_1 IS NULL) OR (input_array_2 IS NULL) OR
      (input_array_3 IS NULL) OR (input_array_4 IS NULL) OR (mode IS NULL),
      NULL,
      CASE mode
        WHEN 'STRICT'
          THEN
            IF(
              ARRAY_LENGTH(input_array_1) != ARRAY_LENGTH(input_array_2) OR
              ARRAY_LENGTH(input_array_2) != ARRAY_LENGTH(input_array_3) OR
              ARRAY_LENGTH(input_array_3) != ARRAY_LENGTH(input_array_4),
              ERROR('Unequal array length in ARRAY_ZIP using STRICT mode'),
              ARRAY(
                SELECT STRUCT(e1, e2, e3, e4)
                FROM UNNEST(input_array_1) AS e1 WITH OFFSET
                INNER JOIN UNNEST(input_array_2) AS e2 WITH OFFSET
                  USING (OFFSET)
                INNER JOIN UNNEST(input_array_3) AS e3 WITH OFFSET
                  USING (OFFSET)
                INNER JOIN UNNEST(input_array_4) AS e4 WITH OFFSET
                  USING (OFFSET)
                ORDER BY offset
              ))
        WHEN 'TRUNCATE'
          THEN
            ARRAY(
              SELECT STRUCT(e1, e2, e3, e4)
              FROM UNNEST(input_array_1) AS e1 WITH OFFSET
              INNER JOIN UNNEST(input_array_2) AS e2 WITH OFFSET
                USING (OFFSET)
              INNER JOIN UNNEST(input_array_3) AS e3 WITH OFFSET
                USING (offset)
              INNER JOIN UNNEST(input_array_4) AS e4 WITH OFFSET
                USING (offset)
              ORDER BY offset
            )
        WHEN 'PAD'
          THEN
            ARRAY(
              SELECT STRUCT(e1, e2, e3, e4)
              FROM UNNEST(input_array_1) AS e1 WITH OFFSET
              FULL JOIN UNNEST(input_array_2) AS e2 WITH OFFSET
                USING (offset)
              FULL JOIN UNNEST(input_array_3) AS e3 WITH OFFSET
                USING (offset)
              FULL JOIN UNNEST(input_array_4) AS e4 WITH OFFSET
                USING (offset)
              ORDER BY offset
            )
        ELSE ERROR(CONCAT('Unrecognized mode: ', CAST(mode AS STRING)))
        END)
      )sql";
  signatures.push_back(FunctionSignatureOnHeap(
      output_array,
      {input_array_1, input_array_2, input_array_3, input_array_4,
       array_zip_mode_arg},
      FN_ARRAY_ZIP_FOUR_ARRAY,
      SetDefinitionForInlining(
          kFourArray, IsRewriteEnabled(FN_ARRAY_ZIP_FOUR_ARRAY, options))
          .set_compute_result_annotations_callback(
              &ComputeArrayZipOutputAnnotations)));
}

// Adds the array zip signatures with lambda to `signatures`.
static void AddArrayZipModeLambdaSignatures(
    const Type* array_zip_mode_type,
    const GoogleSQLBuiltinFunctionOptions& options,
    std::vector<FunctionSignatureOnHeap>& signatures) {
  FunctionArgumentType array_zip_mode_arg = FunctionArgumentType(
      array_zip_mode_type,
      FunctionArgumentTypeOptions(FunctionArgumentType::OPTIONAL)
          .set_default(Value::Enum(
              array_zip_mode_type->AsEnum(),
              static_cast<int>(googlesql::functions::ArrayZipEnums::STRICT)))
          .set_argument_name("mode", kNamedOnly));
  // The return type (including annotations) is determined by the lambda,
  // so all array arguments must have `argument_collation_mode` =
  // AFFECTS_NONE. However, currently lambda does not propagate collations:
  // b/258733832, so the annotations are lost.
  //
  // Note conflicting annotations will still rewrite errors even though array
  // arguments has `argument_collation_mode` = AFFECTS_NONE. For example, the
  // following SQL will fail to rewrite:
  //
  // ```SQL
  // ARRAY_ZIP([COLLATE('s', 'und:ci')], [COLLATE('s', 'und:ci')], (e1, e2) ->
  // e1)
  // ```
  //
  // due to `Collation conflict: "binary" vs. "und:ci"`.
  FunctionArgumentType input_array_1(
      ARG_KIND_EXPR_ARRAY_ANY_1,
      FunctionArgumentTypeOptions()
          .set_argument_name("input_array_1", kPositionalOnly)
          .set_argument_collation_mode(FunctionEnums::AFFECTS_NONE));
  FunctionArgumentType input_array_2(
      ARG_KIND_EXPR_ARRAY_ANY_2,
      FunctionArgumentTypeOptions()
          .set_argument_name("input_array_2", kPositionalOnly)
          .set_argument_collation_mode(FunctionEnums::AFFECTS_NONE));

  FunctionArgumentType two_array_transformation = FunctionArgumentType::Lambda(
      {ARG_KIND_EXPR_ANY_1, ARG_KIND_EXPR_ANY_2}, ARG_KIND_EXPR_ANY_3,
      FunctionArgumentTypeOptions().set_argument_name("transformation",
                                                      kPositionalOrNamed));

  // 2 array with mode: ARRAY_ZIP(ARRAY<T1>, ARRAY<T2>, LAMBDA(T1, T2) -> T3,
  // ARRAY_ZIP_MODE) -> ARRAY<T3>
  constexpr absl::string_view kTwoArrayWithMode = R"sql(
      IF(
        (input_array_1 IS NULL) OR (input_array_2 IS NULL) OR (mode IS NULL),
        NULL,
        CASE mode
          WHEN 'STRICT'
            THEN
              IF(
                ARRAY_LENGTH(input_array_1) != ARRAY_LENGTH(input_array_2),
                ERROR('Unequal array length in ARRAY_ZIP using STRICT mode'),
                ARRAY(
                  SELECT transformation(e1, e2)
                  FROM UNNEST(input_array_1) AS e1 WITH OFFSET
                  INNER JOIN UNNEST(input_array_2) AS e2 WITH OFFSET
                    USING (offset)
                  ORDER BY offset
                ))
          WHEN 'TRUNCATE'
            THEN
              ARRAY(
                SELECT transformation(e1, e2)
                FROM UNNEST(input_array_1) AS e1 WITH OFFSET
                INNER JOIN UNNEST(input_array_2) AS e2 WITH OFFSET
                  USING (offset)
                ORDER BY offset
              )
          WHEN 'PAD'
            THEN
              ARRAY(
                SELECT transformation(e1, e2)
                FROM UNNEST(input_array_1) AS e1 WITH OFFSET
                FULL JOIN UNNEST(input_array_2) AS e2 WITH OFFSET
                  USING (offset)
                ORDER BY offset
              )
          ELSE ERROR(CONCAT('Unrecognized mode: ', CAST(mode AS STRING)))
          END)
      )sql";
  signatures.push_back(FunctionSignatureOnHeap(
      FunctionArgumentType(
          ARG_KIND_EXPR_ARRAY_ANY_3,
          FunctionArgumentTypeOptions().set_uses_array_element_for_collation()),
      {input_array_1, input_array_2, two_array_transformation,
       array_zip_mode_arg},
      FN_ARRAY_ZIP_TWO_ARRAY_LAMBDA,
      SetDefinitionForInlining(
          kTwoArrayWithMode,
          IsRewriteEnabled(FN_ARRAY_ZIP_TWO_ARRAY_LAMBDA, options))));

  FunctionArgumentType input_array_3(
      ARG_KIND_EXPR_ARRAY_ANY_3,
      FunctionArgumentTypeOptions()
          .set_argument_name("input_array_3", kPositionalOnly)
          .set_argument_collation_mode(FunctionEnums::AFFECTS_NONE));

  FunctionArgumentType three_array_transformation =
      FunctionArgumentType::Lambda(
          {ARG_KIND_EXPR_ANY_1, ARG_KIND_EXPR_ANY_2, ARG_KIND_EXPR_ANY_3},
          ARG_KIND_EXPR_ANY_4,
          FunctionArgumentTypeOptions().set_argument_name("transformation",
                                                          kPositionalOrNamed));

  // 3-array with mode: ARRAY_ZIP(array<T1>, array<T2>, array<T3>,
  // LAMBDA(T1, T2, T3) -> T4[, ARRAY_ZIP_MODE]) -> ARRAY<T4>
  constexpr absl::string_view kThreeArrayWithMode = R"sql(
      IF(
        (input_array_1 IS NULL) OR (input_array_2 IS NULL)
        OR (input_array_3 IS NULL) OR (mode IS NULL),
        NULL,
        CASE mode
          WHEN 'STRICT'
            THEN
              IF(
                ARRAY_LENGTH(input_array_1) != ARRAY_LENGTH(input_array_2)
                OR ARRAY_LENGTH(input_array_2) != ARRAY_LENGTH(input_array_3),
                ERROR('Unequal array length in ARRAY_ZIP using STRICT mode'),
                ARRAY(
                  SELECT transformation(e1, e2, e3)
                  FROM UNNEST(input_array_1) AS e1 WITH OFFSET
                  INNER JOIN UNNEST(input_array_2) AS e2 WITH OFFSET
                    USING (offset)
                  INNER JOIN UNNEST(input_array_3) AS e3 WITH OFFSET
                    USING (offset)
                  ORDER BY offset
                ))
          WHEN 'TRUNCATE'
            THEN
              ARRAY(
                SELECT transformation(e1, e2, e3)
                FROM UNNEST(input_array_1) AS e1 WITH OFFSET
                INNER JOIN UNNEST(input_array_2) AS e2 WITH OFFSET
                  USING (offset)
                INNER JOIN UNNEST(input_array_3) AS e3 WITH OFFSET
                  USING (offset)
                ORDER BY offset
              )
          WHEN 'PAD'
            THEN
              ARRAY(
                SELECT transformation(e1, e2, e3)
                FROM UNNEST(input_array_1) AS e1 WITH OFFSET
                FULL JOIN UNNEST(input_array_2) AS e2 WITH OFFSET
                  USING (offset)
                FULL JOIN UNNEST(input_array_3) AS e3 WITH OFFSET
                  USING (offset)
                ORDER BY offset
              )
          ELSE ERROR(CONCAT('Unrecognized mode: ', CAST(mode AS STRING)))
          END)
      )sql";
  signatures.push_back(FunctionSignatureOnHeap(
      FunctionArgumentType(
          ARG_KIND_EXPR_ARRAY_ANY_4,
          FunctionArgumentTypeOptions().set_uses_array_element_for_collation()),
      {input_array_1, input_array_2, input_array_3, three_array_transformation,
       array_zip_mode_arg},
      FN_ARRAY_ZIP_THREE_ARRAY_LAMBDA,
      SetDefinitionForInlining(
          kThreeArrayWithMode,
          IsRewriteEnabled(FN_ARRAY_ZIP_THREE_ARRAY_LAMBDA, options))));

  FunctionArgumentType input_array_4(
      ARG_KIND_EXPR_ARRAY_ANY_4,
      FunctionArgumentTypeOptions()
          .set_argument_name("input_array_4", kPositionalOnly)
          .set_argument_collation_mode(FunctionEnums::AFFECTS_NONE));
  FunctionArgumentType four_array_transformation = FunctionArgumentType::Lambda(
      {ARG_KIND_EXPR_ANY_1, ARG_KIND_EXPR_ANY_2, ARG_KIND_EXPR_ANY_3,
       ARG_KIND_EXPR_ANY_4},
      ARG_KIND_EXPR_ANY_5,
      FunctionArgumentTypeOptions().set_argument_name("transformation",
                                                      kPositionalOrNamed));

  // 4-array with mode: ARRAY_ZIP(array<T1>, array<T2>, array<T3>, array<T4>,
  // LAMBDA(T1, T2, T3, T4) -> T5[, ARRAY_ZIP_MODE]) -> ARRAY<T5>
  constexpr absl::string_view kFourArrayWithMode = R"sql(
      IF(
        (input_array_1 IS NULL) OR (input_array_2 IS NULL)
        OR (input_array_3 IS NULL) OR (input_array_4 IS NULL) OR (mode IS NULL),
        NULL,
        CASE mode
          WHEN 'STRICT'
            THEN
              IF(
                ARRAY_LENGTH(input_array_1) != ARRAY_LENGTH(input_array_2)
                OR ARRAY_LENGTH(input_array_2) != ARRAY_LENGTH(input_array_3)
                OR ARRAY_LENGTH(input_array_3) != ARRAY_LENGTH(input_array_4),
                ERROR('Unequal array length in ARRAY_ZIP using STRICT mode'),
                ARRAY(
                  SELECT transformation(e1, e2, e3, e4)
                  FROM UNNEST(input_array_1) AS e1 WITH OFFSET
                  INNER JOIN UNNEST(input_array_2) AS e2 WITH OFFSET
                    USING (offset)
                  INNER JOIN UNNEST(input_array_3) AS e3 WITH OFFSET
                    USING (offset)
                  INNER JOIN UNNEST(input_array_4) AS e4 WITH OFFSET
                    USING (offset)
                  ORDER BY offset
                ))
          WHEN 'TRUNCATE'
            THEN
              ARRAY(
                SELECT transformation(e1, e2, e3, e4)
                FROM UNNEST(input_array_1) AS e1 WITH OFFSET
                INNER JOIN UNNEST(input_array_2) AS e2 WITH OFFSET
                  USING (offset)
                INNER JOIN UNNEST(input_array_3) AS e3 WITH OFFSET
                  USING (offset)
                INNER JOIN UNNEST(input_array_4) AS e4 WITH OFFSET
                  USING (offset)
                ORDER BY offset
              )
          WHEN 'PAD'
            THEN
              ARRAY(
                SELECT transformation(e1, e2, e3, e4)
                FROM UNNEST(input_array_1) AS e1 WITH OFFSET
                FULL JOIN UNNEST(input_array_2) AS e2 WITH OFFSET
                  USING (offset)
                FULL JOIN UNNEST(input_array_3) AS e3 WITH OFFSET
                  USING (offset)
                FULL JOIN UNNEST(input_array_4) AS e4 WITH OFFSET
                  USING (offset)
                ORDER BY offset
              )
          ELSE ERROR(CONCAT('Unrecognized mode: ', CAST(mode AS STRING)))
          END)
      )sql";
  signatures.push_back(FunctionSignatureOnHeap(
      FunctionArgumentType(
          ARG_KIND_EXPR_ARRAY_ANY_5,
          FunctionArgumentTypeOptions().set_uses_array_element_for_collation()),
      {input_array_1, input_array_2, input_array_3, input_array_4,
       four_array_transformation, array_zip_mode_arg},
      FN_ARRAY_ZIP_FOUR_ARRAY_LAMBDA,
      SetDefinitionForInlining(
          kFourArrayWithMode,
          IsRewriteEnabled(FN_ARRAY_ZIP_FOUR_ARRAY_LAMBDA, options))));
}

absl::Status GetArrayZipFunctions(
    TypeFactory* type_factory, const GoogleSQLBuiltinFunctionOptions& options,
    NameToFunctionMap* functions, NameToTypeMap* types) {
  const Type* array_zip_mode_type = types::ArrayZipModeEnumType();
  std::vector<FunctionSignatureOnHeap> signatures;
  AddArrayZipNoLambdaSignatures(array_zip_mode_type, options, signatures);
  AddArrayZipModeLambdaSignatures(array_zip_mode_type, options, signatures);
  return InsertFunctionAndTypes(
      functions, types, options, "array_zip", Function::SCALAR, signatures,
      FunctionOptions()
          .AddRequiredLanguageFeature(FEATURE_ARRAY_ZIP)
          .set_supports_safe_error_mode(
              // `supports_safe_error_mode` is set at the function level, not
              // the signature level. So, even though ARRAY_ZIP has signatures
              // without lambdas, safe_error_mode cannot be enabled without
              // activating FEATURE_SAFE_FUNCTION_CALL_WITH_LAMBDA_ARGS.
              options.language_options.LanguageFeatureEnabled(
                  FEATURE_SAFE_FUNCTION_CALL_WITH_LAMBDA_ARGS))
          .set_compute_result_type_callback(&ComputeArrayZipOutputType),
      /*types_to_insert=*/{array_zip_mode_type});
}

}  // namespace googlesql

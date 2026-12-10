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

#include "googlesql/reference_impl/functions/variant.h"

#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "googlesql/public/simple_token_list.h"
#include "googlesql/common/internal_value.h"
#include "googlesql/base/testing/status_matchers.h"
#include "googlesql/public/analyzer_options.h"
#include "googlesql/public/civil_time.h"
#include "googlesql/public/evaluator_lite.h"
#include "googlesql/public/interval_value.h"
#include "googlesql/public/json_value.h"
#include "googlesql/public/language_options.h"
#include "googlesql/public/numeric_value.h"
#include "googlesql/public/options.pb.h"
#include "googlesql/public/timestamp_picos_value.h"
#include "googlesql/public/type.h"
#include "googlesql/public/uuid_value.h"
#include "googlesql/public/value.h"
#include "googlesql/public/variant_value.h"
#include "googlesql/reference_impl/evaluation.h"
#include "googlesql/reference_impl/function.h"
#include "googlesql/reference_impl/operator.h"
#include "googlesql/reference_impl/tuple.h"
#include "googlesql/resolved_ast/resolved_ast.h"
#include "googlesql/testdata/test_schema.pb.h"
#include "googlesql/testing/test_value.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "absl/status/status.h"
#include "googlesql/base/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/string_view.h"
#include "absl/time/time.h"

namespace googlesql {
namespace {

using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;

absl::StatusOr<Value> MakeVariant(const Value& inner) {
  return Value::Variant(inner);
}

absl::StatusOr<Value> MakeJsonVariant(absl::string_view json_str) {
  GOOGLESQL_ASSIGN_OR_RETURN(JSONValue json, JSONValue::ParseJSONString(json_str));
  return MakeVariant(Value::Json(std::move(json)));
}

struct IsVariantNullTestCase {
  std::string test_name;
  absl::StatusOr<Value> variant_arg;
  bool expected_result;
};

class IsVariantNullTest
    : public ::testing::TestWithParam<IsVariantNullTestCase> {
 protected:
  static void SetUpTestSuite() { RegisterBuiltinVariantFunctions(); }
};

TEST_P(IsVariantNullTest, EvaluatesIsVariantNull) {
  const IsVariantNullTestCase& test_case = GetParam();
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(const Value& variant_arg, test_case.variant_arg);
  LanguageOptions language_options;
  language_options.EnableLanguageFeature(FEATURE_VARIANT_TYPE);
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(std::unique_ptr<BuiltinScalarFunction> fn,
                       BuiltinScalarFunction::CreateValidated(
                           FunctionKind::kIsVariantNull, language_options,
                           types::BoolType(), {}));

  EvaluationContext context((EvaluationOptions()));
  Value result;
  absl::Status status;
  ASSERT_TRUE(
      fn->Eval(/*params=*/{}, {variant_arg}, &context, &result, &status))
      << status;
  GOOGLESQL_ASSERT_OK(status);
  EXPECT_TRUE(result.type()->IsBool());
  EXPECT_EQ(result, Value::Bool(test_case.expected_result));
}

std::vector<IsVariantNullTestCase> GetIsVariantNullTestCases() {
  auto make_struct_variant_with_null_field = []() -> absl::StatusOr<Value> {
    static auto* type_factory = new TypeFactory();
    const StructType* struct_type = nullptr;
    GOOGLESQL_RETURN_IF_ERROR(type_factory->MakeStructType({{"a", types::Int64Type()}},
                                                 &struct_type));
    return MakeVariant(Value::Struct(struct_type, {Value::NullInt64()}));
  };
  auto make_array_variant_with_null_element = []() -> absl::StatusOr<Value> {
    GOOGLESQL_ASSIGN_OR_RETURN(
        Value array_with_null_element,
        Value::MakeArray(types::Int64ArrayType(), {Value::NullInt64()}));
    return MakeVariant(array_with_null_element);
  };
  auto extract_key = [](const absl::StatusOr<Value>& variant,
                        absl::string_view key) -> absl::StatusOr<Value> {
    GOOGLESQL_RETURN_IF_ERROR(variant.status());
    GOOGLESQL_ASSIGN_OR_RETURN(VariantValueView view, variant->variant_value());
    GOOGLESQL_ASSIGN_OR_RETURN(VariantValueView field, view.GetKeyValueIfExists(key));
    return field.ToVariantValue();
  };
  auto extract_element = [](const absl::StatusOr<Value>& variant,
                            int64_t index) -> absl::StatusOr<Value> {
    GOOGLESQL_RETURN_IF_ERROR(variant.status());
    GOOGLESQL_ASSIGN_OR_RETURN(VariantValueView view, variant->variant_value());
    GOOGLESQL_ASSIGN_OR_RETURN(VariantValueView element, view.GetElementIfExists(index));
    return element.ToVariantValue();
  };

  absl::StatusOr<Value> struct_variant_with_null_field =
      make_struct_variant_with_null_field();
  absl::StatusOr<Value> array_variant_with_null_element =
      make_array_variant_with_null_element();
  absl::StatusOr<Value> json_object_variant_with_null_field =
      MakeJsonVariant(R"({"a": null})");
  absl::StatusOr<Value> json_array_variant_with_null_element =
      MakeJsonVariant("[null]");

  return {
      {
          .test_name = "VariantNullReturnsTrue",
          .variant_arg = Value::VariantNull(),
          .expected_result = true,
      },
      {
          .test_name = "JsonNullVariantReturnsTrue",
          .variant_arg = MakeJsonVariant("null"),
          .expected_result = true,
      },
      {
          .test_name = "ExtractedStructNullFieldReturnsTrue",
          .variant_arg = extract_key(struct_variant_with_null_field, "a"),
          .expected_result = true,
      },
      {
          .test_name = "ExtractedArrayNullElementReturnsTrue",
          .variant_arg = extract_element(array_variant_with_null_element, 0),
          .expected_result = true,
      },
      {
          .test_name = "ExtractedJsonObjectNullFieldReturnsTrue",
          .variant_arg = extract_key(json_object_variant_with_null_field, "a"),
          .expected_result = true,
      },
      {
          .test_name = "ExtractedJsonArrayNullElementReturnsTrue",
          .variant_arg =
              extract_element(json_array_variant_with_null_element, 0),
          .expected_result = true,
      },
      {
          .test_name = "SqlNullVariantReturnsFalse",
          .variant_arg = Value::NullVariant(),
          .expected_result = false,
      },
      {
          .test_name = "TypedSqlNullWrappedInVariantReturnsFalse",
          .variant_arg = MakeVariant(Value::NullBool()),
          .expected_result = false,
      },
      {
          .test_name = "JsonStringNullReturnsFalse",
          .variant_arg = MakeJsonVariant(R"("null")"),
          .expected_result = false,
      },
      {
          .test_name = "ScalarInt64ReturnsFalse",
          .variant_arg = MakeVariant(Value::Int64(1)),
          .expected_result = false,
      },
      {
          .test_name = "ScalarStringReturnsFalse",
          .variant_arg = MakeVariant(Value::String("abc")),
          .expected_result = false,
      },
      {
          .test_name = "ScalarBoolReturnsFalse",
          .variant_arg = MakeVariant(Value::Bool(false)),
          .expected_result = false,
      },
      {
          .test_name = "StructWithNullFieldReturnsFalse",
          .variant_arg = struct_variant_with_null_field,
          .expected_result = false,
      },
      {
          .test_name = "ArrayWithNullElementReturnsFalse",
          .variant_arg = array_variant_with_null_element,
          .expected_result = false,
      },
      {
          .test_name = "JsonObjectWithNullFieldReturnsFalse",
          .variant_arg = json_object_variant_with_null_field,
          .expected_result = false,
      },
      {
          .test_name = "JsonArrayWithNullElementReturnsFalse",
          .variant_arg = json_array_variant_with_null_element,
          .expected_result = false,
      },
  };
}

INSTANTIATE_TEST_SUITE_P(
    IsVariantNullTests, IsVariantNullTest,
    ::testing::ValuesIn(GetIsVariantNullTestCases()),
    [](const ::testing::TestParamInfo<IsVariantNullTestCase>& info) {
      return info.param.test_name;
    });

struct VariantSubscriptTestCase {
  std::string test_name;
  absl::StatusOr<Value> variant_arg;
  Value subscript_arg;
  absl::StatusOr<Value> expected;
};

class VariantSubscriptTest
    : public ::testing::TestWithParam<VariantSubscriptTestCase> {
 protected:
  static void SetUpTestSuite() { RegisterBuiltinVariantFunctions(); }
};

TEST_P(VariantSubscriptTest, EvaluatesSubscript) {
  const VariantSubscriptTestCase& test_case = GetParam();
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(const Value& variant_arg, test_case.variant_arg);
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(const Value& expected, test_case.expected);
  LanguageOptions language_options;
  language_options.EnableLanguageFeature(FEATURE_VARIANT_TYPE);
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(std::unique_ptr<BuiltinScalarFunction> fn,
                       BuiltinScalarFunction::CreateValidated(
                           FunctionKind::kVariantSubscript, language_options,
                           types::VariantType(), {}));

  EvaluationContext context((EvaluationOptions()));
  Value result;
  absl::Status status;
  ASSERT_TRUE(fn->Eval(/*params=*/{}, {variant_arg, test_case.subscript_arg},
                       &context, &result, &status))
      << status;
  GOOGLESQL_ASSERT_OK(status);
  EXPECT_TRUE(result.type()->IsVariant());
  EXPECT_TRUE(result.Equals(expected))
      << "Actual: " << result.DebugString()
      << ", Expected: " << expected.DebugString();
}

std::vector<VariantSubscriptTestCase> GetVariantSubscriptTestCases() {
  const Value nested_array_val =
      Value::Array(types::Int64ArrayType(), {Value::Int64(1), Value::Int64(2)});
  const Value struct_variant =
      test_values::Variant(test_values::Struct({{"a", Value::Int64(10)},
                                                {"b", Value::String("hello")},
                                                {"n", Value::NullInt64()},
                                                {"arr", nested_array_val},
                                                {"dup", Value::Int64(1)},
                                                {"dup", Value::Int64(2)},
                                                {"CaseKey", Value::Int64(100)},
                                                {"casekey", Value::Int64(200)},
                                                {"", Value::Int64(77)}}));
  const Value string_map_variant = test_values::Variant(
      test_values::Map({{Value::String("a"), Value::Int64(10)},
                        {Value::String("n"), Value::NullInt64()}}));
  googlesql_test::KitchenSinkPB proto_msg;
  proto_msg.set_int64_key_1(123);
  proto_msg.set_int64_key_2(456);
  proto_msg.add_repeated_int64_val(10);
  proto_msg.add_repeated_int64_val(20);
  const Value proto_variant = test_values::Variant(Value::Proto(
      test_values::MakeProtoType(googlesql_test::KitchenSinkPB::descriptor()),
      proto_msg.SerializeAsCord()));
  const Value int_map_variant = test_values::Variant(
      test_values::Map({{Value::Int64(1), Value::Int64(2)}}));
  const Value range_variant =
      test_values::Variant(test_values::Range(Value::Date(1), Value::Date(2)));
  const Value enum_variant = test_values::Variant(Value::Enum(
      test_values::MakeEnumType(googlesql_test::TestEnum_descriptor()), 1));
  const Value array_variant = test_values::Variant(
      Value::Array(types::Int64ArrayType(),
                   {Value::Int64(100), Value::NullInt64(), Value::Int64(300)}));
  const absl::StatusOr<Value> json_obj_variant =
      MakeJsonVariant(R"({"x": 42, "y": null, "z": "world"})");
  const absl::StatusOr<Value> json_arr_variant =
      MakeJsonVariant(R"([7, null, "item"])");
  const Value variant_null = Value::VariantNull();
  const Value int_variant = test_values::Variant(Value::Int64(99));
  const Value inner_struct_val = test_values::Struct({{"x", Value::Int64(42)}});
  const Value nested_struct_variant = test_values::Variant(
      test_values::Struct({{"nested_struct", inner_struct_val},
                           {"nested_array", nested_array_val}}));
  const Value struct_array_variant =
      test_values::Variant(test_values::Array({inner_struct_val}));
  const absl::StatusOr<Value> nested_json_variant =
      MakeJsonVariant(R"({"nested_obj": {"k": 123}, "nested_arr": [1, 2, 3]})");
  const Value unparsed_json_obj_variant =
      test_values::Variant(Value::UnvalidatedJsonString(R"({"x": 42})"));
  const Value unparsed_json_arr_variant = test_values::Variant(
      Value::UnvalidatedJsonString(R"([7, null, "item"])"));

  return {
      {
          .test_name = "StructExistingIntField",
          .variant_arg = struct_variant,
          .subscript_arg = Value::String("a"),
          .expected = MakeVariant(Value::Int64(10)),
      },
      {
          .test_name = "StructExistingStringField",
          .variant_arg = struct_variant,
          .subscript_arg = Value::String("b"),
          .expected = MakeVariant(Value::String("hello")),
      },
      {
          .test_name = "StructNullFieldReturnsVariantNull",
          .variant_arg = struct_variant,
          .subscript_arg = Value::String("n"),
          .expected = Value::VariantNull(),
      },
      {
          .test_name = "StructArrayField",
          .variant_arg = struct_variant,
          .subscript_arg = Value::String("arr"),
          .expected = MakeVariant(nested_array_val),
      },
      {
          .test_name = "StructDuplicateKeyReturnsFirstMatch",
          .variant_arg = struct_variant,
          .subscript_arg = Value::String("dup"),
          .expected = MakeVariant(Value::Int64(1)),
      },
      {
          .test_name = "StructKeysDifferingOnlyByCaseMatchCaseSensitively",
          .variant_arg = struct_variant,
          .subscript_arg = Value::String("casekey"),
          .expected = MakeVariant(Value::Int64(200)),
      },
      {
          .test_name = "StructUnnamedFieldMatchesEmptyStringKey",
          .variant_arg = struct_variant,
          .subscript_arg = Value::String(""),
          .expected = MakeVariant(Value::Int64(77)),
      },
      {
          .test_name = "StructMissingFieldReturnsSqlNull",
          .variant_arg = struct_variant,
          .subscript_arg = Value::String("missing"),
          .expected = Value::NullVariant(),
      },
      {
          .test_name = "StructWithIntIndexReturnsSqlNull",
          .variant_arg = struct_variant,
          .subscript_arg = Value::Int64(0),
          .expected = Value::NullVariant(),
      },
      {
          .test_name = "StringMapExistingKey",
          .variant_arg = string_map_variant,
          .subscript_arg = Value::String("a"),
          .expected = MakeVariant(Value::Int64(10)),
      },
      {
          .test_name = "StringMapNullValueReturnsVariantNull",
          .variant_arg = string_map_variant,
          .subscript_arg = Value::String("n"),
          .expected = Value::VariantNull(),
      },
      {
          .test_name = "StringMapMissingKeyReturnsSqlNull",
          .variant_arg = string_map_variant,
          .subscript_arg = Value::String("missing"),
          .expected = Value::NullVariant(),
      },
      {
          .test_name = "StringMapWithIntIndexReturnsSqlNull",
          .variant_arg = string_map_variant,
          .subscript_arg = Value::Int64(0),
          .expected = Value::NullVariant(),
      },
      {
          .test_name = "ProtoExistingField",
          .variant_arg = proto_variant,
          .subscript_arg = Value::String("int64_key_1"),
          .expected = MakeVariant(Value::Int64(123)),
      },
      {
          .test_name = "ProtoRepeatedFieldReturnsArrayVariant",
          .variant_arg = proto_variant,
          .subscript_arg = Value::String("repeated_int64_val"),
          .expected = MakeVariant(Value::Array(
              types::Int64ArrayType(), {Value::Int64(10), Value::Int64(20)})),
      },
      {
          .test_name = "ProtoUnsetFieldWithDefault",
          .variant_arg = proto_variant,
          .subscript_arg = Value::String("int64_val"),
          .expected = MakeVariant(Value::Int64(0)),
      },
      {
          .test_name = "ProtoUnsetNullableFieldReturnsVariantNull",
          .variant_arg = proto_variant,
          .subscript_arg = Value::String("int_with_no_default_nullable"),
          .expected = Value::VariantNull(),
      },
      {
          .test_name = "ProtoMissingFieldReturnsSqlNull",
          .variant_arg = proto_variant,
          .subscript_arg = Value::String("missing"),
          .expected = Value::NullVariant(),
      },
      {
          .test_name = "ProtoWithIntIndexReturnsSqlNull",
          .variant_arg = proto_variant,
          .subscript_arg = Value::Int64(0),
          .expected = Value::NullVariant(),
      },
      {
          .test_name = "IntMapWithKeyReturnsSqlNull",
          .variant_arg = int_map_variant,
          .subscript_arg = Value::String("1"),
          .expected = Value::NullVariant(),
      },
      {
          .test_name = "IntMapWithIntIndexReturnsSqlNull",
          .variant_arg = int_map_variant,
          .subscript_arg = Value::Int64(1),
          .expected = Value::NullVariant(),
      },
      {
          .test_name = "RangeWithKeyReturnsSqlNull",
          .variant_arg = range_variant,
          .subscript_arg = Value::String("start"),
          .expected = Value::NullVariant(),
      },
      {
          .test_name = "RangeWithIntIndexReturnsSqlNull",
          .variant_arg = range_variant,
          .subscript_arg = Value::Int64(0),
          .expected = Value::NullVariant(),
      },
      {
          .test_name = "EnumWithKeyReturnsSqlNull",
          .variant_arg = enum_variant,
          .subscript_arg = Value::String("a"),
          .expected = Value::NullVariant(),
      },
      {
          .test_name = "EnumWithIntIndexReturnsSqlNull",
          .variant_arg = enum_variant,
          .subscript_arg = Value::Int64(0),
          .expected = Value::NullVariant(),
      },
      {
          .test_name = "ArrayValidIndex",
          .variant_arg = array_variant,
          .subscript_arg = Value::Int64(0),
          .expected = MakeVariant(Value::Int64(100)),
      },
      {
          .test_name = "ArrayNullElementReturnsVariantNull",
          .variant_arg = array_variant,
          .subscript_arg = Value::Int64(1),
          .expected = Value::VariantNull(),
      },
      {
          .test_name = "ArrayOutOfBoundsIndexReturnsSqlNull",
          .variant_arg = array_variant,
          .subscript_arg = Value::Int64(5),
          .expected = Value::NullVariant(),
      },
      {
          .test_name = "ArrayNegativeIndexReturnsSqlNull",
          .variant_arg = array_variant,
          .subscript_arg = Value::Int64(-1),
          .expected = Value::NullVariant(),
      },
      {
          .test_name = "ArrayIndexExceedingIntMaxReturnsSqlNull",
          .variant_arg = array_variant,
          .subscript_arg = Value::Int64(1LL << 32),
          .expected = Value::NullVariant(),
      },
      {
          .test_name = "ArrayWithStringKeyReturnsSqlNull",
          .variant_arg = array_variant,
          .subscript_arg = Value::String("a"),
          .expected = Value::NullVariant(),
      },
      {
          .test_name = "JsonObjectExistingKey",
          .variant_arg = json_obj_variant,
          .subscript_arg = Value::String("x"),
          .expected = MakeJsonVariant("42"),
      },
      {
          .test_name = "JsonObjectNullFieldReturnsVariantNull",
          .variant_arg = json_obj_variant,
          .subscript_arg = Value::String("y"),
          .expected = Value::VariantNull(),
      },
      {
          .test_name = "JsonObjectMissingKeyReturnsSqlNull",
          .variant_arg = json_obj_variant,
          .subscript_arg = Value::String("missing"),
          .expected = Value::NullVariant(),
      },
      {
          .test_name = "JsonArrayValidIndex",
          .variant_arg = json_arr_variant,
          .subscript_arg = Value::Int64(2),
          .expected = MakeJsonVariant(R"("item")"),
      },
      {
          .test_name = "JsonArrayNullElementReturnsVariantNull",
          .variant_arg = json_arr_variant,
          .subscript_arg = Value::Int64(1),
          .expected = Value::VariantNull(),
      },
      {
          .test_name = "VariantNullWithKeyReturnsSqlNull",
          .variant_arg = variant_null,
          .subscript_arg = Value::String("a"),
          .expected = Value::NullVariant(),
      },
      {
          .test_name = "VariantNullWithIndexReturnsSqlNull",
          .variant_arg = variant_null,
          .subscript_arg = Value::Int64(0),
          .expected = Value::NullVariant(),
      },
      {
          .test_name = "SqlNullVariantReturnsSqlNull",
          .variant_arg = Value::NullVariant(),
          .subscript_arg = Value::String("a"),
          .expected = Value::NullVariant(),
      },
      {
          .test_name = "SqlNullKeyReturnsSqlNull",
          .variant_arg = struct_variant,
          .subscript_arg = Value::NullString(),
          .expected = Value::NullVariant(),
      },
      {
          .test_name = "SqlNullIndexReturnsSqlNull",
          .variant_arg = array_variant,
          .subscript_arg = Value::NullInt64(),
          .expected = Value::NullVariant(),
      },
      {
          .test_name = "PrimitiveVariantWithKeyReturnsSqlNull",
          .variant_arg = int_variant,
          .subscript_arg = Value::String("a"),
          .expected = Value::NullVariant(),
      },
      {
          .test_name = "PrimitiveVariantWithIndexReturnsSqlNull",
          .variant_arg = int_variant,
          .subscript_arg = Value::Int64(0),
          .expected = Value::NullVariant(),
      },
      {
          .test_name = "StructNestedStructField",
          .variant_arg = nested_struct_variant,
          .subscript_arg = Value::String("nested_struct"),
          .expected = MakeVariant(inner_struct_val),
      },
      {
          .test_name = "StructNestedArrayField",
          .variant_arg = nested_struct_variant,
          .subscript_arg = Value::String("nested_array"),
          .expected = MakeVariant(nested_array_val),
      },
      {
          .test_name = "ArrayNestedStructElement",
          .variant_arg = struct_array_variant,
          .subscript_arg = Value::Int64(0),
          .expected = MakeVariant(inner_struct_val),
      },
      {
          .test_name = "JsonArrayNestedArray",
          .variant_arg = MakeJsonVariant(R"([[10, 20], [30, 40]])"),
          .subscript_arg = Value::Int64(0),
          .expected = MakeJsonVariant(R"([10, 20])"),
      },
      {
          .test_name = "JsonObjectNestedObject",
          .variant_arg = nested_json_variant,
          .subscript_arg = Value::String("nested_obj"),
          .expected = MakeJsonVariant(R"({"k": 123})"),
      },
      {
          .test_name = "JsonObjectNestedArray",
          .variant_arg = nested_json_variant,
          .subscript_arg = Value::String("nested_arr"),
          .expected = MakeJsonVariant(R"([1, 2, 3])"),
      },
      {
          .test_name = "JsonObjectWithIntIndexReturnsSqlNull",
          .variant_arg = json_obj_variant,
          .subscript_arg = Value::Int64(0),
          .expected = Value::NullVariant(),
      },
      {
          .test_name = "JsonArrayWithStringKeyReturnsSqlNull",
          .variant_arg = json_arr_variant,
          .subscript_arg = Value::String("key"),
          .expected = Value::NullVariant(),
      },
      {
          .test_name = "JsonArrayNegativeIndexReturnsSqlNull",
          .variant_arg = json_arr_variant,
          .subscript_arg = Value::Int64(-1),
          .expected = Value::NullVariant(),
      },
      {
          .test_name = "JsonArrayOutOfBoundsIndexReturnsSqlNull",
          .variant_arg = json_arr_variant,
          .subscript_arg = Value::Int64(10),
          .expected = Value::NullVariant(),
      },
      {
          .test_name = "JsonArrayExceedingIntMaxIndexReturnsSqlNull",
          .variant_arg = json_arr_variant,
          .subscript_arg = Value::Int64(1LL << 32),
          .expected = Value::NullVariant(),
      },
      {
          .test_name = "UnparsedValidJsonObjectExistingKey",
          .variant_arg = unparsed_json_obj_variant,
          .subscript_arg = Value::String("x"),
          .expected = MakeJsonVariant("42"),
      },
      {
          .test_name = "UnparsedValidJsonArrayValidIndex",
          .variant_arg = unparsed_json_arr_variant,
          .subscript_arg = Value::Int64(2),
          .expected = MakeJsonVariant(R"("item")"),
      },
      {
          .test_name = "UnparsedMalformedJsonWithKeyReturnsSqlNull",
          .variant_arg =
              MakeVariant(Value::UnvalidatedJsonString(R"({"a": 100, "b": 2)")),
          .subscript_arg = Value::String("a"),
          .expected = Value::NullVariant(),
      },
      {
          .test_name = "UnparsedMalformedJsonWithIndexReturnsSqlNull",
          .variant_arg = MakeVariant(Value::UnvalidatedJsonString("[100, 2")),
          .subscript_arg = Value::Int64(0),
          .expected = Value::NullVariant(),
      },
  };
}

INSTANTIATE_TEST_SUITE_P(
    VariantSubscriptTests, VariantSubscriptTest,
    ::testing::ValuesIn(GetVariantSubscriptTestCases()),
    [](const ::testing::TestParamInfo<VariantSubscriptTestCase>& info) {
      return info.param.test_name;
    });

TEST(VariantSubscriptFunctionTest,
     UnsupportedSubscriptTypeReturnsInternalError) {
  RegisterBuiltinVariantFunctions();
  LanguageOptions language_options;
  language_options.EnableLanguageFeature(FEATURE_VARIANT_TYPE);
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(std::unique_ptr<BuiltinScalarFunction> fn,
                       BuiltinScalarFunction::CreateValidated(
                           FunctionKind::kVariantSubscript, language_options,
                           types::VariantType(), {}));
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(Value int_variant, MakeVariant(Value::Int64(1)));

  EvaluationContext context((EvaluationOptions()));
  Value result;
  absl::Status status;
  bool success = fn->Eval(/*params=*/{}, {int_variant, Value::Bool(true)},
                          &context, &result, &status);
  EXPECT_FALSE(success);
  EXPECT_EQ(status.code(), absl::StatusCode::kInternal);
  EXPECT_THAT(status.message(),
              testing::HasSubstr("Unsupported subscript type: BOOL"));
}

struct VariantQueryRefImplTestCase {
  std::string test_name;
  absl::StatusOr<Value> variant_arg;
  Value path_arg;
  absl::StatusOr<Value> expected;
};

class VariantQueryRefImplTest
    : public ::testing::TestWithParam<VariantQueryRefImplTestCase> {
 protected:
  static void SetUpTestSuite() { RegisterBuiltinVariantFunctions(); }
};

TEST_P(VariantQueryRefImplTest, EvaluatesVariantQuery) {
  const VariantQueryRefImplTestCase& test_case = GetParam();
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(const Value& variant_arg, test_case.variant_arg);
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(const Value& expected, test_case.expected);
  LanguageOptions language_options;
  language_options.EnableLanguageFeature(FEATURE_VARIANT_TYPE);
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(FunctionKind kind,
                       BuiltinFunctionCatalog::GetKindByName("variant_query"));
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(std::unique_ptr<BuiltinScalarFunction> fn,
                       BuiltinScalarFunction::CreateValidated(
                           kind, language_options, types::VariantType(), {}));

  EvaluationContext context((EvaluationOptions()));
  Value result;
  absl::Status status;
  ASSERT_TRUE(fn->Eval(/*params=*/{}, {variant_arg, test_case.path_arg},
                       &context, &result, &status))
      << status;
  GOOGLESQL_ASSERT_OK(status);
  EXPECT_TRUE(result.type()->IsVariant());
  EXPECT_TRUE(result.Equals(expected))
      << "Actual: " << result.DebugString()
      << ", Expected: " << expected.DebugString();
}

std::vector<VariantQueryRefImplTestCase> GetVariantQueryRefImplTestCases() {
  const absl::StatusOr<Value> json_variant =
      MakeJsonVariant(R"({"a": {"b": [10, null, "hi"]}, "n": null})");
  const Value nested_array_val =
      Value::Array(types::Int64ArrayType(), {Value::Int64(1), Value::Int64(2)});
  const Value inner_struct_val = test_values::Struct({{"x", Value::Int64(42)}});
  const Value struct_variant = test_values::Variant(
      test_values::Struct({{"a", Value::Int64(10)},
                           {"b", Value::String("hello")},
                           {"n", Value::NullInt64()},
                           {"arr", nested_array_val},
                           {"nested_struct", inner_struct_val},
                           {"dup", Value::Int64(1)},
                           {"dup", Value::Int64(2)},
                           {"CaseKey", Value::Int64(100)},
                           {"casekey", Value::Int64(200)},
                           {"", Value::Int64(77)},
                           {"a.b", Value::Int64(88)},
                           {"a b", Value::Int64(99)},
                           {"a\"b", Value::Int64(111)},
                           {"a\\b", Value::Int64(222)}}));
  const Value string_map_variant = test_values::Variant(
      test_values::Map({{Value::NullString(), Value::Int64(999)},
                        {Value::String("a"), Value::Int64(10)},
                        {Value::String("n"), Value::NullInt64()}}));
  googlesql_test::KitchenSinkPB proto_msg;
  proto_msg.set_int64_key_1(123);
  proto_msg.set_int64_key_2(456);
  proto_msg.add_repeated_int64_val(10);
  proto_msg.add_repeated_int64_val(20);
  const Value proto_variant = test_values::Variant(Value::Proto(
      test_values::MakeProtoType(googlesql_test::KitchenSinkPB::descriptor()),
      proto_msg.SerializeAsCord()));
  const Value array_variant = test_values::Variant(
      Value::Array(types::Int64ArrayType(),
                   {Value::Int64(100), Value::NullInt64(), Value::Int64(300)}));
  const Value struct_array_variant =
      test_values::Variant(test_values::Array({inner_struct_val}));
  const Value int_map_variant = test_values::Variant(
      test_values::Map({{Value::Int64(1), Value::Int64(2)}}));
  const Value range_variant =
      test_values::Variant(test_values::Range(Value::Date(1), Value::Date(2)));
  const Value enum_variant = test_values::Variant(Value::Enum(
      test_values::MakeEnumType(googlesql_test::TestEnum_descriptor()), 1));
  const Value int_variant = test_values::Variant(Value::Int64(99));
  const Value unparsed_json_obj_variant =
      test_values::Variant(Value::UnvalidatedJsonString(R"({"x": 42})"));
  const Value unparsed_json_arr_variant = test_values::Variant(
      Value::UnvalidatedJsonString(R"([7, null, "item"])"));
  const Value malformed_json_variant = test_values::Variant(
      Value::UnvalidatedJsonString(R"({"a": 100, "b": 2)"));

  return {
      // JSON cases.
      {
          .test_name = "NestedArrayElement",
          .variant_arg = json_variant,
          .path_arg = Value::String("$.a.b[0]"),
          .expected = MakeJsonVariant("10"),
      },
      {
          .test_name = "NestedArraySubtree",
          .variant_arg = json_variant,
          .path_arg = Value::String("$.a.b"),
          .expected = MakeJsonVariant(R"([10, null, "hi"])"),
      },
      {
          .test_name = "NestedVariantNullElement",
          .variant_arg = json_variant,
          .path_arg = Value::String("$.a.b[1]"),
          .expected = Value::VariantNull(),
      },
      {
          .test_name = "MissingKeyReturnsSqlNull",
          .variant_arg = json_variant,
          .path_arg = Value::String("$.a.missing"),
          .expected = Value::NullVariant(),
      },
      {
          .test_name = "JsonArrayOutOfBoundsReturnsSqlNull",
          .variant_arg = json_variant,
          .path_arg = Value::String("$.a.b[3]"),
          .expected = Value::NullVariant(),
      },
      {
          .test_name = "JsonNavigateIntoScalarReturnsSqlNull",
          .variant_arg = json_variant,
          .path_arg = Value::String("$.a.b[2].foo"),
          .expected = Value::NullVariant(),
      },
      {
          .test_name = "JsonObjectKeyOnArrayReturnsSqlNull",
          .variant_arg = json_variant,
          .path_arg = Value::String("$.a.b.c"),
          .expected = Value::NullVariant(),
      },
      {
          .test_name = "JsonArrayIndexOnObjectReturnsSqlNull",
          .variant_arg = json_variant,
          .path_arg = Value::String("$[0]"),
          .expected = Value::NullVariant(),
      },
      // Variant null vs SQL NULL.
      {
          .test_name = "VariantNullRootReturnsVariantNull",
          .variant_arg = Value::VariantNull(),
          .path_arg = Value::String("$"),
          .expected = Value::VariantNull(),
      },
      {
          .test_name = "JsonNullVariantRootReturnsVariantNull",
          .variant_arg = MakeJsonVariant("null"),
          .path_arg = Value::String("$"),
          .expected = Value::VariantNull(),
      },
      {
          .test_name = "VariantNullFieldAccessReturnsSqlNull",
          .variant_arg = Value::VariantNull(),
          .path_arg = Value::String("$.x"),
          .expected = Value::NullVariant(),
      },
      {
          .test_name = "VariantNullArrayAccessReturnsSqlNull",
          .variant_arg = Value::VariantNull(),
          .path_arg = Value::String("$[0]"),
          .expected = Value::NullVariant(),
      },
      {
          .test_name = "SqlNullVariantRootReturnsSqlNull",
          .variant_arg = Value::NullVariant(),
          .path_arg = Value::String("$"),
          .expected = Value::NullVariant(),
      },
      {
          .test_name = "SqlNullVariantReturnsSqlNull",
          .variant_arg = Value::NullVariant(),
          .path_arg = Value::String("$.a"),
          .expected = Value::NullVariant(),
      },
      {
          .test_name = "TypedSqlNullWrappedInVariantRootReturnsSqlNull",
          .variant_arg = MakeVariant(Value::NullInt64()),
          .path_arg = Value::String("$"),
          .expected = Value::NullVariant(),
      },
      {
          .test_name = "TypedSqlNullWrappedInVariantReturnsSqlNull",
          .variant_arg = MakeVariant(Value::NullInt64()),
          .path_arg = Value::String("$.a"),
          .expected = Value::NullVariant(),
      },
      {
          .test_name = "SqlNullPathReturnsSqlNull",
          .variant_arg = json_variant,
          .path_arg = Value::NullString(),
          .expected = Value::NullVariant(),
      },
      {
          .test_name = "SqlNullVariantAndSqlNullPathReturnsSqlNull",
          .variant_arg = Value::NullVariant(),
          .path_arg = Value::NullString(),
          .expected = Value::NullVariant(),
      },
      // STRUCT cases.
      {
          .test_name = "StructExistingIntField",
          .variant_arg = struct_variant,
          .path_arg = Value::String("$.a"),
          .expected = MakeVariant(Value::Int64(10)),
      },
      {
          .test_name = "StructExistingStringField",
          .variant_arg = struct_variant,
          .path_arg = Value::String("$.b"),
          .expected = MakeVariant(Value::String("hello")),
      },
      {
          .test_name = "StructNullFieldReturnsVariantNull",
          .variant_arg = struct_variant,
          .path_arg = Value::String("$.n"),
          .expected = Value::VariantNull(),
      },
      {
          .test_name = "StructNavigateThroughNullFieldReturnsSqlNull",
          .variant_arg = struct_variant,
          .path_arg = Value::String("$.n.x"),
          .expected = Value::NullVariant(),
      },
      {
          .test_name = "StructArrayField",
          .variant_arg = struct_variant,
          .path_arg = Value::String("$.arr"),
          .expected = MakeVariant(nested_array_val),
      },
      {
          .test_name = "StructNestedArrayElement",
          .variant_arg = struct_variant,
          .path_arg = Value::String("$.arr[1]"),
          .expected = MakeVariant(Value::Int64(2)),
      },
      {
          .test_name = "StructNestedStructField",
          .variant_arg = struct_variant,
          .path_arg = Value::String("$.nested_struct.x"),
          .expected = MakeVariant(Value::Int64(42)),
      },
      {
          .test_name = "StructDuplicateKeyReturnsFirstMatch",
          .variant_arg = struct_variant,
          .path_arg = Value::String("$.dup"),
          .expected = MakeVariant(Value::Int64(1)),
      },
      {
          .test_name = "StructCaseSensitiveKeyUpper",
          .variant_arg = struct_variant,
          .path_arg = Value::String("$.CaseKey"),
          .expected = MakeVariant(Value::Int64(100)),
      },
      {
          .test_name = "StructCaseSensitiveKeyLower",
          .variant_arg = struct_variant,
          .path_arg = Value::String("$.casekey"),
          .expected = MakeVariant(Value::Int64(200)),
      },
      {
          .test_name = "StructUnnamedFieldMatchesQuotedEmptyStringKey",
          .variant_arg = struct_variant,
          .path_arg = Value::String(R"($."")"),
          .expected = MakeVariant(Value::Int64(77)),
      },
      {
          .test_name = "StructQuotedKeyWithDot",
          .variant_arg = struct_variant,
          .path_arg = Value::String(R"($."a.b")"),
          .expected = MakeVariant(Value::Int64(88)),
      },
      {
          .test_name = "StructQuotedKeyWithSpace",
          .variant_arg = struct_variant,
          .path_arg = Value::String(R"($."a b")"),
          .expected = MakeVariant(Value::Int64(99)),
      },
      {
          .test_name = "StructQuotedKeyWithEscapedQuote",
          .variant_arg = struct_variant,
          .path_arg = Value::String(R"($."a\"b")"),
          .expected = MakeVariant(Value::Int64(111)),
      },
      {
          .test_name = "StructQuotedKeyWithBackslash",
          .variant_arg = struct_variant,
          .path_arg = Value::String(R"($."a\b")"),
          .expected = MakeVariant(Value::Int64(222)),
      },
      {
          .test_name = "StructMissingFieldReturnsSqlNull",
          .variant_arg = struct_variant,
          .path_arg = Value::String("$.missing"),
          .expected = Value::NullVariant(),
      },
      {
          .test_name = "StructWithArrayIndexReturnsSqlNull",
          .variant_arg = struct_variant,
          .path_arg = Value::String("$[0]"),
          .expected = Value::NullVariant(),
      },
      // MAP<STRING, V> cases.
      {
          .test_name = "StringMapExistingKeyIgnoresNullMapKey",
          .variant_arg = string_map_variant,
          .path_arg = Value::String("$.a"),
          .expected = MakeVariant(Value::Int64(10)),
      },
      {
          .test_name = "StringMapNullValueReturnsVariantNull",
          .variant_arg = string_map_variant,
          .path_arg = Value::String("$.n"),
          .expected = Value::VariantNull(),
      },
      {
          .test_name = "StringMapMissingKeyReturnsSqlNull",
          .variant_arg = string_map_variant,
          .path_arg = Value::String("$.missing"),
          .expected = Value::NullVariant(),
      },
      {
          .test_name = "StringMapWithArrayIndexReturnsSqlNull",
          .variant_arg = string_map_variant,
          .path_arg = Value::String("$[0]"),
          .expected = Value::NullVariant(),
      },
      // PROTO cases.
      {
          .test_name = "ProtoExistingScalarField",
          .variant_arg = proto_variant,
          .path_arg = Value::String("$.int64_key_1"),
          .expected = MakeVariant(Value::Int64(123)),
      },
      {
          .test_name = "ProtoRepeatedFieldReturnsArrayVariant",
          .variant_arg = proto_variant,
          .path_arg = Value::String("$.repeated_int64_val"),
          .expected = MakeVariant(Value::Array(
              types::Int64ArrayType(), {Value::Int64(10), Value::Int64(20)})),
      },
      {
          .test_name = "ProtoRepeatedFieldElementByIndex",
          .variant_arg = proto_variant,
          .path_arg = Value::String("$.repeated_int64_val[1]"),
          .expected = MakeVariant(Value::Int64(20)),
      },
      {
          .test_name = "ProtoUnsetScalarFieldReturnsDefault",
          .variant_arg = proto_variant,
          .path_arg = Value::String("$.int64_val"),
          .expected = MakeVariant(Value::Int64(0)),
      },
      {
          .test_name = "ProtoUnsetNullableFieldReturnsVariantNull",
          .variant_arg = proto_variant,
          .path_arg = Value::String("$.int_with_no_default_nullable"),
          .expected = Value::VariantNull(),
      },
      {
          .test_name = "ProtoMissingFieldReturnsSqlNull",
          .variant_arg = proto_variant,
          .path_arg = Value::String("$.missing"),
          .expected = Value::NullVariant(),
      },
      {
          .test_name = "ProtoWithArrayIndexReturnsSqlNull",
          .variant_arg = proto_variant,
          .path_arg = Value::String("$[0]"),
          .expected = Value::NullVariant(),
      },
      // ARRAY cases.
      {
          .test_name = "ArrayValidIndex",
          .variant_arg = array_variant,
          .path_arg = Value::String("$[0]"),
          .expected = MakeVariant(Value::Int64(100)),
      },
      {
          .test_name = "ArrayNullElementReturnsVariantNull",
          .variant_arg = array_variant,
          .path_arg = Value::String("$[1]"),
          .expected = Value::VariantNull(),
      },
      {
          .test_name = "ArrayOutOfBoundsIndexReturnsSqlNull",
          .variant_arg = array_variant,
          .path_arg = Value::String("$[5]"),
          .expected = Value::NullVariant(),
      },
      {
          .test_name = "ArrayIndexExceedingIntMaxReturnsSqlNull",
          .variant_arg = array_variant,
          .path_arg = Value::String("$[4294967296]"),
          .expected = Value::NullVariant(),
      },
      {
          .test_name = "ArrayWithObjectKeyReturnsSqlNull",
          .variant_arg = array_variant,
          .path_arg = Value::String("$.a"),
          .expected = Value::NullVariant(),
      },
      {
          .test_name = "ArrayNestedStructElementField",
          .variant_arg = struct_array_variant,
          .path_arg = Value::String("$[0].x"),
          .expected = MakeVariant(Value::Int64(42)),
      },
      {
          .test_name = "ArrayNestedStructElementQuotedField",
          .variant_arg = struct_array_variant,
          .path_arg = Value::String(R"($[0]."x")"),
          .expected = MakeVariant(Value::Int64(42)),
      },
      // Opaque and scalar types (MAP<INT64, INT64>, RANGE<DATE>, ENUM, INT64).
      {
          .test_name = "IntMapRootReturnsSelf",
          .variant_arg = int_map_variant,
          .path_arg = Value::String("$"),
          .expected = int_map_variant,
      },
      {
          .test_name = "IntMapWithKeyReturnsSqlNull",
          .variant_arg = int_map_variant,
          .path_arg = Value::String("$.a"),
          .expected = Value::NullVariant(),
      },
      {
          .test_name = "IntMapWithIndexReturnsSqlNull",
          .variant_arg = int_map_variant,
          .path_arg = Value::String("$[0]"),
          .expected = Value::NullVariant(),
      },
      {
          .test_name = "RangeRootReturnsSelf",
          .variant_arg = range_variant,
          .path_arg = Value::String("$"),
          .expected = range_variant,
      },
      {
          .test_name = "RangeWithKeyReturnsSqlNull",
          .variant_arg = range_variant,
          .path_arg = Value::String("$.start"),
          .expected = Value::NullVariant(),
      },
      {
          .test_name = "RangeWithIndexReturnsSqlNull",
          .variant_arg = range_variant,
          .path_arg = Value::String("$[0]"),
          .expected = Value::NullVariant(),
      },
      {
          .test_name = "EnumRootReturnsSelf",
          .variant_arg = enum_variant,
          .path_arg = Value::String("$"),
          .expected = enum_variant,
      },
      {
          .test_name = "EnumWithKeyReturnsSqlNull",
          .variant_arg = enum_variant,
          .path_arg = Value::String("$.a"),
          .expected = Value::NullVariant(),
      },
      {
          .test_name = "EnumWithIndexReturnsSqlNull",
          .variant_arg = enum_variant,
          .path_arg = Value::String("$[0]"),
          .expected = Value::NullVariant(),
      },
      {
          .test_name = "PrimitiveIntRootReturnsSelf",
          .variant_arg = int_variant,
          .path_arg = Value::String("$"),
          .expected = int_variant,
      },
      {
          .test_name = "PrimitiveIntWithKeyReturnsSqlNull",
          .variant_arg = int_variant,
          .path_arg = Value::String("$.a"),
          .expected = Value::NullVariant(),
      },
      {
          .test_name = "PrimitiveIntWithIndexReturnsSqlNull",
          .variant_arg = int_variant,
          .path_arg = Value::String("$[0]"),
          .expected = Value::NullVariant(),
      },
      // Unvalidated JSON cases.
      {
          .test_name = "UnparsedValidJsonObjectField",
          .variant_arg = unparsed_json_obj_variant,
          .path_arg = Value::String("$.x"),
          .expected = MakeJsonVariant("42"),
      },
      {
          .test_name = "UnparsedValidJsonArrayNullElement",
          .variant_arg = unparsed_json_arr_variant,
          .path_arg = Value::String("$[1]"),
          .expected = Value::VariantNull(),
      },
      {
          .test_name = "UnparsedValidJsonArrayElement",
          .variant_arg = unparsed_json_arr_variant,
          .path_arg = Value::String("$[2]"),
          .expected = MakeJsonVariant(R"("item")"),
      },
      {
          .test_name = "UnparsedMalformedJsonRootReturnsSelf",
          .variant_arg = malformed_json_variant,
          .path_arg = Value::String("$"),
          .expected = malformed_json_variant,
      },
      {
          .test_name = "UnparsedMalformedJsonWithKeyReturnsSqlNull",
          .variant_arg = malformed_json_variant,
          .path_arg = Value::String("$.a"),
          .expected = Value::NullVariant(),
      },
      {
          .test_name = "UnparsedMalformedJsonWithIndexReturnsSqlNull",
          .variant_arg = malformed_json_variant,
          .path_arg = Value::String("$[0]"),
          .expected = Value::NullVariant(),
      },
  };
}

INSTANTIATE_TEST_SUITE_P(
    VariantQueryRefImplTests, VariantQueryRefImplTest,
    ::testing::ValuesIn(GetVariantQueryRefImplTestCases()),
    [](const ::testing::TestParamInfo<VariantQueryRefImplTestCase>& info) {
      return info.param.test_name;
    });

TEST_F(VariantQueryRefImplTest, InvalidPathReturnsError) {
  LanguageOptions language_options;
  language_options.EnableLanguageFeature(FEATURE_VARIANT_TYPE);
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(FunctionKind kind,
                       BuiltinFunctionCatalog::GetKindByName("variant_query"));
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(std::unique_ptr<BuiltinScalarFunction> fn,
                       BuiltinScalarFunction::CreateValidated(
                           kind, language_options, types::VariantType(), {}));
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(Value int_variant, MakeVariant(Value::Int64(1)));
  EvaluationContext context((EvaluationOptions()));
  Value result;
  absl::Status status;
  EXPECT_FALSE(fn->Eval(
      /*params=*/{}, {int_variant, Value::String("invalid")}, &context, &result,
      &status));
  EXPECT_EQ(status.code(), absl::StatusCode::kOutOfRange);

  EXPECT_FALSE(fn->Eval(/*params=*/{},
                        {Value::NullVariant(), Value::String("$$$")}, &context,
                        &result, &status));
  EXPECT_EQ(status.code(), absl::StatusCode::kOutOfRange);
}

TEST_F(VariantQueryRefImplTest,
       ProtoComplexNestedMessageFieldReturnsUnimplemented) {
  LanguageOptions language_options;
  language_options.EnableLanguageFeature(FEATURE_VARIANT_TYPE);
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(FunctionKind kind,
                       BuiltinFunctionCatalog::GetKindByName("variant_query"));
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(std::unique_ptr<BuiltinScalarFunction> fn,
                       BuiltinScalarFunction::CreateValidated(
                           kind, language_options, types::VariantType(), {}));
  googlesql_test::KitchenSinkPB proto_msg;
  proto_msg.set_int64_key_1(1);
  proto_msg.set_int64_key_2(2);
  proto_msg.mutable_nested_value()->set_nested_int64(10);
  const Value proto_variant = test_values::Variant(Value::Proto(
      test_values::MakeProtoType(googlesql_test::KitchenSinkPB::descriptor()),
      proto_msg.SerializeAsCord()));

  EvaluationContext context((EvaluationOptions()));
  Value result;
  absl::Status status;
  EXPECT_FALSE(fn->Eval(
      /*params=*/{}, {proto_variant, Value::String("$.nested_value")}, &context,
      &result, &status));
  EXPECT_EQ(status.code(), absl::StatusCode::kUnimplemented);

  GOOGLESQL_ASSERT_OK_AND_ASSIGN(std::unique_ptr<ValueExpr> variant_expr,
                       ConstExpr::Create(proto_variant));
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(std::unique_ptr<ValueExpr> path_expr,
                       ConstExpr::Create(Value::String("$.nested_value")));
  std::vector<std::unique_ptr<AlgebraArg>> args;
  args.push_back(std::make_unique<ExprArg>(std::move(variant_expr)));
  args.push_back(std::make_unique<ExprArg>(std::move(path_expr)));
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<ScalarFunctionCallExpr> safe_call_expr,
      BuiltinScalarFunction::CreateCall(
          kind, language_options, types::VariantType(), std::move(args),
          ResolvedFunctionCallBase::SAFE_ERROR_MODE));
  TupleSlot slot;
  VirtualTupleSlot vslot(&slot);
  status = absl::OkStatus();
  EXPECT_FALSE(safe_call_expr->Eval(/*params=*/{}, &context, &vslot, &status));
  EXPECT_EQ(status.code(), absl::StatusCode::kUnimplemented);
}

TEST_F(VariantQueryRefImplTest, CreateCallFailsWhenVariantFeatureDisabled) {
  LanguageOptions disabled_options;
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(FunctionKind kind,
                       BuiltinFunctionCatalog::GetKindByName("variant_query"));
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(std::unique_ptr<ValueExpr> variant_expr,
                       ConstExpr::Create(Value::VariantNull()));
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(std::unique_ptr<ValueExpr> path_expr,
                       ConstExpr::Create(Value::String("$")));
  std::vector<std::unique_ptr<AlgebraArg>> args;
  args.push_back(std::make_unique<ExprArg>(std::move(variant_expr)));
  args.push_back(std::make_unique<ExprArg>(std::move(path_expr)));
  EXPECT_THAT(
      BuiltinScalarFunction::CreateCall(kind, disabled_options,
                                        types::VariantType(), std::move(args)),
      StatusIs(absl::StatusCode::kOutOfRange));
}

TEST_F(VariantQueryRefImplTest, CreateCallSafeErrorModeSuppressesInvalidPath) {
  LanguageOptions language_options;
  language_options.EnableLanguageFeature(FEATURE_VARIANT_TYPE);
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(FunctionKind kind,
                       BuiltinFunctionCatalog::GetKindByName("variant_query"));
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(std::unique_ptr<ValueExpr> variant_expr,
                       ConstExpr::Create(Value::VariantNull()));
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(std::unique_ptr<ValueExpr> path_expr,
                       ConstExpr::Create(Value::String("invalid")));
  std::vector<std::unique_ptr<AlgebraArg>> args;
  args.push_back(std::make_unique<ExprArg>(std::move(variant_expr)));
  args.push_back(std::make_unique<ExprArg>(std::move(path_expr)));
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<ScalarFunctionCallExpr> call_expr,
      BuiltinScalarFunction::CreateCall(
          kind, language_options, types::VariantType(), std::move(args),
          ResolvedFunctionCallBase::SAFE_ERROR_MODE));

  EvaluationContext context((EvaluationOptions()));
  TupleSlot slot;
  VirtualTupleSlot vslot(&slot);
  absl::Status status;
  ASSERT_TRUE(call_expr->Eval(/*params=*/{}, &context, &vslot, &status))
      << status;
  GOOGLESQL_ASSERT_OK(status);
  EXPECT_TRUE(slot.value().Equals(Value::NullVariant()));
}

TEST_F(VariantQueryRefImplTest,
       IgnoresJsonPathLaxAndWildcardLanguageFeaturesOnContext) {
  LanguageOptions language_options;
  language_options.EnableLanguageFeature(FEATURE_VARIANT_TYPE);
  language_options.EnableLanguageFeature(FEATURE_JSON_QUERY_LAX);
  language_options.EnableLanguageFeature(
      FEATURE_JSONPATH_WILDCARDS_AND_DESCENDANT);
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(FunctionKind kind,
                       BuiltinFunctionCatalog::GetKindByName("variant_query"));
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(std::unique_ptr<BuiltinScalarFunction> fn,
                       BuiltinScalarFunction::CreateValidated(
                           kind, language_options, types::VariantType(), {}));
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(Value json_variant, MakeJsonVariant(R"({"a": [1, 2]})"));

  EvaluationContext context((EvaluationOptions()));
  context.SetLanguageOptions(language_options);
  for (absl::string_view unsupported_path :
       {"", "a", ".a", "strict $", "strict $.a", "lax $", "lax $.a",
        "recursive $.a", "lax recursive $.a", "$.*", "$.a.*", "$[*]", "$.a[*]",
        "$..a", "$..*", "$..[0]", "$['a']", "$[-1]"}) {
    Value result;
    absl::Status status;
    EXPECT_FALSE(fn->Eval(/*params=*/{},
                          {json_variant, Value::String(unsupported_path)},
                          &context, &result, &status))
        << unsupported_path;
    EXPECT_EQ(status.code(), absl::StatusCode::kOutOfRange) << unsupported_path;
  }
}

TEST_F(VariantQueryRefImplTest, RetCheckRejectsInvalidArguments) {
  LanguageOptions language_options;
  language_options.EnableLanguageFeature(FEATURE_VARIANT_TYPE);
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(FunctionKind kind,
                       BuiltinFunctionCatalog::GetKindByName("variant_query"));
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(std::unique_ptr<BuiltinScalarFunction> fn,
                       BuiltinScalarFunction::CreateValidated(
                           kind, language_options, types::VariantType(), {}));
  EvaluationContext context((EvaluationOptions()));
  Value result;
  absl::Status status;

  EXPECT_FALSE(fn->Eval(/*params=*/{}, {Value::VariantNull()}, &context,
                        &result, &status));
  EXPECT_EQ(status.code(), absl::StatusCode::kInternal);

  status = absl::OkStatus();
  EXPECT_FALSE(fn->Eval(/*params=*/{}, {Value::Int64(1), Value::String("$")},
                        &context, &result, &status));
  EXPECT_EQ(status.code(), absl::StatusCode::kInternal);

  status = absl::OkStatus();
  EXPECT_FALSE(fn->Eval(/*params=*/{}, {Value::VariantNull(), Value::Int64(0)},
                        &context, &result, &status));
  EXPECT_EQ(status.code(), absl::StatusCode::kInternal);
}

TEST_F(VariantQueryRefImplTest,
       EvaluatesPreparedExpressionWithImplicitCoercion) {
  AnalyzerOptions analyzer_options;
  analyzer_options.mutable_language()->EnableLanguageFeature(
      FEATURE_VARIANT_TYPE);
  PreparedExpressionLite struct_expr("VARIANT_QUERY(STRUCT(10 AS a), '$.a')");
  GOOGLESQL_ASSERT_OK(struct_expr.Prepare(analyzer_options));
  EXPECT_THAT(struct_expr.Execute(),
              IsOkAndHolds(test_values::Variant(Value::Int64(10))));

  PreparedExpressionLite array_expr("VARIANT_QUERY([10, 20], '$[1]')");
  GOOGLESQL_ASSERT_OK(array_expr.Prepare(analyzer_options));
  EXPECT_THAT(array_expr.Execute(),
              IsOkAndHolds(test_values::Variant(Value::Int64(20))));
}

TEST_F(VariantQueryRefImplTest, EvaluatesSafePreparedExpressionOnInvalidPath) {
  AnalyzerOptions analyzer_options;
  analyzer_options.mutable_language()->EnableLanguageFeature(
      FEATURE_VARIANT_TYPE);
  analyzer_options.mutable_language()->EnableLanguageFeature(
      FEATURE_SAFE_FUNCTION_CALL);
  PreparedExpressionLite safe_expr(
      "SAFE.VARIANT_QUERY(CAST(1 AS VARIANT), 'invalid')");
  GOOGLESQL_ASSERT_OK(safe_expr.Prepare(analyzer_options));
  EXPECT_THAT(safe_expr.Execute(), IsOkAndHolds(Value::NullVariant()));
}

TEST_F(VariantQueryRefImplTest, EvaluatesPreparedExpressionWithQueryConstPath) {
  AnalyzerOptions analyzer_options;
  analyzer_options.mutable_language()->EnableLanguageFeature(
      FEATURE_VARIANT_TYPE);
  GOOGLESQL_ASSERT_OK(
      analyzer_options.AddQueryParameter("path_param", types::StringType()));
  PreparedExpressionLite concat_expr(
      "VARIANT_QUERY(CAST(STRUCT(10 AS a) AS VARIANT), CONCAT('$', '.a'))");
  GOOGLESQL_ASSERT_OK(concat_expr.Prepare(analyzer_options));
  EXPECT_THAT(concat_expr.Execute(),
              IsOkAndHolds(test_values::Variant(Value::Int64(10))));

  PreparedExpressionLite param_expr(
      "VARIANT_QUERY(CAST(STRUCT(10 AS a) AS VARIANT), @path_param)");
  GOOGLESQL_ASSERT_OK(param_expr.Prepare(analyzer_options));
  EXPECT_THAT(
      param_expr.Execute(/*columns=*/{},
                         /*parameters=*/{{"path_param", Value::String("$.a")}}),
      IsOkAndHolds(test_values::Variant(Value::Int64(10))));
  EXPECT_THAT(
      param_expr.Execute(/*columns=*/{},
                         /*parameters=*/{{"path_param", Value::NullString()}}),
      IsOkAndHolds(Value::NullVariant()));
}

struct VariantArrayIndexingDeterminismTestCase {
  std::string test_name;
  bool is_variant_query = false;
  Value variant_arg;
  Value index_or_path_arg;
  Value expected_result;
  bool expected_deterministic;
};

class VariantArrayIndexingDeterminismTest
    : public testing::TestWithParam<VariantArrayIndexingDeterminismTestCase> {
 protected:
  static void SetUpTestSuite() { RegisterBuiltinVariantFunctions(); }
};

TEST_P(VariantArrayIndexingDeterminismTest, TracksDeterminism) {
  const VariantArrayIndexingDeterminismTestCase& test_case = GetParam();
  LanguageOptions language_options;
  language_options.EnableLanguageFeature(FEATURE_VARIANT_TYPE);
  FunctionKind kind = FunctionKind::kVariantSubscript;
  if (test_case.is_variant_query) {
    GOOGLESQL_ASSERT_OK_AND_ASSIGN(
        kind, BuiltinFunctionCatalog::GetKindByName("variant_query"));
  }
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(std::unique_ptr<BuiltinScalarFunction> fn,
                       BuiltinScalarFunction::CreateValidated(
                           kind, language_options, types::VariantType(), {}));

  EvaluationContext context((EvaluationOptions()));
  Value result;
  absl::Status status;
  ASSERT_TRUE(fn->Eval(/*params=*/{},
                       {test_case.variant_arg, test_case.index_or_path_arg},
                       &context, &result, &status))
      << status;
  GOOGLESQL_ASSERT_OK(status);
  EXPECT_EQ(result, test_case.expected_result);
  EXPECT_EQ(context.IsDeterministicOutput(), test_case.expected_deterministic);
}

std::vector<VariantArrayIndexingDeterminismTestCase>
GetVariantArrayIndexingDeterminismTestCases() {
  const Value unordered_array = InternalValue::ArrayNotChecked(
      types::Int64ArrayType(), InternalValue::kIgnoresOrder,
      {Value::Int64(10), Value::Int64(20)});
  const Value unordered_variant = test_values::Variant(unordered_array);
  const Value ordered_variant =
      test_values::Variant(InternalValue::ArrayNotChecked(
          types::Int64ArrayType(), InternalValue::kPreservesOrder,
          {Value::Int64(10), Value::Int64(20)}));
  const Value single_elem_unordered_variant =
      test_values::Variant(InternalValue::ArrayNotChecked(
          types::Int64ArrayType(), InternalValue::kIgnoresOrder,
          {Value::Int64(10)}));
  const Value unordered_json_array_variant =
      test_values::Variant(InternalValue::ArrayNotChecked(
          types::JsonArrayType(), InternalValue::kIgnoresOrder,
          {Value::UnvalidatedJsonString(R"({"a": 1})"),
           Value::UnvalidatedJsonString(R"({"b": 2})")}));
  const Value json_array_variant =
      test_values::Variant(Value::UnvalidatedJsonString("[10, 20]"));
  const Value struct_with_unordered_array_variant =
      test_values::Variant(Value::Struct(
          test_values::MakeStructType({{"arr", types::Int64ArrayType()}}),
          {unordered_array}));

  return {
      {
          .test_name = "UnorderedArraySubscriptInBoundsIsNonDeterministic",
          .variant_arg = unordered_variant,
          .index_or_path_arg = Value::Int64(0),
          .expected_result = test_values::Variant(Value::Int64(10)),
          .expected_deterministic = false,
      },
      {
          .test_name = "UnorderedArraySubscriptOutOfBoundsIsDeterministic",
          .variant_arg = unordered_variant,
          .index_or_path_arg = Value::Int64(5),
          .expected_result = Value::NullVariant(),
          .expected_deterministic = true,
      },
      {
          .test_name = "UnorderedArrayVariantQueryInBoundsIsNonDeterministic",
          .is_variant_query = true,
          .variant_arg = unordered_variant,
          .index_or_path_arg = Value::String("$[0]"),
          .expected_result = test_values::Variant(Value::Int64(10)),
          .expected_deterministic = false,
      },
      {
          .test_name = "UnorderedArrayVariantQueryRootIsDeterministic",
          .is_variant_query = true,
          .variant_arg = unordered_variant,
          .index_or_path_arg = Value::String("$"),
          .expected_result = unordered_variant,
          .expected_deterministic = true,
      },
      {
          .test_name = "UnorderedArrayVariantQueryOutOfBoundsIsDeterministic",
          .is_variant_query = true,
          .variant_arg = unordered_variant,
          .index_or_path_arg = Value::String("$[5]"),
          .expected_result = Value::NullVariant(),
          .expected_deterministic = true,
      },
      {
          .test_name = "OrderedArraySubscriptInBoundsIsDeterministic",
          .variant_arg = ordered_variant,
          .index_or_path_arg = Value::Int64(0),
          .expected_result = test_values::Variant(Value::Int64(10)),
          .expected_deterministic = true,
      },
      {
          .test_name = "OrderedArrayVariantQueryInBoundsIsDeterministic",
          .is_variant_query = true,
          .variant_arg = ordered_variant,
          .index_or_path_arg = Value::String("$[0]"),
          .expected_result = test_values::Variant(Value::Int64(10)),
          .expected_deterministic = true,
      },
      {
          .test_name =
              "SingleElementUnorderedArraySubscriptInBoundsIsDeterministic",
          .variant_arg = single_elem_unordered_variant,
          .index_or_path_arg = Value::Int64(0),
          .expected_result = test_values::Variant(Value::Int64(10)),
          .expected_deterministic = true,
      },
      {
          .test_name =
              "SingleElementUnorderedArrayVariantQueryInBoundsIsDeterministic",
          .is_variant_query = true,
          .variant_arg = single_elem_unordered_variant,
          .index_or_path_arg = Value::String("$[0]"),
          .expected_result = test_values::Variant(Value::Int64(10)),
          .expected_deterministic = true,
      },
      {
          .test_name = "UnorderedArrayFollowedByMissingKeyIsNonDeterministic",
          .is_variant_query = true,
          .variant_arg = unordered_json_array_variant,
          .index_or_path_arg = Value::String("$[0].b"),
          .expected_result = Value::NullVariant(),
          .expected_deterministic = false,
      },
      {
          .test_name = "JsonArraySubscriptInBoundsIsDeterministic",
          .variant_arg = json_array_variant,
          .index_or_path_arg = Value::Int64(0),
          .expected_result =
              test_values::Variant(Value::Json(JSONValue(int64_t{10}))),
          .expected_deterministic = true,
      },
      {
          .test_name = "StructWithUnorderedArrayVariantQueryIsNonDeterministic",
          .is_variant_query = true,
          .variant_arg = struct_with_unordered_array_variant,
          .index_or_path_arg = Value::String("$.arr[0]"),
          .expected_result = test_values::Variant(Value::Int64(10)),
          .expected_deterministic = false,
      },
  };
}

INSTANTIATE_TEST_SUITE_P(
    VariantArrayIndexingDeterminismTests, VariantArrayIndexingDeterminismTest,
    testing::ValuesIn(GetVariantArrayIndexingDeterminismTestCases()),
    [](const testing::TestParamInfo<VariantArrayIndexingDeterminismTestCase>&
           info) { return info.param.test_name; });

TEST_F(VariantArrayIndexingDeterminismTest,
       SetsNonDeterministicOnExtractEvenIfLaterStepFails) {
  LanguageOptions language_options;
  language_options.EnableLanguageFeature(FEATURE_VARIANT_TYPE);
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(FunctionKind kind,
                       BuiltinFunctionCatalog::GetKindByName("variant_query"));
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(std::unique_ptr<BuiltinScalarFunction> fn,
                       BuiltinScalarFunction::CreateValidated(
                           kind, language_options, types::VariantType(), {}));

  googlesql_test::KitchenSinkPB proto_msg;
  proto_msg.set_int64_key_1(1);
  proto_msg.set_int64_key_2(2);
  proto_msg.mutable_nested_value()->set_nested_int64(10);
  const ProtoType* proto_type =
      test_values::MakeProtoType(googlesql_test::KitchenSinkPB::descriptor());
  const Value proto_val = Value::Proto(proto_type, proto_msg.SerializeAsCord());
  const Value unordered_proto_array =
      test_values::Variant(InternalValue::ArrayNotChecked(
          test_values::MakeArrayType(proto_type), InternalValue::kIgnoresOrder,
          {proto_val, proto_val}));

  EvaluationContext context((EvaluationOptions()));
  Value result;
  absl::Status status;
  EXPECT_FALSE(
      fn->Eval(/*params=*/{},
               {unordered_proto_array, Value::String("$[0].nested_value")},
               &context, &result, &status));
  EXPECT_EQ(status.code(), absl::StatusCode::kUnimplemented);
  EXPECT_FALSE(context.IsDeterministicOutput());
}

absl::StatusOr<std::unique_ptr<BuiltinScalarFunction>>
CreateVariantQueryStringFunction(const LanguageOptions& language_options) {
  GOOGLESQL_ASSIGN_OR_RETURN(FunctionKind fn_kind, BuiltinFunctionCatalog::GetKindByName(
                                             "variant_query_string"));
  return BuiltinScalarFunction::CreateValidated(fn_kind, language_options,
                                                types::StringType(), {});
}

struct VariantQueryStringRefImplTestCase {
  std::string test_name;
  absl::StatusOr<Value> variant_arg;
  Value path_arg;
  Value expected_result;
};

class VariantQueryStringRefImplTest
    : public ::testing::TestWithParam<VariantQueryStringRefImplTestCase> {
 protected:
  static void SetUpTestSuite() { RegisterBuiltinVariantFunctions(); }
};

TEST_P(VariantQueryStringRefImplTest, EvaluatesVariantQueryString) {
  const VariantQueryStringRefImplTestCase& test_case = GetParam();
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(const Value& variant_arg, test_case.variant_arg);
  LanguageOptions language_options;
  language_options.EnableLanguageFeature(FEATURE_VARIANT_TYPE);
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(std::unique_ptr<BuiltinScalarFunction> fn,
                       CreateVariantQueryStringFunction(language_options));

  EvaluationContext context((EvaluationOptions()));
  context.SetLanguageOptions(language_options);
  context.SetDefaultTimeZone(absl::UTCTimeZone());
  Value result;
  absl::Status status;
  ASSERT_TRUE(fn->Eval(/*params=*/{}, {variant_arg, test_case.path_arg},
                       &context, &result, &status))
      << status;
  GOOGLESQL_ASSERT_OK(status);
  EXPECT_TRUE(result.type()->IsString());
  EXPECT_TRUE(result.Equals(test_case.expected_result))
      << "Actual: " << result.DebugString()
      << ", Expected: " << test_case.expected_result.DebugString();
}

std::vector<VariantQueryStringRefImplTestCase>
GetVariantQueryStringRefImplTestCases() {
  const Value nested_array_val =
      Value::Array(types::Int64ArrayType(), {Value::Int64(1), Value::Int64(2)});
  const Value struct_variant = test_values::Variant(
      test_values::Struct({{"str", Value::String("Alice")},
                           {"num", Value::Int64(95)},
                           {"flag", Value::Bool(true)},
                           {"dt", Value::Date(18628)},
                           {"null_field", Value::NullString()},
                           {"arr", nested_array_val},
                           {"dup", Value::String("first")},
                           {"dup", Value::String("second")},
                           {"CaseKey", Value::String("upper")},
                           {"casekey", Value::String("lower")},
                           {"", Value::String("anon")}}));
  const Value string_map_variant = test_values::Variant(
      test_values::Map({{Value::NullString(), Value::String("ignored")},
                        {Value::String("k"), Value::String("v")}}));
  googlesql_test::KitchenSinkPB proto_msg;
  proto_msg.set_int64_key_1(1);
  proto_msg.set_int64_key_2(2);
  proto_msg.set_string_val("proto_str");
  proto_msg.add_repeated_int64_val(10);
  proto_msg.add_repeated_int64_val(20);
  const Value proto_variant = test_values::Variant(Value::Proto(
      test_values::MakeProtoType(googlesql_test::KitchenSinkPB::descriptor()),
      proto_msg.SerializeAsCord()));
  const absl::StatusOr<Value> json_variant = MakeJsonVariant(
      R"({"name": "Bob", "score": 42, "uint_big": 18446744073709551615, )"
      R"("ratio": 1.5, "active": false, "empty": null, )"
      R"("arr": [10, null, "hi"], "obj": {"k": "v"}})");
  const Value range_variant = test_values::Variant(
      test_values::Range(Value::Date(18628), Value::Date(18637)));
  const Value enum_variant = test_values::Variant(Value::Enum(
      test_values::MakeEnumType(googlesql_test::TestEnum_descriptor()),
      googlesql_test::TESTENUM1));

  return {
      // Nulls.
      {
          .test_name = "RootSqlNullVariantReturnsNullString",
          .variant_arg = Value::NullVariant(),
          .path_arg = Value::String("$"),
          .expected_result = Value::NullString(),
      },
      {
          .test_name = "TypedSqlNullVariantReturnsNullString",
          .variant_arg = MakeVariant(Value::NullInt64()),
          .path_arg = Value::String("$"),
          .expected_result = Value::NullString(),
      },
      {
          .test_name = "SqlNullVariantWithSubPathReturnsNullString",
          .variant_arg = Value::NullVariant(),
          .path_arg = Value::String("$.a"),
          .expected_result = Value::NullString(),
      },
      {
          .test_name = "SqlNullPathReturnsNullString",
          .variant_arg = json_variant,
          .path_arg = Value::NullString(),
          .expected_result = Value::NullString(),
      },
      {
          .test_name = "RootVariantNullReturnsNullString",
          .variant_arg = Value::VariantNull(),
          .path_arg = Value::String("$"),
          .expected_result = Value::NullString(),
      },
      // Supported SQL scalars.
      {
          .test_name = "ScalarStringUnquoted",
          .variant_arg = MakeVariant(Value::String("hello \"world\"")),
          .path_arg = Value::String("$"),
          .expected_result = Value::String("hello \"world\""),
      },
      {
          .test_name = "ScalarBool",
          .variant_arg = MakeVariant(Value::Bool(true)),
          .path_arg = Value::String("$"),
          .expected_result = Value::String("true"),
      },
      {
          .test_name = "ScalarInt32",
          .variant_arg = MakeVariant(Value::Int32(-7)),
          .path_arg = Value::String("$"),
          .expected_result = Value::String("-7"),
      },
      {
          .test_name = "ScalarInt64",
          .variant_arg = MakeVariant(Value::Int64(123)),
          .path_arg = Value::String("$"),
          .expected_result = Value::String("123"),
      },
      {
          .test_name = "ScalarUint32",
          .variant_arg = MakeVariant(Value::Uint32(45)),
          .path_arg = Value::String("$"),
          .expected_result = Value::String("45"),
      },
      {
          .test_name = "ScalarUint64",
          .variant_arg = MakeVariant(Value::Uint64(18446744073709551615ULL)),
          .path_arg = Value::String("$"),
          .expected_result = Value::String("18446744073709551615"),
      },
      {
          .test_name = "ScalarFloat",
          .variant_arg = MakeVariant(Value::Float(1.5f)),
          .path_arg = Value::String("$"),
          .expected_result = Value::String("1.5"),
      },
      {
          .test_name = "ScalarDouble",
          .variant_arg = MakeVariant(Value::Double(2.5)),
          .path_arg = Value::String("$"),
          .expected_result = Value::String("2.5"),
      },
      {
          .test_name = "ScalarNegativeZeroCanonicalized",
          .variant_arg = MakeVariant(Value::Double(-0.0)),
          .path_arg = Value::String("$"),
          .expected_result = Value::String("0"),
      },
      {
          .test_name = "ScalarNumeric",
          .variant_arg =
              MakeVariant(Value::Numeric(NumericValue(int64_t{123}))),
          .path_arg = Value::String("$"),
          .expected_result = Value::String("123"),
      },
      {
          .test_name = "ScalarBigNumeric",
          .variant_arg =
              MakeVariant(Value::BigNumeric(BigNumericValue(int64_t{456}))),
          .path_arg = Value::String("$"),
          .expected_result = Value::String("456"),
      },
      {
          .test_name = "ScalarDate",
          .variant_arg = MakeVariant(Value::Date(18628)),
          .path_arg = Value::String("$"),
          .expected_result = Value::String("2021-01-01"),
      },
      {
          .test_name = "ScalarTime",
          .variant_arg = MakeVariant(Value::Time(TimeValue::FromHMSAndMicros(
              /*hour=*/12, /*minute=*/30, /*second=*/0, /*microsecond=*/0))),
          .path_arg = Value::String("$"),
          .expected_result = Value::String("12:30:00"),
      },
      {
          .test_name = "ScalarDatetime",
          .variant_arg =
              MakeVariant(Value::Datetime(DatetimeValue::FromYMDHMSAndMicros(
                  /*year=*/2026, /*month=*/1, /*day=*/2, /*hour=*/3,
                  /*minute=*/4, /*second=*/5, /*microsecond=*/0))),
          .path_arg = Value::String("$"),
          .expected_result = Value::String("2026-01-02 03:04:05"),
      },
      {
          .test_name = "ScalarTimestampUtc",
          .variant_arg = MakeVariant(Value::TimestampFromUnixMicros(0)),
          .path_arg = Value::String("$"),
          .expected_result = Value::String("1970-01-01 00:00:00+00"),
      },
      {
          .test_name = "ScalarInterval",
          .variant_arg = MakeVariant(Value::Interval(IntervalValue())),
          .path_arg = Value::String("$"),
          .expected_result = Value::String("0-0 0 0:0:0"),
      },
      {
          .test_name = "ScalarEnum",
          .variant_arg = enum_variant,
          .path_arg = Value::String("$"),
          .expected_result = Value::String("TESTENUM1"),
      },
      {
          .test_name = "ScalarUuid",
          .variant_arg = MakeVariant(Value::Uuid(UuidValue::FromPackedInt(0))),
          .path_arg = Value::String("$"),
          .expected_result =
              Value::String("00000000-0000-0000-0000-000000000000"),
      },
      // STRUCT, MAP<STRING, V>, and PROTO navigation.
      {
          .test_name = "StructStringField",
          .variant_arg = struct_variant,
          .path_arg = Value::String("$.str"),
          .expected_result = Value::String("Alice"),
      },
      {
          .test_name = "StructInt64Field",
          .variant_arg = struct_variant,
          .path_arg = Value::String("$.num"),
          .expected_result = Value::String("95"),
      },
      {
          .test_name = "StructBoolField",
          .variant_arg = struct_variant,
          .path_arg = Value::String("$.flag"),
          .expected_result = Value::String("true"),
      },
      {
          .test_name = "StructDateField",
          .variant_arg = struct_variant,
          .path_arg = Value::String("$.dt"),
          .expected_result = Value::String("2021-01-01"),
      },
      {
          .test_name = "StructArrayFieldElement",
          .variant_arg = struct_variant,
          .path_arg = Value::String("$.arr[1]"),
          .expected_result = Value::String("2"),
      },
      {
          .test_name = "StructDuplicateFieldReturnsFirstMatch",
          .variant_arg = struct_variant,
          .path_arg = Value::String("$.dup"),
          .expected_result = Value::String("first"),
      },
      {
          .test_name = "StructCaseSensitiveKeys",
          .variant_arg = struct_variant,
          .path_arg = Value::String("$.casekey"),
          .expected_result = Value::String("lower"),
      },
      {
          .test_name = "StructUnnamedField",
          .variant_arg = struct_variant,
          .path_arg = Value::String(R"($."")"),
          .expected_result = Value::String("anon"),
      },
      {
          .test_name = "StructNullFieldReturnsNullString",
          .variant_arg = struct_variant,
          .path_arg = Value::String("$.null_field"),
          .expected_result = Value::NullString(),
      },
      {
          .test_name = "StructMissingFieldReturnsNullString",
          .variant_arg = struct_variant,
          .path_arg = Value::String("$.missing"),
          .expected_result = Value::NullString(),
      },
      {
          .test_name = "StructRootReturnsNullString",
          .variant_arg = struct_variant,
          .path_arg = Value::String("$"),
          .expected_result = Value::NullString(),
      },
      {
          .test_name = "StringMapField",
          .variant_arg = string_map_variant,
          .path_arg = Value::String("$.k"),
          .expected_result = Value::String("v"),
      },
      {
          .test_name = "ProtoStringField",
          .variant_arg = proto_variant,
          .path_arg = Value::String("$.string_val"),
          .expected_result = Value::String("proto_str"),
      },
      {
          .test_name = "ProtoRepeatedFieldElement",
          .variant_arg = proto_variant,
          .path_arg = Value::String("$.repeated_int64_val[1]"),
          .expected_result = Value::String("20"),
      },
      {
          .test_name = "ProtoRepeatedFieldReturnsNullString",
          .variant_arg = proto_variant,
          .path_arg = Value::String("$.repeated_int64_val"),
          .expected_result = Value::NullString(),
      },
      // JSON and unvalidated JSON cases.
      {
          .test_name = "JsonStringFieldUnquoted",
          .variant_arg = json_variant,
          .path_arg = Value::String("$.name"),
          .expected_result = Value::String("Bob"),
      },
      {
          .test_name = "JsonIntField",
          .variant_arg = json_variant,
          .path_arg = Value::String("$.score"),
          .expected_result = Value::String("42"),
      },
      {
          .test_name = "JsonUint64Field",
          .variant_arg = json_variant,
          .path_arg = Value::String("$.uint_big"),
          .expected_result = Value::String("18446744073709551615"),
      },
      {
          .test_name = "JsonDoubleField",
          .variant_arg = json_variant,
          .path_arg = Value::String("$.ratio"),
          .expected_result = Value::String("1.5"),
      },
      {
          .test_name = "JsonBoolField",
          .variant_arg = json_variant,
          .path_arg = Value::String("$.active"),
          .expected_result = Value::String("false"),
      },
      {
          .test_name = "JsonNullFieldReturnsNullString",
          .variant_arg = json_variant,
          .path_arg = Value::String("$.empty"),
          .expected_result = Value::NullString(),
      },
      {
          .test_name = "JsonArrayTargetReturnsNullString",
          .variant_arg = json_variant,
          .path_arg = Value::String("$.arr"),
          .expected_result = Value::NullString(),
      },
      {
          .test_name = "JsonObjectTargetReturnsNullString",
          .variant_arg = json_variant,
          .path_arg = Value::String("$.obj"),
          .expected_result = Value::NullString(),
      },
      {
          .test_name = "JsonArrayScalarElement",
          .variant_arg = json_variant,
          .path_arg = Value::String("$.arr[2]"),
          .expected_result = Value::String("hi"),
      },
      {
          .test_name = "JsonArrayNullElementReturnsNullString",
          .variant_arg = json_variant,
          .path_arg = Value::String("$.arr[1]"),
          .expected_result = Value::NullString(),
      },
      {
          .test_name = "ValidUnvalidatedJsonStringField",
          .variant_arg =
              MakeVariant(Value::UnvalidatedJsonString(R"({"k": "val"})")),
          .path_arg = Value::String("$.k"),
          .expected_result = Value::String("val"),
      },
      {
          .test_name = "ValidUnvalidatedJsonScalarRoot",
          .variant_arg = MakeVariant(Value::UnvalidatedJsonString("42")),
          .path_arg = Value::String("$"),
          .expected_result = Value::String("42"),
      },
      // Unsupported non-container types -> SQL NULL STRING.
      {
          .test_name = "BytesReturnsNullString",
          .variant_arg = MakeVariant(Value::Bytes("abc")),
          .path_arg = Value::String("$"),
          .expected_result = Value::NullString(),
      },
      {
          .test_name = "InvalidUtf8BytesReturnsNullString",
          .variant_arg = MakeVariant(Value::Bytes("\xff\xfe")),
          .path_arg = Value::String("$"),
          .expected_result = Value::NullString(),
      },
      {
          .test_name = "RangeReturnsNullString",
          .variant_arg = range_variant,
          .path_arg = Value::String("$"),
          .expected_result = Value::NullString(),
      },
      {
          .test_name = "NonStringKeyedMapReturnsNullString",
          .variant_arg = MakeVariant(
              test_values::Map({{Value::Int64(1), Value::String("val")}})),
          .path_arg = Value::String("$"),
          .expected_result = Value::NullString(),
      },
      {
          .test_name = "TokenListReturnsNullString",
          .variant_arg = MakeVariant(Value::TokenList(tokens::TokenList())),
          .path_arg = Value::String("$"),
          .expected_result = Value::NullString(),
      },
  };
}

INSTANTIATE_TEST_SUITE_P(
    VariantQueryStringRefImplTests, VariantQueryStringRefImplTest,
    ::testing::ValuesIn(GetVariantQueryStringRefImplTestCases()),
    [](const ::testing::TestParamInfo<VariantQueryStringRefImplTestCase>&
           info) { return info.param.test_name; });

TEST_F(VariantQueryStringRefImplTest, SingleArgumentUsesRootPath) {
  LanguageOptions language_options;
  language_options.EnableLanguageFeature(FEATURE_VARIANT_TYPE);
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(std::unique_ptr<BuiltinScalarFunction> fn,
                       CreateVariantQueryStringFunction(language_options));
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(Value int_variant, MakeVariant(Value::Int64(99)));
  EvaluationContext context((EvaluationOptions()));
  context.SetLanguageOptions(language_options);
  Value result;
  absl::Status status;
  ASSERT_TRUE(
      fn->Eval(/*params=*/{}, {int_variant}, &context, &result, &status))
      << status;
  GOOGLESQL_ASSERT_OK(status);
  EXPECT_EQ(result, Value::String("99"));
}

TEST_F(VariantQueryStringRefImplTest, InvalidPathReturnsOutOfRange) {
  LanguageOptions language_options;
  language_options.EnableLanguageFeature(FEATURE_VARIANT_TYPE);
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(std::unique_ptr<BuiltinScalarFunction> fn,
                       CreateVariantQueryStringFunction(language_options));
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(Value int_variant, MakeVariant(Value::Int64(1)));
  EvaluationContext context((EvaluationOptions()));
  context.SetLanguageOptions(language_options);
  Value result;
  absl::Status status;
  EXPECT_FALSE(fn->Eval(/*params=*/{},
                        {int_variant, Value::String("invalid_path")}, &context,
                        &result, &status));
  EXPECT_EQ(status.code(), absl::StatusCode::kOutOfRange);
}

TEST_F(VariantQueryStringRefImplTest,
       InvalidPathOnSqlNullVariantReturnsOutOfRange) {
  LanguageOptions language_options;
  language_options.EnableLanguageFeature(FEATURE_VARIANT_TYPE);
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(std::unique_ptr<BuiltinScalarFunction> fn,
                       CreateVariantQueryStringFunction(language_options));
  EvaluationContext context((EvaluationOptions()));
  context.SetLanguageOptions(language_options);
  Value result;
  absl::Status status;
  EXPECT_FALSE(fn->Eval(/*params=*/{},
                        {Value::NullVariant(), Value::String("$$$")}, &context,
                        &result, &status));
  EXPECT_EQ(status.code(), absl::StatusCode::kOutOfRange);
}

TEST_F(VariantQueryStringRefImplTest, MalformedUnvalidatedJsonReturnsSqlNull) {
  LanguageOptions language_options;
  language_options.EnableLanguageFeature(FEATURE_VARIANT_TYPE);
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(std::unique_ptr<BuiltinScalarFunction> fn,
                       CreateVariantQueryStringFunction(language_options));
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      Value malformed,
      MakeVariant(Value::UnvalidatedJsonString(R"({"a": 10)")));
  EvaluationContext context((EvaluationOptions()));
  context.SetLanguageOptions(language_options);
  Value result;
  absl::Status status;
  ASSERT_TRUE(fn->Eval(/*params=*/{}, {malformed, Value::String("$")}, &context,
                       &result, &status))
      << status;
  GOOGLESQL_ASSERT_OK(status);
  EXPECT_EQ(result, Value::NullString());
}

TEST_F(VariantQueryStringRefImplTest, TimestampUsesEvaluationContextTimeZone) {
  LanguageOptions language_options;
  language_options.EnableLanguageFeature(FEATURE_VARIANT_TYPE);
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(std::unique_ptr<BuiltinScalarFunction> fn,
                       CreateVariantQueryStringFunction(language_options));
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(Value ts_variant,
                       MakeVariant(Value::TimestampFromUnixMicros(0)));

  absl::TimeZone la_tz;
  ASSERT_TRUE(absl::LoadTimeZone("America/Los_Angeles", &la_tz));
  EvaluationContext context((EvaluationOptions()));
  context.SetLanguageOptions(language_options);
  context.SetDefaultTimeZone(la_tz);
  Value result;
  absl::Status status;
  ASSERT_TRUE(fn->Eval(/*params=*/{}, {ts_variant, Value::String("$")},
                       &context, &result, &status))
      << status;
  GOOGLESQL_ASSERT_OK(status);
  EXPECT_EQ(result, Value::String("1969-12-31 16:00:00-08"));
}

struct VariantQueryStringDeterminismTestCase {
  std::string test_name;
  absl::StatusOr<Value> variant_arg;
  std::string path;
  Value expected_result;
  bool expected_deterministic;
};

class VariantQueryStringDeterminismTest
    : public ::testing::TestWithParam<VariantQueryStringDeterminismTestCase> {
 protected:
  static void SetUpTestSuite() { RegisterBuiltinVariantFunctions(); }
};

TEST_P(VariantQueryStringDeterminismTest, TracksDeterminism) {
  const VariantQueryStringDeterminismTestCase& test_case = GetParam();
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(const Value& variant_arg, test_case.variant_arg);
  LanguageOptions language_options;
  language_options.EnableLanguageFeature(FEATURE_VARIANT_TYPE);
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(std::unique_ptr<BuiltinScalarFunction> fn,
                       CreateVariantQueryStringFunction(language_options));

  EvaluationContext context((EvaluationOptions()));
  context.SetLanguageOptions(language_options);
  Value result;
  absl::Status status;
  ASSERT_TRUE(fn->Eval(/*params=*/{},
                       {variant_arg, Value::String(test_case.path)}, &context,
                       &result, &status))
      << status;
  GOOGLESQL_ASSERT_OK(status);
  EXPECT_EQ(result, test_case.expected_result);
  EXPECT_EQ(context.IsDeterministicOutput(), test_case.expected_deterministic);
}

std::vector<VariantQueryStringDeterminismTestCase>
GetVariantQueryStringDeterminismTestCases() {
  const Value unordered_int_array =
      test_values::Variant(InternalValue::ArrayNotChecked(
          types::Int64ArrayType(), InternalValue::kIgnoresOrder,
          {Value::Int64(10), Value::Int64(20)}));
  const Value ordered_int_array =
      test_values::Variant(InternalValue::ArrayNotChecked(
          types::Int64ArrayType(), InternalValue::kPreservesOrder,
          {Value::Int64(10), Value::Int64(20)}));
  const Value single_elem_unordered_array =
      test_values::Variant(InternalValue::ArrayNotChecked(
          types::Int64ArrayType(), InternalValue::kIgnoresOrder,
          {Value::Int64(10)}));
  const Value unordered_json_array =
      test_values::Variant(InternalValue::ArrayNotChecked(
          types::JsonArrayType(), InternalValue::kIgnoresOrder,
          {Value::UnvalidatedJsonString(R"({"a": 1})"),
           Value::UnvalidatedJsonString(R"("hi")")}));

  return {
      {
          .test_name = "DoubleIsNonDeterministic",
          .variant_arg = MakeVariant(Value::Double(1.5)),
          .path = "$",
          .expected_result = Value::String("1.5"),
          .expected_deterministic = false,
      },
      {
          .test_name = "FloatIsNonDeterministic",
          .variant_arg = MakeVariant(Value::Float(1.5f)),
          .path = "$",
          .expected_result = Value::String("1.5"),
          .expected_deterministic = false,
      },
      {
          .test_name = "JsonDoubleIsNonDeterministic",
          .variant_arg = MakeJsonVariant("1.5"),
          .path = "$",
          .expected_result = Value::String("1.5"),
          .expected_deterministic = false,
      },
      {
          .test_name = "Int64IsDeterministic",
          .variant_arg = MakeVariant(Value::Int64(42)),
          .path = "$",
          .expected_result = Value::String("42"),
          .expected_deterministic = true,
      },
      {
          .test_name = "JsonIntIsDeterministic",
          .variant_arg = MakeJsonVariant("42"),
          .path = "$",
          .expected_result = Value::String("42"),
          .expected_deterministic = true,
      },
      {
          .test_name = "UnorderedArrayInBoundsIsNonDeterministic",
          .variant_arg = unordered_int_array,
          .path = "$[0]",
          .expected_result = Value::String("10"),
          .expected_deterministic = false,
      },
      {
          .test_name = "UnorderedArrayReturningNullStringIsNonDeterministic",
          .variant_arg = unordered_json_array,
          .path = "$[0]",
          .expected_result = Value::NullString(),
          .expected_deterministic = false,
      },
      {
          .test_name = "UnorderedArrayOutOfBoundsIsDeterministic",
          .variant_arg = unordered_int_array,
          .path = "$[5]",
          .expected_result = Value::NullString(),
          .expected_deterministic = true,
      },
      {
          .test_name = "UnorderedArrayRootIsDeterministic",
          .variant_arg = unordered_int_array,
          .path = "$",
          .expected_result = Value::NullString(),
          .expected_deterministic = true,
      },
      {
          .test_name = "OrderedArrayInBoundsIsDeterministic",
          .variant_arg = ordered_int_array,
          .path = "$[0]",
          .expected_result = Value::String("10"),
          .expected_deterministic = true,
      },
      {
          .test_name = "SingleElementUnorderedArrayInBoundsIsDeterministic",
          .variant_arg = single_elem_unordered_array,
          .path = "$[0]",
          .expected_result = Value::String("10"),
          .expected_deterministic = true,
      },
  };
}

INSTANTIATE_TEST_SUITE_P(
    VariantQueryStringDeterminismTests, VariantQueryStringDeterminismTest,
    ::testing::ValuesIn(GetVariantQueryStringDeterminismTestCases()),
    [](const ::testing::TestParamInfo<VariantQueryStringDeterminismTestCase>&
           info) { return info.param.test_name; });

TEST_F(VariantQueryStringDeterminismTest,
       SetsNonDeterministicOnExtractEvenIfLaterStepFails) {
  LanguageOptions language_options;
  language_options.EnableLanguageFeature(FEATURE_VARIANT_TYPE);
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(std::unique_ptr<BuiltinScalarFunction> fn,
                       CreateVariantQueryStringFunction(language_options));
  googlesql_test::KitchenSinkPB proto_msg;
  proto_msg.set_int64_key_1(1);
  proto_msg.set_int64_key_2(2);
  proto_msg.mutable_nested_value()->set_nested_int64(10);
  const ProtoType* proto_type =
      test_values::MakeProtoType(googlesql_test::KitchenSinkPB::descriptor());
  const Value proto_val = Value::Proto(proto_type, proto_msg.SerializeAsCord());
  const Value unordered_proto_array =
      test_values::Variant(InternalValue::ArrayNotChecked(
          test_values::MakeArrayType(proto_type), InternalValue::kIgnoresOrder,
          {proto_val, proto_val}));

  EvaluationContext context((EvaluationOptions()));
  context.SetLanguageOptions(language_options);
  Value result;
  absl::Status status;
  EXPECT_FALSE(
      fn->Eval(/*params=*/{},
               {unordered_proto_array, Value::String("$[0].nested_value")},
               &context, &result, &status));
  EXPECT_EQ(status.code(), absl::StatusCode::kUnimplemented);
  EXPECT_FALSE(context.IsDeterministicOutput());
}

TEST_F(VariantQueryStringRefImplTest,
       CreateCallSafeErrorModeSuppressesInvalidPath) {
  LanguageOptions language_options;
  language_options.EnableLanguageFeature(FEATURE_VARIANT_TYPE);
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      FunctionKind fn_kind,
      BuiltinFunctionCatalog::GetKindByName("variant_query_string"));
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(std::unique_ptr<ValueExpr> variant_expr,
                       ConstExpr::Create(Value::VariantNull()));
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(std::unique_ptr<ValueExpr> path_expr,
                       ConstExpr::Create(Value::String("invalid")));
  std::vector<std::unique_ptr<AlgebraArg>> args;
  args.push_back(std::make_unique<ExprArg>(std::move(variant_expr)));
  args.push_back(std::make_unique<ExprArg>(std::move(path_expr)));
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<ScalarFunctionCallExpr> call_expr,
      BuiltinScalarFunction::CreateCall(
          fn_kind, language_options, types::StringType(), std::move(args),
          ResolvedFunctionCallBase::SAFE_ERROR_MODE));

  EvaluationContext context((EvaluationOptions()));
  context.SetLanguageOptions(language_options);
  TupleSlot slot;
  VirtualTupleSlot vslot(&slot);
  absl::Status status;
  ASSERT_TRUE(call_expr->Eval(/*params=*/{}, &context, &vslot, &status))
      << status;
  GOOGLESQL_ASSERT_OK(status);
  EXPECT_EQ(slot.value(), Value::NullString());
}

TEST_F(VariantQueryStringRefImplTest,
       CreateCallFailsWhenVariantFeatureDisabled) {
  LanguageOptions disabled_options;
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      FunctionKind fn_kind,
      BuiltinFunctionCatalog::GetKindByName("variant_query_string"));
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(std::unique_ptr<ValueExpr> variant_expr,
                       ConstExpr::Create(Value::VariantNull()));
  std::vector<std::unique_ptr<AlgebraArg>> args;
  args.push_back(std::make_unique<ExprArg>(std::move(variant_expr)));
  EXPECT_THAT(
      BuiltinScalarFunction::CreateCall(fn_kind, disabled_options,
                                        types::StringType(), std::move(args)),
      StatusIs(absl::StatusCode::kOutOfRange));
}

TEST_F(VariantQueryStringRefImplTest, RetCheckRejectsZeroArgs) {
  LanguageOptions language_options;
  language_options.EnableLanguageFeature(FEATURE_VARIANT_TYPE);
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(std::unique_ptr<BuiltinScalarFunction> fn,
                       CreateVariantQueryStringFunction(language_options));
  EvaluationContext context((EvaluationOptions()));
  Value result;
  absl::Status status;
  EXPECT_FALSE(fn->Eval(/*params=*/{}, {}, &context, &result, &status));
  EXPECT_EQ(status.code(), absl::StatusCode::kInternal);
}

TEST_F(VariantQueryStringRefImplTest, RetCheckRejectsTooManyArgs) {
  LanguageOptions language_options;
  language_options.EnableLanguageFeature(FEATURE_VARIANT_TYPE);
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(std::unique_ptr<BuiltinScalarFunction> fn,
                       CreateVariantQueryStringFunction(language_options));
  EvaluationContext context((EvaluationOptions()));
  Value result;
  absl::Status status;
  EXPECT_FALSE(
      fn->Eval(/*params=*/{},
               {Value::VariantNull(), Value::String("$"), Value::String("$")},
               &context, &result, &status));
  EXPECT_EQ(status.code(), absl::StatusCode::kInternal);
}

TEST_F(VariantQueryStringRefImplTest, RetCheckRejectsNonVariantArg) {
  LanguageOptions language_options;
  language_options.EnableLanguageFeature(FEATURE_VARIANT_TYPE);
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(std::unique_ptr<BuiltinScalarFunction> fn,
                       CreateVariantQueryStringFunction(language_options));
  EvaluationContext context((EvaluationOptions()));
  Value result;
  absl::Status status;
  EXPECT_FALSE(fn->Eval(/*params=*/{}, {Value::Int64(1), Value::String("$")},
                        &context, &result, &status));
  EXPECT_EQ(status.code(), absl::StatusCode::kInternal);
}

TEST_F(VariantQueryStringRefImplTest, RetCheckRejectsNonStringPathArg) {
  LanguageOptions language_options;
  language_options.EnableLanguageFeature(FEATURE_VARIANT_TYPE);
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(std::unique_ptr<BuiltinScalarFunction> fn,
                       CreateVariantQueryStringFunction(language_options));
  EvaluationContext context((EvaluationOptions()));
  Value result;
  absl::Status status;
  EXPECT_FALSE(fn->Eval(/*params=*/{}, {Value::VariantNull(), Value::Int64(0)},
                        &context, &result, &status));
  EXPECT_EQ(status.code(), absl::StatusCode::kInternal);
}

TEST_F(VariantQueryStringRefImplTest, EvaluatesPreparedExpressionOneArg) {
  AnalyzerOptions analyzer_options;
  analyzer_options.mutable_language()->EnableLanguageFeature(
      FEATURE_VARIANT_TYPE);
  PreparedExpressionLite expr("VARIANT_QUERY_STRING(123)");
  GOOGLESQL_ASSERT_OK(expr.Prepare(analyzer_options));
  EXPECT_THAT(expr.Execute(), IsOkAndHolds(Value::String("123")));
}

TEST_F(VariantQueryStringRefImplTest, EvaluatesPreparedExpressionTwoArgs) {
  AnalyzerOptions analyzer_options;
  analyzer_options.mutable_language()->EnableLanguageFeature(
      FEATURE_VARIANT_TYPE);
  PreparedExpressionLite expr(
      "VARIANT_QUERY_STRING(STRUCT('Alice' AS name), '$.name')");
  GOOGLESQL_ASSERT_OK(expr.Prepare(analyzer_options));
  EXPECT_THAT(expr.Execute(), IsOkAndHolds(Value::String("Alice")));
}

TEST_F(VariantQueryStringRefImplTest,
       EvaluatesSafePreparedExpressionOnInvalidPath) {
  AnalyzerOptions analyzer_options;
  analyzer_options.mutable_language()->EnableLanguageFeature(
      FEATURE_VARIANT_TYPE);
  analyzer_options.mutable_language()->EnableLanguageFeature(
      FEATURE_SAFE_FUNCTION_CALL);
  PreparedExpressionLite safe_expr(
      "SAFE.VARIANT_QUERY_STRING(CAST(1 AS VARIANT), 'invalid')");
  GOOGLESQL_ASSERT_OK(safe_expr.Prepare(analyzer_options));
  EXPECT_THAT(safe_expr.Execute(), IsOkAndHolds(Value::NullString()));
}

TEST_F(VariantQueryStringRefImplTest,
       EvaluatesPreparedExpressionWithQueryConstPath) {
  AnalyzerOptions analyzer_options;
  analyzer_options.mutable_language()->EnableLanguageFeature(
      FEATURE_VARIANT_TYPE);
  GOOGLESQL_ASSERT_OK(
      analyzer_options.AddQueryParameter("path_param", types::StringType()));
  PreparedExpressionLite param_expr(
      "VARIANT_QUERY_STRING(STRUCT(10 AS a), @path_param)");
  GOOGLESQL_ASSERT_OK(param_expr.Prepare(analyzer_options));
  EXPECT_THAT(
      param_expr.Execute(/*columns=*/{},
                         /*parameters=*/{{"path_param", Value::String("$.a")}}),
      IsOkAndHolds(Value::String("10")));
}

TEST_F(VariantQueryStringRefImplTest, FormatsPicosecondTimestamp) {
  LanguageOptions language_options;
  language_options.EnableLanguageFeature(FEATURE_VARIANT_TYPE);
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(std::unique_ptr<BuiltinScalarFunction> fn,
                       CreateVariantQueryStringFunction(language_options));
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(TimestampPicosValue picos,
                       TimestampPicosValue::FromUnixPicos(123456789012));
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(Value ts_variant, MakeVariant(Value::Timestamp(picos)));
  EvaluationContext context((EvaluationOptions()));
  context.SetLanguageOptions(language_options);
  context.SetDefaultTimeZone(absl::UTCTimeZone());
  Value result;
  absl::Status status;
  ASSERT_TRUE(fn->Eval(/*params=*/{}, {ts_variant}, &context, &result, &status))
      << status;
  GOOGLESQL_ASSERT_OK(status);
  EXPECT_EQ(result, Value::String("1970-01-01 00:00:00.123456789012+00"));
}

TEST_F(VariantQueryStringRefImplTest, FormatsNanosecondTimeWithNanosEnabled) {
  LanguageOptions language_options;
  language_options.EnableLanguageFeature(FEATURE_VARIANT_TYPE);
  language_options.EnableLanguageFeature(FEATURE_TIMESTAMP_NANOS);
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(std::unique_ptr<BuiltinScalarFunction> fn,
                       CreateVariantQueryStringFunction(language_options));
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(Value time_variant,
                       MakeVariant(Value::Time(TimeValue::FromHMSAndNanos(
                           /*hour=*/12, /*minute=*/30, /*second=*/0,
                           /*nanosecond=*/123456789))));
  EvaluationContext context((EvaluationOptions()));
  context.SetLanguageOptions(language_options);
  Value result;
  absl::Status status;
  ASSERT_TRUE(
      fn->Eval(/*params=*/{}, {time_variant}, &context, &result, &status))
      << status;
  GOOGLESQL_ASSERT_OK(status);
  EXPECT_EQ(result, Value::String("12:30:00.123456789"));
}

TEST_F(VariantQueryStringRefImplTest,
       FormatsNanosecondDatetimeWithNanosEnabled) {
  LanguageOptions language_options;
  language_options.EnableLanguageFeature(FEATURE_VARIANT_TYPE);
  language_options.EnableLanguageFeature(FEATURE_TIMESTAMP_NANOS);
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(std::unique_ptr<BuiltinScalarFunction> fn,
                       CreateVariantQueryStringFunction(language_options));
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      Value datetime_variant,
      MakeVariant(Value::Datetime(DatetimeValue::FromYMDHMSAndNanos(
          /*year=*/2026, /*month=*/1, /*day=*/2, /*hour=*/3, /*minute=*/4,
          /*second=*/5, /*nanosecond=*/123456789))));
  EvaluationContext context((EvaluationOptions()));
  context.SetLanguageOptions(language_options);
  Value result;
  absl::Status status;
  ASSERT_TRUE(
      fn->Eval(/*params=*/{}, {datetime_variant}, &context, &result, &status))
      << status;
  GOOGLESQL_ASSERT_OK(status);
  EXPECT_EQ(result, Value::String("2026-01-02 03:04:05.123456789"));
}

struct VariantTypeRefImplTestCase {
  std::string test_name;
  absl::StatusOr<Value> variant_arg;
  ProductMode product_mode = PRODUCT_INTERNAL;
  Value expected_result;
};

class VariantTypeRefImplTest
    : public ::testing::TestWithParam<VariantTypeRefImplTestCase> {
 protected:
  static void SetUpTestSuite() { RegisterBuiltinVariantFunctions(); }
};

TEST_P(VariantTypeRefImplTest, EvaluatesVariantType) {
  const VariantTypeRefImplTestCase& test_case = GetParam();
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(const Value& variant_arg, test_case.variant_arg);
  LanguageOptions language_options;
  language_options.EnableLanguageFeature(FEATURE_VARIANT_TYPE);
  language_options.set_product_mode(test_case.product_mode);
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(FunctionKind kind,
                       BuiltinFunctionCatalog::GetKindByName("variant_type"));
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(std::unique_ptr<BuiltinScalarFunction> fn,
                       BuiltinScalarFunction::CreateValidated(
                           kind, language_options, types::StringType(), {}));

  EvaluationContext context((EvaluationOptions()));
  context.SetLanguageOptions(language_options);
  Value result;
  absl::Status status;
  ASSERT_TRUE(
      fn->Eval(/*params=*/{}, {variant_arg}, &context, &result, &status))
      << status;
  GOOGLESQL_ASSERT_OK(status);
  EXPECT_TRUE(result.type()->IsString());
  EXPECT_TRUE(result.Equals(test_case.expected_result))
      << "Actual: " << result.DebugString()
      << ", Expected: " << test_case.expected_result.DebugString();
}

std::vector<VariantTypeRefImplTestCase> GetVariantTypeRefImplTestCases() {
  googlesql_test::KitchenSinkPB proto;
  proto.set_int64_key_1(1);
  proto.set_int64_key_2(2);
  proto.set_int64_val(777);
  proto.set_string_val("proto_test");
  const ProtoType* proto_type =
      test_values::MakeProtoType(googlesql_test::KitchenSinkPB::descriptor());
  const Value proto_val = Value::Proto(proto_type, proto.SerializeAsCord());

  googlesql_test::KitchenSinkPB nested_proto;
  nested_proto.set_int64_key_1(1);
  nested_proto.set_int64_key_2(2);
  nested_proto.mutable_nested_value()->set_nested_int64(10);
  const Value nested_proto_val =
      Value::Proto(proto_type, nested_proto.SerializeAsCord());

  const Value struct_val = test_values::Struct({{"a", Value::Int64(1)}});
  const Value empty_struct_val = Value::Struct(types::EmptyStructType(), {});
  const Value anon_struct_val =
      test_values::Struct({{"", Value::Int64(1)}, {"", Value::String("x")}});
  const Value string_map_val =
      test_values::Map({{Value::String("k"), Value::Int64(1)}});
  const Value null_key_string_map_val =
      test_values::Map({{Value::NullString(), Value::Int64(1)}});
  const Value int_map_val =
      test_values::Map({{Value::Int64(1), Value::String("v")}});
  const Value int_double_map_val =
      test_values::Map({{Value::Int64(1), Value::Double(1.5)}});
  const Value range_val = test_values::Range(Value::Date(1), Value::Date(10));
  const Value enum_val = Value::Enum(
      test_values::MakeEnumType(googlesql_test::TestEnum_descriptor()),
      googlesql_test::TESTENUM1);

  return {
      // SQL NULL Variants -> SQL NULL STRING
      {
          .test_name = "SqlNullVariantReturnsNullString",
          .variant_arg = Value::NullVariant(),
          .expected_result = Value::NullString(),
      },
      {
          .test_name = "TypedSqlNullCanonicalizedReturnsNullString",
          .variant_arg = MakeVariant(Value::NullInt64()),
          .expected_result = Value::NullString(),
      },
      // Explicit Variant null -> "VARIANT_NULL"
      {
          .test_name = "VariantNullReturnsVariantNull",
          .variant_arg = Value::VariantNull(),
          .expected_result = Value::String("VARIANT_NULL"),
      },
      {
          .test_name = "JsonNullReturnsVariantNull",
          .variant_arg = MakeJsonVariant("null"),
          .expected_result = Value::String("VARIANT_NULL"),
      },
      // Objects -> "OBJECT" (PROTO, STRUCT, JSON object, MAP<STRING, V>)
      {
          .test_name = "ProtoReturnsObject",
          .variant_arg = MakeVariant(proto_val),
          .expected_result = Value::String("OBJECT"),
      },
      {
          .test_name = "ProtoWithNestedMessageReturnsObject",
          .variant_arg = MakeVariant(nested_proto_val),
          .expected_result = Value::String("OBJECT"),
      },
      {
          .test_name = "StructReturnsObject",
          .variant_arg = MakeVariant(struct_val),
          .expected_result = Value::String("OBJECT"),
      },
      {
          .test_name = "EmptyStructReturnsObject",
          .variant_arg = MakeVariant(empty_struct_val),
          .expected_result = Value::String("OBJECT"),
      },
      {
          .test_name = "AnonymousStructReturnsObject",
          .variant_arg = MakeVariant(anon_struct_val),
          .expected_result = Value::String("OBJECT"),
      },
      {
          .test_name = "JsonObjectReturnsObject",
          .variant_arg = MakeJsonVariant(R"({"a": 1})"),
          .expected_result = Value::String("OBJECT"),
      },
      {
          .test_name = "JsonEmptyObjectReturnsObject",
          .variant_arg = MakeJsonVariant("{}"),
          .expected_result = Value::String("OBJECT"),
      },
      {
          .test_name = "StringKeyedMapReturnsObject",
          .variant_arg = MakeVariant(string_map_val),
          .expected_result = Value::String("OBJECT"),
      },
      {
          .test_name = "StringKeyedMapWithOnlyNullKeyReturnsObject",
          .variant_arg = MakeVariant(null_key_string_map_val),
          .expected_result = Value::String("OBJECT"),
      },
      // Arrays -> "ARRAY" (SQL ARRAY, JSON array)
      {
          .test_name = "SqlArrayReturnsArray",
          .variant_arg = MakeVariant(values::Int64Array({1, 2, 3})),
          .expected_result = Value::String("ARRAY"),
      },
      {
          .test_name = "EmptySqlArrayReturnsArray",
          .variant_arg =
              MakeVariant(values::EmptyArray(types::Int64ArrayType())),
          .expected_result = Value::String("ARRAY"),
      },
      {
          .test_name = "JsonArrayReturnsArray",
          .variant_arg = MakeJsonVariant("[1, 2]"),
          .expected_result = Value::String("ARRAY"),
      },
      {
          .test_name = "JsonEmptyArrayReturnsArray",
          .variant_arg = MakeJsonVariant("[]"),
          .expected_result = Value::String("ARRAY"),
      },
      // Catch-all non-Object/non-Array SQL types -> TYPEOF string
      {
          .test_name = "NonStringKeyedMapReturnsMapTypeName",
          .variant_arg = MakeVariant(int_map_val),
          .expected_result = Value::String("MAP<INT64, STRING>"),
      },
      {
          .test_name = "NonStringKeyedMapInternalModeReturnsDouble",
          .variant_arg = MakeVariant(int_double_map_val),
          .product_mode = PRODUCT_INTERNAL,
          .expected_result = Value::String("MAP<INT64, DOUBLE>"),
      },
      {
          .test_name = "NonStringKeyedMapExternalModeReturnsFloat64",
          .variant_arg = MakeVariant(int_double_map_val),
          .product_mode = PRODUCT_EXTERNAL,
          .expected_result = Value::String("MAP<INT64, FLOAT64>"),
      },
      {
          .test_name = "RangeReturnsRangeTypeName",
          .variant_arg = MakeVariant(range_val),
          .expected_result = Value::String("RANGE<DATE>"),
      },
      {
          .test_name = "RangeExternalModeReturnsRangeDate",
          .variant_arg = MakeVariant(range_val),
          .product_mode = PRODUCT_EXTERNAL,
          .expected_result = Value::String("RANGE<DATE>"),
      },
      {
          .test_name = "EnumReturnsEnumTypeName",
          .variant_arg = MakeVariant(enum_val),
          .expected_result = Value::String("`googlesql_test.TestEnum`"),
      },
      // JSON primitives -> TYPEOF string of exposed GoogleSQL value
      {
          .test_name = "JsonIntReturnsInt64",
          .variant_arg = MakeJsonVariant("100"),
          .expected_result = Value::String("INT64"),
      },
      {
          .test_name = "JsonUint64ReturnsUint64",
          .variant_arg = MakeJsonVariant("18446744073709551615"),
          .expected_result = Value::String("UINT64"),
      },
      {
          .test_name = "JsonDoubleInternalModeReturnsDouble",
          .variant_arg = MakeJsonVariant("95.5"),
          .product_mode = PRODUCT_INTERNAL,
          .expected_result = Value::String("DOUBLE"),
      },
      {
          .test_name = "JsonDoubleExternalModeReturnsFloat64",
          .variant_arg = MakeJsonVariant("95.5"),
          .product_mode = PRODUCT_EXTERNAL,
          .expected_result = Value::String("FLOAT64"),
      },
      {
          .test_name = "JsonStringReturnsString",
          .variant_arg = MakeJsonVariant(R"("hello")"),
          .expected_result = Value::String("STRING"),
      },
      {
          .test_name = "JsonBoolReturnsBool",
          .variant_arg = MakeJsonVariant("true"),
          .expected_result = Value::String("BOOL"),
      },
      // Unvalidated JSON strings
      {
          .test_name = "UnvalidatedJsonObjectReturnsObject",
          .variant_arg =
              MakeVariant(Value::UnvalidatedJsonString(R"({"a": 1})")),
          .expected_result = Value::String("OBJECT"),
      },
      {
          .test_name = "UnvalidatedJsonArrayReturnsArray",
          .variant_arg = MakeVariant(Value::UnvalidatedJsonString("[1, 2]")),
          .expected_result = Value::String("ARRAY"),
      },
      {
          .test_name = "UnvalidatedJsonNullReturnsVariantNull",
          .variant_arg = MakeVariant(Value::UnvalidatedJsonString("null")),
          .expected_result = Value::String("VARIANT_NULL"),
      },
      {
          .test_name = "UnvalidatedJsonIntReturnsInt64",
          .variant_arg = MakeVariant(Value::UnvalidatedJsonString("42")),
          .expected_result = Value::String("INT64"),
      },
      // SQL primitives -> TYPEOF string
      {
          .test_name = "ScalarInt32ReturnsInt32",
          .variant_arg = MakeVariant(Value::Int32(42)),
          .expected_result = Value::String("INT32"),
      },
      {
          .test_name = "ScalarInt64ReturnsInt64",
          .variant_arg = MakeVariant(Value::Int64(42)),
          .expected_result = Value::String("INT64"),
      },
      {
          .test_name = "ScalarInt64ExternalModeReturnsInt64",
          .variant_arg = MakeVariant(Value::Int64(42)),
          .product_mode = PRODUCT_EXTERNAL,
          .expected_result = Value::String("INT64"),
      },
      {
          .test_name = "ScalarUint32ReturnsUint32",
          .variant_arg = MakeVariant(Value::Uint32(42)),
          .expected_result = Value::String("UINT32"),
      },
      {
          .test_name = "ScalarUint64ReturnsUint64",
          .variant_arg = MakeVariant(Value::Uint64(42)),
          .expected_result = Value::String("UINT64"),
      },
      {
          .test_name = "ScalarBoolReturnsBool",
          .variant_arg = MakeVariant(Value::Bool(true)),
          .expected_result = Value::String("BOOL"),
      },
      {
          .test_name = "ScalarFloatInternalModeReturnsFloat",
          .variant_arg = MakeVariant(Value::Float(1.5f)),
          .product_mode = PRODUCT_INTERNAL,
          .expected_result = Value::String("FLOAT"),
      },
      {
          .test_name = "ScalarFloatExternalModeReturnsFloat32",
          .variant_arg = MakeVariant(Value::Float(1.5f)),
          .product_mode = PRODUCT_EXTERNAL,
          .expected_result = Value::String("FLOAT32"),
      },
      {
          .test_name = "ScalarDoubleInternalModeReturnsDouble",
          .variant_arg = MakeVariant(Value::Double(1.5)),
          .product_mode = PRODUCT_INTERNAL,
          .expected_result = Value::String("DOUBLE"),
      },
      {
          .test_name = "ScalarDoubleExternalModeReturnsFloat64",
          .variant_arg = MakeVariant(Value::Double(1.5)),
          .product_mode = PRODUCT_EXTERNAL,
          .expected_result = Value::String("FLOAT64"),
      },
      {
          .test_name = "ScalarNumericReturnsNumeric",
          .variant_arg =
              MakeVariant(Value::Numeric(NumericValue(int64_t{123}))),
          .expected_result = Value::String("NUMERIC"),
      },
      {
          .test_name = "ScalarBigNumericReturnsBigNumeric",
          .variant_arg =
              MakeVariant(Value::BigNumeric(BigNumericValue(int64_t{123}))),
          .expected_result = Value::String("BIGNUMERIC"),
      },
      {
          .test_name = "ScalarStringReturnsString",
          .variant_arg = MakeVariant(Value::String("hello")),
          .expected_result = Value::String("STRING"),
      },
      {
          .test_name = "BytesReturnsBytes",
          .variant_arg = MakeVariant(Value::Bytes("abc")),
          .expected_result = Value::String("BYTES"),
      },
      {
          .test_name = "DateReturnsDate",
          .variant_arg = MakeVariant(Value::Date(18628)),
          .expected_result = Value::String("DATE"),
      },
      {
          .test_name = "TimestampReturnsTimestamp",
          .variant_arg = MakeVariant(Value::TimestampFromUnixMicros(0)),
          .expected_result = Value::String("TIMESTAMP"),
      },
      {
          .test_name = "TimeReturnsTime",
          .variant_arg = MakeVariant(Value::Time(TimeValue::FromHMSAndMicros(
              /*hour=*/12, /*minute=*/30, /*second=*/0, /*microsecond=*/0))),
          .expected_result = Value::String("TIME"),
      },
      {
          .test_name = "DatetimeReturnsDatetime",
          .variant_arg =
              MakeVariant(Value::Datetime(DatetimeValue::FromYMDHMSAndMicros(
                  /*year=*/2026, /*month=*/1, /*day=*/1, /*hour=*/0,
                  /*minute=*/0, /*second=*/0, /*microsecond=*/0))),
          .expected_result = Value::String("DATETIME"),
      },
      {
          .test_name = "IntervalReturnsInterval",
          .variant_arg = MakeVariant(Value::Interval(IntervalValue())),
          .expected_result = Value::String("INTERVAL"),
      },
      {
          .test_name = "UuidReturnsUuid",
          .variant_arg = MakeVariant(Value::Uuid(UuidValue::FromPackedInt(1))),
          .expected_result = Value::String("UUID"),
      },
      {
          .test_name = "TokenListReturnsTokenList",
          .variant_arg = MakeVariant(Value::TokenList(tokens::TokenList())),
          .expected_result = Value::String("TOKENLIST"),
      },
  };
}

INSTANTIATE_TEST_SUITE_P(
    VariantTypeRefImplTests, VariantTypeRefImplTest,
    ::testing::ValuesIn(GetVariantTypeRefImplTestCases()),
    [](const ::testing::TestParamInfo<VariantTypeRefImplTestCase>& info) {
      return info.param.test_name;
    });

TEST_F(VariantTypeRefImplTest, MalformedUnvalidatedJsonReturnsOutOfRange) {
  LanguageOptions language_options;
  language_options.EnableLanguageFeature(FEATURE_VARIANT_TYPE);
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(FunctionKind kind,
                       BuiltinFunctionCatalog::GetKindByName("variant_type"));
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(std::unique_ptr<BuiltinScalarFunction> fn,
                       BuiltinScalarFunction::CreateValidated(
                           kind, language_options, types::StringType(), {}));
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      Value malformed,
      MakeVariant(Value::UnvalidatedJsonString(R"({"a": 10)")));

  EvaluationContext context((EvaluationOptions()));
  context.SetLanguageOptions(language_options);
  Value result;
  absl::Status status;
  EXPECT_FALSE(
      fn->Eval(/*params=*/{}, {malformed}, &context, &result, &status));
  EXPECT_EQ(status.code(), absl::StatusCode::kOutOfRange);
}

TEST_F(VariantTypeRefImplTest,
       CreateCallSafeErrorModeSuppressesMalformedUnvalidatedJson) {
  LanguageOptions language_options;
  language_options.EnableLanguageFeature(FEATURE_VARIANT_TYPE);
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(FunctionKind kind,
                       BuiltinFunctionCatalog::GetKindByName("variant_type"));
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      Value malformed,
      MakeVariant(Value::UnvalidatedJsonString(R"({"a": 10)")));
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(std::unique_ptr<ValueExpr> variant_expr,
                       ConstExpr::Create(malformed));
  std::vector<std::unique_ptr<AlgebraArg>> args;
  args.push_back(std::make_unique<ExprArg>(std::move(variant_expr)));
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<ScalarFunctionCallExpr> call_expr,
      BuiltinScalarFunction::CreateCall(
          kind, language_options, types::StringType(), std::move(args),
          ResolvedFunctionCallBase::SAFE_ERROR_MODE));

  EvaluationContext context((EvaluationOptions()));
  context.SetLanguageOptions(language_options);
  TupleSlot slot;
  VirtualTupleSlot vslot(&slot);
  absl::Status status;
  ASSERT_TRUE(call_expr->Eval(/*params=*/{}, &context, &vslot, &status))
      << status;
  GOOGLESQL_ASSERT_OK(status);
  EXPECT_EQ(slot.value(), Value::NullString());
}

TEST_F(VariantTypeRefImplTest, CreateCallFailsWhenVariantFeatureDisabled) {
  LanguageOptions disabled_options;
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(FunctionKind kind,
                       BuiltinFunctionCatalog::GetKindByName("variant_type"));
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(std::unique_ptr<ValueExpr> variant_expr,
                       ConstExpr::Create(Value::VariantNull()));
  std::vector<std::unique_ptr<AlgebraArg>> args;
  args.push_back(std::make_unique<ExprArg>(std::move(variant_expr)));
  EXPECT_THAT(BuiltinScalarFunction::CreateCall(
                  kind, disabled_options, types::StringType(), std::move(args)),
              StatusIs(absl::StatusCode::kOutOfRange));
}

TEST_F(VariantTypeRefImplTest, RetCheckRejectsZeroArgs) {
  LanguageOptions language_options;
  language_options.EnableLanguageFeature(FEATURE_VARIANT_TYPE);
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(FunctionKind kind,
                       BuiltinFunctionCatalog::GetKindByName("variant_type"));
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(std::unique_ptr<BuiltinScalarFunction> fn,
                       BuiltinScalarFunction::CreateValidated(
                           kind, language_options, types::StringType(), {}));
  EvaluationContext context((EvaluationOptions()));
  context.SetLanguageOptions(language_options);
  Value result;
  absl::Status status;
  EXPECT_FALSE(fn->Eval(/*params=*/{}, {}, &context, &result, &status));
  EXPECT_EQ(status.code(), absl::StatusCode::kInternal);
}

TEST_F(VariantTypeRefImplTest, RetCheckRejectsTooManyArgs) {
  LanguageOptions language_options;
  language_options.EnableLanguageFeature(FEATURE_VARIANT_TYPE);
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(FunctionKind kind,
                       BuiltinFunctionCatalog::GetKindByName("variant_type"));
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(std::unique_ptr<BuiltinScalarFunction> fn,
                       BuiltinScalarFunction::CreateValidated(
                           kind, language_options, types::StringType(), {}));
  EvaluationContext context((EvaluationOptions()));
  context.SetLanguageOptions(language_options);
  Value result;
  absl::Status status;
  EXPECT_FALSE(fn->Eval(/*params=*/{},
                        {Value::VariantNull(), Value::VariantNull()}, &context,
                        &result, &status));
  EXPECT_EQ(status.code(), absl::StatusCode::kInternal);
}

TEST_F(VariantTypeRefImplTest, RetCheckRejectsInvalidValueArg) {
  LanguageOptions language_options;
  language_options.EnableLanguageFeature(FEATURE_VARIANT_TYPE);
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(FunctionKind kind,
                       BuiltinFunctionCatalog::GetKindByName("variant_type"));
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(std::unique_ptr<BuiltinScalarFunction> fn,
                       BuiltinScalarFunction::CreateValidated(
                           kind, language_options, types::StringType(), {}));
  EvaluationContext context((EvaluationOptions()));
  context.SetLanguageOptions(language_options);
  Value result;
  absl::Status status;
  EXPECT_FALSE(fn->Eval(/*params=*/{}, {Value()}, &context, &result, &status));
  EXPECT_EQ(status.code(), absl::StatusCode::kInternal);
}

TEST_F(VariantTypeRefImplTest, RetCheckRejectsNonVariantArg) {
  LanguageOptions language_options;
  language_options.EnableLanguageFeature(FEATURE_VARIANT_TYPE);
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(FunctionKind kind,
                       BuiltinFunctionCatalog::GetKindByName("variant_type"));
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(std::unique_ptr<BuiltinScalarFunction> fn,
                       BuiltinScalarFunction::CreateValidated(
                           kind, language_options, types::StringType(), {}));
  EvaluationContext context((EvaluationOptions()));
  context.SetLanguageOptions(language_options);
  Value result;
  absl::Status status;
  EXPECT_FALSE(
      fn->Eval(/*params=*/{}, {Value::Int64(1)}, &context, &result, &status));
  EXPECT_EQ(status.code(), absl::StatusCode::kInternal);
}

TEST_F(VariantTypeRefImplTest, RetCheckRejectsNullNonVariantArg) {
  LanguageOptions language_options;
  language_options.EnableLanguageFeature(FEATURE_VARIANT_TYPE);
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(FunctionKind kind,
                       BuiltinFunctionCatalog::GetKindByName("variant_type"));
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(std::unique_ptr<BuiltinScalarFunction> fn,
                       BuiltinScalarFunction::CreateValidated(
                           kind, language_options, types::StringType(), {}));
  EvaluationContext context((EvaluationOptions()));
  context.SetLanguageOptions(language_options);
  Value result;
  absl::Status status;
  EXPECT_FALSE(fn->Eval(/*params=*/{}, {Value::NullInt64()}, &context, &result,
                        &status));
  EXPECT_EQ(status.code(), absl::StatusCode::kInternal);
}

TEST_F(VariantTypeRefImplTest,
       EvaluatesPreparedExpressionWithImplicitCoercion) {
  AnalyzerOptions analyzer_options;
  analyzer_options.mutable_language()->EnableLanguageFeature(
      FEATURE_VARIANT_TYPE);
  PreparedExpressionLite expr("VARIANT_TYPE(STRUCT(1 AS a))");
  GOOGLESQL_ASSERT_OK(expr.Prepare(analyzer_options));
  EXPECT_THAT(expr.Execute(), IsOkAndHolds(Value::String("OBJECT")));
}

TEST_F(VariantTypeRefImplTest, EvaluatesPreparedExpressionInternalProductMode) {
  AnalyzerOptions analyzer_options;
  analyzer_options.mutable_language()->EnableLanguageFeature(
      FEATURE_VARIANT_TYPE);
  analyzer_options.mutable_language()->set_product_mode(PRODUCT_INTERNAL);
  PreparedExpressionLite expr("VARIANT_TYPE(1.5)");
  GOOGLESQL_ASSERT_OK(expr.Prepare(analyzer_options));
  EXPECT_THAT(expr.Execute(), IsOkAndHolds(Value::String("DOUBLE")));
}

TEST_F(VariantTypeRefImplTest, EvaluatesPreparedExpressionExternalProductMode) {
  AnalyzerOptions analyzer_options;
  analyzer_options.mutable_language()->EnableLanguageFeature(
      FEATURE_VARIANT_TYPE);
  analyzer_options.mutable_language()->set_product_mode(PRODUCT_EXTERNAL);
  PreparedExpressionLite expr("VARIANT_TYPE(1.5)");
  GOOGLESQL_ASSERT_OK(expr.Prepare(analyzer_options));
  EXPECT_THAT(expr.Execute(), IsOkAndHolds(Value::String("FLOAT64")));
}

TEST_F(VariantTypeRefImplTest, EvaluatesSafePreparedExpressionOnMalformedJson) {
  AnalyzerOptions analyzer_options;
  analyzer_options.mutable_language()->EnableLanguageFeature(
      FEATURE_VARIANT_TYPE);
  analyzer_options.mutable_language()->EnableLanguageFeature(
      FEATURE_SAFE_FUNCTION_CALL);
  GOOGLESQL_ASSERT_OK(analyzer_options.AddQueryParameter("v", types::VariantType()));
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      Value malformed,
      MakeVariant(Value::UnvalidatedJsonString(R"({"a": 10)")));
  PreparedExpressionLite expr("SAFE.VARIANT_TYPE(@v)");
  GOOGLESQL_ASSERT_OK(expr.Prepare(analyzer_options));
  EXPECT_THAT(expr.Execute(/*columns=*/{}, /*parameters=*/{{"v", malformed}}),
              IsOkAndHolds(Value::NullString()));
}

struct VariantTypeCompositionTestCase {
  std::string test_name;
  absl::StatusOr<Value> variant_arg;
  std::string path;
  Value expected_result;
};

class VariantTypeCompositionTest
    : public ::testing::TestWithParam<VariantTypeCompositionTestCase> {
 protected:
  static void SetUpTestSuite() { RegisterBuiltinVariantFunctions(); }
};

TEST_P(VariantTypeCompositionTest, EvaluatesVariantTypeAfterVariantQuery) {
  const VariantTypeCompositionTestCase& test_case = GetParam();
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(const Value& variant_arg, test_case.variant_arg);
  LanguageOptions language_options;
  language_options.EnableLanguageFeature(FEATURE_VARIANT_TYPE);
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(FunctionKind query_kind,
                       BuiltinFunctionCatalog::GetKindByName("variant_query"));
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<BuiltinScalarFunction> query_fn,
      BuiltinScalarFunction::CreateValidated(query_kind, language_options,
                                             types::VariantType(), {}));
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(FunctionKind type_kind,
                       BuiltinFunctionCatalog::GetKindByName("variant_type"));
  GOOGLESQL_ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<BuiltinScalarFunction> type_fn,
      BuiltinScalarFunction::CreateValidated(type_kind, language_options,
                                             types::StringType(), {}));

  EvaluationContext context((EvaluationOptions()));
  context.SetLanguageOptions(language_options);
  Value extracted;
  absl::Status status;
  ASSERT_TRUE(query_fn->Eval(/*params=*/{},
                             {variant_arg, Value::String(test_case.path)},
                             &context, &extracted, &status))
      << status;
  GOOGLESQL_ASSERT_OK(status);

  Value result;
  ASSERT_TRUE(
      type_fn->Eval(/*params=*/{}, {extracted}, &context, &result, &status))
      << status;
  GOOGLESQL_ASSERT_OK(status);
  EXPECT_EQ(result, test_case.expected_result);
}

std::vector<VariantTypeCompositionTestCase>
GetVariantTypeCompositionTestCases() {
  const absl::StatusOr<Value> json_variant = MakeJsonVariant(
      R"({"obj": {"k": 1}, "arr": [10, null], "n": null, "s": "hi", "i": 42})");
  const absl::StatusOr<Value> struct_variant = MakeVariant(
      test_values::Struct({{"n", Value::NullInt64()}, {"i", Value::Int64(1)}}));
  const absl::StatusOr<Value> array_variant =
      MakeVariant(test_values::Array({Value::Int64(10), Value::NullInt64()}));

  return {
      {
          .test_name = "JsonMissingPathReturnsNullString",
          .variant_arg = json_variant,
          .path = "$.missing",
          .expected_result = Value::NullString(),
      },
      {
          .test_name = "JsonNullPropertyReturnsVariantNull",
          .variant_arg = json_variant,
          .path = "$.n",
          .expected_result = Value::String("VARIANT_NULL"),
      },
      {
          .test_name = "JsonNullArrayElementReturnsVariantNull",
          .variant_arg = json_variant,
          .path = "$.arr[1]",
          .expected_result = Value::String("VARIANT_NULL"),
      },
      {
          .test_name = "JsonNestedObjectReturnsObject",
          .variant_arg = json_variant,
          .path = "$.obj",
          .expected_result = Value::String("OBJECT"),
      },
      {
          .test_name = "JsonNestedArrayReturnsArray",
          .variant_arg = json_variant,
          .path = "$.arr",
          .expected_result = Value::String("ARRAY"),
      },
      {
          .test_name = "JsonNestedStringReturnsString",
          .variant_arg = json_variant,
          .path = "$.s",
          .expected_result = Value::String("STRING"),
      },
      {
          .test_name = "JsonNestedIntReturnsInt64",
          .variant_arg = json_variant,
          .path = "$.i",
          .expected_result = Value::String("INT64"),
      },
      {
          .test_name = "SqlStructNullFieldReturnsVariantNull",
          .variant_arg = struct_variant,
          .path = "$.n",
          .expected_result = Value::String("VARIANT_NULL"),
      },
      {
          .test_name = "SqlStructMissingFieldReturnsNullString",
          .variant_arg = struct_variant,
          .path = "$.missing",
          .expected_result = Value::NullString(),
      },
      {
          .test_name = "SqlArrayNullElementReturnsVariantNull",
          .variant_arg = array_variant,
          .path = "$[1]",
          .expected_result = Value::String("VARIANT_NULL"),
      },
      {
          .test_name = "SqlArrayOutOfBoundsReturnsNullString",
          .variant_arg = array_variant,
          .path = "$[5]",
          .expected_result = Value::NullString(),
      },
  };
}

INSTANTIATE_TEST_SUITE_P(
    VariantTypeCompositionTests, VariantTypeCompositionTest,
    ::testing::ValuesIn(GetVariantTypeCompositionTestCases()),
    [](const ::testing::TestParamInfo<VariantTypeCompositionTestCase>& info) {
      return info.param.test_name;
    });
}  // namespace
}  // namespace googlesql
